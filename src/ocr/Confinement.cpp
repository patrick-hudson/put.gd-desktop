#include "Confinement.h"
#include <QByteArray>
#include <QFile>
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <cstdlib>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PUTGD_OCR_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define PUTGD_OCR_SANITIZED 1
#endif
#endif

#if !defined(__x86_64__)
#error "putgd-ocr's seccomp filter is written for x86_64, the only packaged architecture"
#endif

namespace putgd::ocr {
namespace {
// Landlock, from the kernel's UAPI, spelled out so the build does not depend
// on how new the build host's kernel headers are.
#ifndef SYS_landlock_create_ruleset
#define SYS_landlock_create_ruleset 444
#define SYS_landlock_add_rule 445
#define SYS_landlock_restrict_self 446
#endif
constexpr uint32_t createRulesetVersion=1u<<0;
constexpr int rulePathBeneath=1;
constexpr uint64_t fsReadFile=1ull<<2,fsReadDir=1ull<<3;
// Every access right of ABI 1 (execute, write, read, directory changes, special files).
constexpr uint64_t fsAbi1=(1ull<<13)-1,fsRefer=1ull<<13,fsTruncate=1ull<<14,fsIoctlDev=1ull<<15;
constexpr uint64_t netBindTcp=1ull<<0,netConnectTcp=1ull<<1;
constexpr uint64_t scopeAbstractUnixSocket=1ull<<0,scopeSignal=1ull<<1;
struct RulesetAttr { uint64_t handledAccessFs=0,handledAccessNet=0,scoped=0; };
struct __attribute__((packed)) PathBeneathAttr { uint64_t allowedAccess=0;int32_t parentFd=-1; };

bool landlock(const QStringList& readable,const QList<int>& readableFds,int abi){
 if(abi<3)return false;
 RulesetAttr attr;
 attr.handledAccessFs=fsAbi1|fsRefer|fsTruncate|(abi>=5?fsIoctlDev:0);
 size_t size=sizeof(uint64_t);
 if(abi>=4){attr.handledAccessNet=netBindTcp|netConnectTcp;size=2*sizeof(uint64_t);}
 if(abi>=6){attr.scoped=scopeAbstractUnixSocket|scopeSignal;size=3*sizeof(uint64_t);}
 const int ruleset=int(::syscall(SYS_landlock_create_ruleset,&attr,size,0));
 if(ruleset<0)return false;
 bool ok=true;
 for(const auto& path:readable){
  const int fd=::open(QFile::encodeName(path).constData(),O_PATH|O_CLOEXEC);
  if(fd<0)continue;  // a directory this system does not have
  struct stat s{};
  if(::fstat(fd,&s)==0&&(S_ISDIR(s.st_mode)||S_ISREG(s.st_mode))){
   PathBeneathAttr rule;rule.allowedAccess=S_ISDIR(s.st_mode)?(fsReadFile|fsReadDir):fsReadFile;rule.parentFd=fd;
   if(::syscall(SYS_landlock_add_rule,ruleset,rulePathBeneath,&rule,0)!=0)ok=false;
  }
  ::close(fd);
 }
 // Caller-validated open descriptors are granted directly without re-resolving pathnames.
 for(const int fd:readableFds){
  if(fd<0){ok=false;continue;}
  struct stat s{};
  if(::fstat(fd,&s)!=0||(!S_ISDIR(s.st_mode)&&!S_ISREG(s.st_mode))){ok=false;continue;}
  PathBeneathAttr rule;rule.allowedAccess=S_ISDIR(s.st_mode)?(fsReadFile|fsReadDir):fsReadFile;rule.parentFd=fd;
  if(::syscall(SYS_landlock_add_rule,ruleset,rulePathBeneath,&rule,0)!=0)ok=false;
 }
 ok=ok&&::syscall(SYS_landlock_restrict_self,ruleset,0)==0;
 ::close(ruleset);
 return ok;
}

#ifndef SYS_pidfd_getfd
#define SYS_pidfd_getfd 438
#endif
#ifndef SYS_io_uring_setup
#define SYS_io_uring_setup 425
#define SYS_io_uring_enter 426
#define SYS_io_uring_register 427
#endif
#ifndef SYS_pidfd_send_signal
#define SYS_pidfd_send_signal 424
#endif
#ifndef SYS_clone3
#define SYS_clone3 435
#endif
constexpr uint32_t x32Bit=0x40000000;
constexpr uint32_t namespaceFlags=CLONE_NEWNS|CLONE_NEWCGROUP|CLONE_NEWUTS|CLONE_NEWIPC|CLONE_NEWUSER|CLONE_NEWPID|CLONE_NEWNET;
bool seccomp(){
 std::vector<sock_filter> f;
 const auto stmt=[&](uint16_t code,uint32_t k){f.push_back(sock_filter{code,0,0,k});};
 const auto jump=[&](uint16_t code,uint32_t k,uint8_t jt,uint8_t jf){f.push_back(sock_filter{code,jt,jf,k});};
 const auto rule=[&](long nr,uint32_t action){jump(BPF_JMP|BPF_JEQ|BPF_K,uint32_t(nr),0,1);stmt(BPF_RET|BPF_K,action);};
 constexpr uint32_t kill=SECCOMP_RET_KILL_PROCESS,allow=SECCOMP_RET_ALLOW;
 // Only x86_64 system calls; x32 numbers are rejected.
 stmt(BPF_LD|BPF_W|BPF_ABS,offsetof(seccomp_data,arch));
 jump(BPF_JMP|BPF_JEQ|BPF_K,AUDIT_ARCH_X86_64,1,0);
 stmt(BPF_RET|BPF_K,kill);
 stmt(BPF_LD|BPF_W|BPF_ABS,offsetof(seccomp_data,nr));
 jump(BPF_JMP|BPF_JGE|BPF_K,x32Bit,0,1);
 stmt(BPF_RET|BPF_K,kill);
 rule(SYS_socket,SECCOMP_RET_ERRNO|(EPERM&SECCOMP_RET_DATA));
 rule(SYS_connect,SECCOMP_RET_ERRNO|(EPERM&SECCOMP_RET_DATA));
 // glibc falls back to clone, whose flags a filter can read.
 rule(SYS_clone3,SECCOMP_RET_ERRNO|(ENOSYS&SECCOMP_RET_DATA));
 for(const long nr:{long(SYS_execve),long(SYS_execveat),long(SYS_process_vm_readv),long(SYS_process_vm_writev),long(SYS_pidfd_getfd),
                    long(SYS_io_uring_setup),long(SYS_io_uring_enter),long(SYS_io_uring_register),long(SYS_bpf),long(SYS_perf_event_open),
                    long(SYS_userfaultfd),long(SYS_keyctl),long(SYS_unshare),long(SYS_setns),long(SYS_mount),long(SYS_pivot_root),
                    long(SYS_chroot),long(SYS_fork),long(SYS_vfork)})rule(nr,kill);
#ifndef PUTGD_OCR_SANITIZED
 rule(SYS_ptrace,kill);
#endif
 // Signals reach only this process's own thread group: below Landlock ABI 6
 // there is no signal scope, and a helper could otherwise kill its parent.
 // kill, tgkill and the two queueinfo calls name the target process first;
 // tkill and pidfd_send_signal name a thread or a descriptor a filter cannot
 // check, and glibc's raise and pthread_kill use tgkill.
 const uint32_t self=uint32_t(::getpid());
 const uint32_t denied=SECCOMP_RET_ERRNO|(EPERM&SECCOMP_RET_DATA);
 for(const long nr:{long(SYS_kill),long(SYS_tgkill),long(SYS_rt_sigqueueinfo),long(SYS_rt_tgsigqueueinfo)}){
  jump(BPF_JMP|BPF_JEQ|BPF_K,uint32_t(nr),0,4);
  stmt(BPF_LD|BPF_W|BPF_ABS,offsetof(seccomp_data,args));  // the target, a pid_t in the low 32 bits
  jump(BPF_JMP|BPF_JEQ|BPF_K,self,0,1);
  stmt(BPF_RET|BPF_K,allow);
  stmt(BPF_RET|BPF_K,denied);
 }
 rule(SYS_tkill,denied);
 rule(SYS_pidfd_send_signal,denied);
 // Calls that change something outside the process without opening a file
 // for writing. Landlock refuses the path-based ones that create, link,
 // rename, remove or truncate (all its rights are handled and only reading is
 // granted), but not the ones that change modes, owners, extended attributes
 // or times, nor any call on a descriptor already open: the helper may hold a
 // user-owned language file open for reading. All of them are refused here.
 for(const long nr:{
   // modes and owners
   long(SYS_chmod),long(SYS_fchmod),long(SYS_fchmodat),452L/*fchmodat2*/,
   long(SYS_chown),long(SYS_fchown),long(SYS_lchown),long(SYS_fchownat),
   // extended attributes (ACLs, security labels)
   long(SYS_setxattr),long(SYS_lsetxattr),long(SYS_fsetxattr),long(SYS_removexattr),long(SYS_lremovexattr),long(SYS_fremovexattr),
   463L/*setxattrat*/,466L/*removexattrat*/,
   // times
   long(SYS_utime),long(SYS_utimes),long(SYS_utimensat),long(SYS_futimesat),
   // nodes, links, renames, removal and truncation by path (Landlock refuses these as well)
   long(SYS_mknod),long(SYS_mknodat),long(SYS_link),long(SYS_linkat),long(SYS_symlink),long(SYS_symlinkat),
   long(SYS_rename),long(SYS_renameat),long(SYS_renameat2),long(SYS_unlink),long(SYS_unlinkat),long(SYS_rmdir),
   long(SYS_mkdir),long(SYS_mkdirat),long(SYS_truncate),
   // other processes: priorities, I/O priorities, memory and comparisons
   long(SYS_setpriority),long(SYS_ioprio_set),long(SYS_kcmp),440L/*process_madvise*/,448L/*process_mrelease*/,
   // shared IPC objects other processes of the same user can use
   long(SYS_shmget),long(SYS_shmat),long(SYS_shmctl),long(SYS_semget),long(SYS_semop),long(SYS_semtimedop),long(SYS_semctl),
   long(SYS_msgget),long(SYS_msgsnd),long(SYS_msgrcv),long(SYS_msgctl),long(SYS_mq_open),long(SYS_mq_unlink),
   // keyrings (keyctl kills, above)
   long(SYS_add_key),long(SYS_request_key),
   // the new mount API, beside mount (which kills)
   428L/*open_tree*/,429L/*move_mount*/,430L/*fsopen*/,431L/*fsconfig*/,432L/*fsmount*/,433L/*fspick*/,442L/*mount_setattr*/})rule(nr,denied);
 // Calls that name a process take only this one (0 or its pid): with matching
 // credentials prlimit64 could otherwise set the parent's hard RLIMIT_CPU to
 // zero, and the scheduling and page-migration calls move other processes.
 // glibc's setrlimit is prlimit64 on pid 0, so lowerDataLimit still works.
 for(const long nr:{long(SYS_prlimit64),long(SYS_sched_setaffinity),long(SYS_sched_setscheduler),long(SYS_sched_setparam),
                    long(SYS_sched_setattr),long(SYS_migrate_pages),long(SYS_move_pages)}){
  jump(BPF_JMP|BPF_JEQ|BPF_K,uint32_t(nr),0,5);
  stmt(BPF_LD|BPF_W|BPF_ABS,offsetof(seccomp_data,args));
  jump(BPF_JMP|BPF_JEQ|BPF_K,0,1,0);
  jump(BPF_JMP|BPF_JEQ|BPF_K,self,0,1);
  stmt(BPF_RET|BPF_K,allow);
  stmt(BPF_RET|BPF_K,denied);
 }
 // clone: a thread (CLONE_THREAD, which the kernel only accepts with a shared
 // address space and signal handlers) and no new namespace. Anything else
 // would be a process.
 jump(BPF_JMP|BPF_JEQ|BPF_K,uint32_t(SYS_clone),1,0);
 stmt(BPF_RET|BPF_K,allow);
 stmt(BPF_LD|BPF_W|BPF_ABS,offsetof(seccomp_data,args));  // the low 32 bits of the flags, all clone reads
 jump(BPF_JMP|BPF_JSET|BPF_K,CLONE_THREAD,1,0);
 stmt(BPF_RET|BPF_K,kill);
 jump(BPF_JMP|BPF_JSET|BPF_K,namespaceFlags,0,1);
 stmt(BPF_RET|BPF_K,kill);
 stmt(BPF_RET|BPF_K,allow);
 sock_fprog program{uint16_t(f.size()),f.data()};
 return ::syscall(SYS_seccomp,SECCOMP_SET_MODE_FILTER,SECCOMP_FILTER_FLAG_TSYNC,&program)==0;
}
QString executablePrefix(){
 char buffer[PATH_MAX+1]{};const auto n=::readlink("/proc/self/exe",buffer,PATH_MAX);
 if(n<=0)return {};
 QString path=QFile::decodeName(QByteArray(buffer,int(n)));
 for(int i=0;i<2;++i){const auto slash=path.lastIndexOf(QLatin1Char('/'));if(slash<=0)return {};path.truncate(slash);}
 return path;
}
// The fully resolved path, or empty when it does not exist.
QString resolvedPath(const QString& path){
 char buffer[PATH_MAX+1]{};
 if(!::realpath(QFile::encodeName(path).constData(),buffer))return {};
 return QFile::decodeName(buffer);
}
QString trimmed(QString path){while(path.size()>1&&path.endsWith(QLatin1Char('/')))path.chop(1);return path;}
// The user's home directory as written in the password database, and resolved.
struct Home { QString written,real; };
Home homeDirectory(){
 Home home;
 if(const auto* user=::getpwuid(::getuid());user&&user->pw_dir&&*user->pw_dir){
  home.written=trimmed(QFile::decodeName(user->pw_dir));home.real=trimmed(resolvedPath(home.written));
 }
 return home;
}
// A grant of r would reach / or the whole home directory.
bool coversHome(const QString& r,const Home& home){
 return r==QLatin1String("/")||(!home.real.isEmpty()&&(r==home.real||home.real.startsWith(r+QLatin1Char('/'))));
}
}
// Landlock grants the directory a rule's path resolves to, symlinks followed,
// so every path a rule names is resolved here first and refused when that
// lands somewhere it must not: /, the home directory or above it.
static QStringList prefixDirectories(){
 // The libraries (the AppImage's bundled engines) and put.gd's own data under
 // the helper's installation prefix. Never the prefix itself, whose tree may
 // be a home directory: a helper run from /home/alice/bin would otherwise read
 // all of /home/alice. Each directory must resolve to exactly itself under the
 // real prefix: a symlinked lib pointing at the home directory grants nothing.
 const auto home=homeDirectory();
 const auto prefix=resolvedPath(executablePrefix());
 if(prefix.isEmpty()||coversHome(prefix,home))return {};
 QStringList out;
 for(const auto* sub:{"lib","lib64","share/putgd"}){
  const auto candidate=prefix+QLatin1Char('/')+QLatin1String(sub);
  const auto real=resolvedPath(candidate);
  if(real.isEmpty()||real!=candidate||coversHome(real,home))continue;
  out.append(real);
 }
 return out;
}
QStringList safeLanguageDirectories(const QStringList& directories){
 // Absolute, no "..", resolved. One that resolves into the home directory must
 // get there without a symlink below the home directory, so a user tessdata
 // that is a symlink to somewhere else grants nothing; a home directory that
 // is itself reached through a symlink (/home -> /var/home) is fine.
 const auto home=homeDirectory();QStringList out;
 for(const auto& d:directories){
  if(!d.startsWith(QLatin1Char('/'))||d.split(QLatin1Char('/')).contains(QLatin1String("..")))continue;
  const auto real=resolvedPath(d);
  if(real.isEmpty()||coversHome(real,home)||out.contains(real))continue;
  if(!home.real.isEmpty()&&real.startsWith(home.real+QLatin1Char('/'))){
   const auto path=trimmed(d);QString below;
   if(!home.written.isEmpty()&&path.startsWith(home.written+QLatin1Char('/')))below=path.mid(home.written.size());
   else if(path.startsWith(home.real+QLatin1Char('/')))below=path.mid(home.real.size());
   else continue;  // into the home directory from outside it
   if(real!=home.real+below)continue;
  }
  out.append(real);
 }
 return out;
}
static bool isUserPrivateGroup(gid_t gid){
 if(gid!=::getegid())return false;
 long grLen=::sysconf(_SC_GETGR_R_SIZE_MAX);
 if(grLen<1024||grLen>65536)grLen=4096;
 std::vector<char> grBuf(static_cast<size_t>(grLen));
 struct group grp{};
 struct group* gr=nullptr;
 while(true){
  const int rc=::getgrgid_r(gid,&grp,grBuf.data(),grBuf.size(),&gr);
  if(rc==ERANGE&&grBuf.size()<1048576){grBuf.resize(grBuf.size()*2);continue;}
  if(rc!=0||!gr||!gr->gr_name)return false;
  break;
 }
 if(gr->gr_mem&&gr->gr_mem[0]!=nullptr)return false;
 long pwLen=::sysconf(_SC_GETPW_R_SIZE_MAX);
 if(pwLen<1024||pwLen>65536)pwLen=4096;
 std::vector<char> pwBuf(static_cast<size_t>(pwLen));
 struct passwd pwd{};
 struct passwd* pw=nullptr;
 while(true){
  const int rc=::getpwuid_r(::geteuid(),&pwd,pwBuf.data(),pwBuf.size(),&pw);
  if(rc==ERANGE&&pwBuf.size()<1048576){pwBuf.resize(pwBuf.size()*2);continue;}
  if(rc!=0||!pw||!pw->pw_name)return false;
  break;
 }
 return pw->pw_gid==gid&&std::strcmp(gr->gr_name,pw->pw_name)==0;
}
static bool ownedAndPrivate(const struct stat& st){
 if(st.st_uid!=::geteuid())return false;
 if((st.st_mode&S_IWOTH)!=0)return false;
 if((st.st_mode&S_IWGRP)!=0&&!isUserPrivateGroup(st.st_gid))return false;
 return true;
}
int openSafeModelDirectory(const QString& directory,QString& canonicalPath,int* readerLockFd){
 canonicalPath.clear();
 if(readerLockFd)*readerLockFd=-1;
 const auto rawTrimmed=trimmed(directory);
 if(rawTrimmed.isEmpty()||!rawTrimmed.startsWith(QLatin1Char('/')))return -1;
 const auto rawParts=rawTrimmed.split(QLatin1Char('/'),Qt::SkipEmptyParts);
 if(rawParts.size()<2||rawParts.contains(QLatin1String(".."))||rawParts.contains(QLatin1String(".")))return -1;
 const QString normPath=QLatin1Char('/')+rawParts.join(QLatin1Char('/'));

 const auto home=homeDirectory();
 // Preserve Atomic Linux's home-directory alias (e.g. /home/user -> /var/home/user)
 // while rejecting symlinks in every other component.
 QString walkPath=normPath;
 if(!home.written.isEmpty()&&!home.real.isEmpty()&&home.written!=home.real){
  if(normPath==home.written)return -1;
  if(normPath.startsWith(home.written+QLatin1Char('/'))){
   walkPath=home.real+normPath.mid(home.written.size());
  }
 }
 const auto walkParts=walkPath.split(QLatin1Char('/'),Qt::SkipEmptyParts);
 if(walkParts.size()<2||walkParts.contains(QLatin1String(".."))||walkParts.contains(QLatin1String(".")))return -1;
 walkPath=QLatin1Char('/')+walkParts.join(QLatin1Char('/'));
 const QString parentWalkPath=QLatin1Char('/')+walkParts.mid(0,walkParts.size()-1).join(QLatin1Char('/'));
 if(coversHome(parentWalkPath,home))return -1;

 int fd=::open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
 if(fd<0)return -1;
 int lockFd=-1;
 const auto fail=[&]() -> int {
  if(fd>=0)::close(fd);
  if(lockFd>=0)::close(lockFd);
  return -1;
 };
 for(qsizetype i=0;i<walkParts.size();++i){
  const QByteArray encoded=QFile::encodeName(walkParts[i]);
  if(encoded.isEmpty()||encoded.contains('/'))return fail();
  const int next=::openat(fd,encoded.constData(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
  ::close(fd);
  fd=next;
  if(fd<0)return fail();

  // Sol S3: enforce identical owner/private policy on the immediate parent
  // directory before locking or opening the leaf directory.
  if(i==walkParts.size()-2){
   struct stat pst{};
   if(::fstat(fd,&pst)!=0||!S_ISDIR(pst.st_mode)||!ownedAndPrivate(pst))return fail();
   if(readerLockFd){
    const QByteArray leafEncoded=QFile::encodeName(walkParts.last());
    const QByteArray lockName=QByteArrayLiteral(".putgd-rd-")+leafEncoded+QByteArrayLiteral(".lock");
    // Sol R4 #2 / R5 #1: open non-blocking (`O_NONBLOCK`) and retain ONLY a
    // read-only descriptor for the shared lock so a FIFO cannot block startup
    // and the confined OCR helper holds zero writable filesystem descriptors.
    lockFd=::openat(fd,lockName.constData(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    if(lockFd<0&&errno==ENOENT){
     const int created=::openat(fd,lockName.constData(),O_CREAT|O_EXCL|O_RDWR|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK,0600);
     if(created>=0)::close(created);
     lockFd=::openat(fd,lockName.constData(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    }
    if(lockFd<0)return fail();
    struct stat lst{};
    if(::fstat(lockFd,&lst)!=0||!S_ISREG(lst.st_mode)||!ownedAndPrivate(lst))return fail();
    int rc=-1;
    do { rc=::flock(lockFd,LOCK_SH); } while(rc!=0&&errno==EINTR);
    if(rc!=0)return fail();
    struct stat cur{};
    if(::fstatat(fd,lockName.constData(),&cur,AT_SYMLINK_NOFOLLOW)!=0||
       cur.st_dev!=lst.st_dev||cur.st_ino!=lst.st_ino){
     return fail();
    }
   }
  }
 }
 struct stat st{};
 if(::fstat(fd,&st)!=0||!S_ISDIR(st.st_mode)||!ownedAndPrivate(st))return fail();
 // Verify the opened descriptor's canonical path via /proc/self/fd to guard
 // against concurrent renames and ensure it never covers "/" or home.
 char fdBuf[PATH_MAX+1]{};
 const QByteArray procLink=QByteArrayLiteral("/proc/self/fd/")+QByteArray::number(fd);
 const ssize_t n=::readlink(procLink.constData(),fdBuf,PATH_MAX);
 if(n<=0||n>=PATH_MAX)return fail();
 fdBuf[n]='\0';
 const QString resolved=trimmed(QFile::decodeName(QByteArray(fdBuf,int(n))));
 if(resolved.isEmpty()||!resolved.startsWith(QLatin1Char('/'))||
    resolved.endsWith(QLatin1String(" (deleted)"))||
    resolved!=walkPath||coversHome(resolved,home)){
  return fail();
 }
 if(!home.real.isEmpty()&&resolved.startsWith(home.real+QLatin1Char('/'))){
  const bool underWritten=!home.written.isEmpty()&&normPath.startsWith(home.written+QLatin1Char('/'));
  const bool underReal=normPath.startsWith(home.real+QLatin1Char('/'));
  if(!underWritten&&!underReal)return fail();
 }
 canonicalPath=resolved;
 if(readerLockFd)*readerLockFd=lockFd;
 return fd;
}
QString safeModelDirectory(const QString& directory){
 QString canonical;
 const int fd=openSafeModelDirectory(directory,canonical);
 if(fd<0)return {};
 ::close(fd);
 return canonical;
}
int landlockAbi(){
 const long abi=::syscall(SYS_landlock_create_ruleset,nullptr,0,createRulesetVersion);
 return abi>0?int(abi):0;
}
bool sanitizedBuild(){
#ifdef PUTGD_OCR_SANITIZED
 return true;
#else
 return false;
#endif
}
QStringList readableDirectories(const QStringList& languageDirectories){
 // /proc/cpuinfo is read-only for CPU feature/topology detection (ONNX Runtime
 // cpuinfo, #2364); landlock() grants fsReadFile only for regular files.
 QStringList out{QStringLiteral("/usr/lib"),QStringLiteral("/usr/lib64"),QStringLiteral("/lib"),QStringLiteral("/lib64"),
                 QStringLiteral("/proc/self"),QStringLiteral("/proc/cpuinfo"),QStringLiteral("/sys/devices/system/cpu")};
#ifdef PUTGD_OCR_RUNTIME_LIBDIRS
 // ONNX Runtime loads after confinement. A split package can give its
 // library directories at build time without granting the whole store.
 const auto home=homeDirectory();
 for(const auto& path:QStringLiteral(PUTGD_OCR_RUNTIME_LIBDIRS).split(QLatin1Char(':'),Qt::SkipEmptyParts)){
  if(path.endsWith(QLatin1String("/lib"))&&resolvedPath(path)==path&&!coversHome(path,home))out.append(path);
 }
#endif
 for(const auto& d:prefixDirectories())if(!out.contains(d))out.append(d);
 for(const auto& d:safeLanguageDirectories(languageDirectories))if(!out.contains(d))out.append(d);
 return out;
}
bool confine(const Confinement& c,QString& failed,int& abi){
 failed.clear();abi=landlockAbi();
 if(::prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0)!=0){failed=QStringLiteral("no_new_privs");return false;}
#ifndef PUTGD_OCR_SANITIZED
 if(::prctl(PR_SET_DUMPABLE,0,0,0,0)!=0){failed=QStringLiteral("dumpable");return false;}
#endif
 // CPU time within what the helper inherited: a hard limit cannot be raised.
 rlimit inherited{RLIM_INFINITY,RLIM_INFINITY};::getrlimit(RLIMIT_CPU,&inherited);
 const rlim_t cpuHard=std::min(rlim_t(c.cpuSeconds+1),inherited.rlim_max);
 const rlimit none{0,0},cpu{std::min(rlim_t(c.cpuSeconds),cpuHard),cpuHard},files{rlim_t(c.descriptors),rlim_t(c.descriptors)},size{rlim_t(c.fileBytes),rlim_t(c.fileBytes)};
 if(::setrlimit(RLIMIT_CORE,&none)||(c.cpuSeconds>0&&::setrlimit(RLIMIT_CPU,&cpu))||(c.descriptors>0&&::setrlimit(RLIMIT_NOFILE,&files))||(c.fileBytes>0&&::setrlimit(RLIMIT_FSIZE,&size))){failed=QStringLiteral("rlimit");return false;}
#ifndef PUTGD_OCR_SANITIZED
 if(c.dataBytes>0){const rlimit data{rlim_t(c.dataBytes),rlim_t(c.dataBytes)};if(::setrlimit(RLIMIT_DATA,&data)){failed=QStringLiteral("rlimit");return false;}}
#endif
 if(!landlock(c.readable,c.readableFds,abi)){failed=QStringLiteral("landlock");return false;}
 if(!seccomp()){failed=QStringLiteral("seccomp");return false;}
 return true;
}
bool lowerDataLimit(qint64 bytes){
#ifdef PUTGD_OCR_SANITIZED
 Q_UNUSED(bytes);return true;
#else
 rlimit current{};if(::getrlimit(RLIMIT_DATA,&current))return false;
 if(current.rlim_cur!=RLIM_INFINITY&&rlim_t(bytes)>=current.rlim_cur)return true;
 const rlimit data{rlim_t(bytes),rlim_t(bytes)};return ::setrlimit(RLIMIT_DATA,&data)==0;
#endif
}
}
