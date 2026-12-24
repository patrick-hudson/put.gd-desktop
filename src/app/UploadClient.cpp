// GLib first: Qt's keyword macros (signals) must not reach its headers.
#include <gio/gio.h>
#include "UploadClient.h"
#include "LocalIpc.h"
#include "LocalServer.h"
#include "ResidentSession.h"
#include "client/SessionProtocol.h"
#include "core/HostEnvironment.h"
#include "core/NotificationServer.h"
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDeadlineTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <chrono>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "putgd/strings/core.h"
#include "putgd/strings/resident.h"
namespace putgd::UploadClient {
// One synchronous request over the resident's raw session socket (LocalIpc),
// with SessionClient's envelope, deadlines and error codes: the request is
// never replayed once it reached the socket (outcomeUnknown), a missing or
// silent resident is client_unavailable or client_timeout, and a reply that
// breaks the protocol is invalid_response.
QJsonObject request(const QString& socketPath,const QString& method,const QJsonObject& params,Error& error,int deadlineMs){
 error={};
 const auto wireId=QUuid::createUuid().toString(QUuid::WithoutBraces);
 const auto frame=SessionProtocol::encodeRequest(wireId,socketPath,method,params);
 if(frame.size()>SessionProtocol::maximumRequest){error={"request_too_large",putgd::strings::resident::upload_client::request_too_large(),{}};return {};}
 const auto exchange=exchangeLocalSession(socketPath,frame,deadlineMs>0?deadlineMs:SessionProtocol::deadlineMs(method),SessionProtocol::maximumResponse);
 const auto unknown=[&](Error e){if(exchange.sent)e.details["outcomeUnknown"]=true;return e;};
 if(!exchange.connected||exchange.errorCode=="transport_failed"){error=unknown({"client_unavailable",putgd::strings::resident::upload_client::cannot_exchange_a_complete_response(),{}});return {};}
 if(exchange.errorCode=="activation_timeout"){error=unknown({"client_timeout",putgd::strings::resident::upload_client::resident_request_exceeded_its_deadline(),{}});return {};}
 QJsonObject result;
 if(!exchange.errorCode.isEmpty()||!SessionProtocol::decodeReply(exchange.response,wireId,error,result)){error=SessionProtocol::invalidResponse(exchange.sent);return {};}
 return result;
}
// The notice is on screen and its button waits for this: a resident that hangs is not waited for.
constexpr int recordDeadlineMs=2000;
bool recordNotice(const QString& socketPath,const QString& code,const QString& message){
 Error error;request(socketPath,"errors.record",{{"kind","upload"},{"code",code},{"message",message.left(4096)}},error,recordDeadlineMs);return !error;
}
namespace {
// Every systemd-run call: newer systemd expands ${...} in a scope's arguments,
// so a selected /somewhere/${USER}.txt would otherwise become another file.
const QStringList& scopeArguments() {static const QStringList value{"--user","--scope","--quiet","--expand-environment=no","--"};return value;}
// One starter at a time, and how long a cold start may take: the resident
// AppRun's sycoca rebuild and journal recovery come before the socket answers.
constexpr int startDeadlineMs=60000;
// URI resolution has one deadline, shared by the batch call and any per-URI calls.
constexpr int resolveDeadlineMs=30000;
// The resident refuses requests over 1 MiB; leave room for the envelope.
constexpr qsizetype requestBudget=1024*1024-4096;
constexpr int pollIntervalMs=250;
const char* const scopedVariable="PUTGD_UPLOAD_SCOPED";
const char* const startedFdVariable="PUTGD_UPLOAD_STARTED_FD";
// In a forked child before execve: nothing this client holds is passed on.
// The AppImage runtime's descriptor for its mount (fd 1023) would otherwise
// keep the client's mount alive for the resident's whole lifetime.
void closeInherited(int keep=-1){
 const auto range=[](unsigned first,unsigned last){
#ifdef SYS_close_range
  if(::syscall(SYS_close_range,first,last,0)==0)return;
#endif
  for(unsigned fd=first;fd<=last&&fd<65536;++fd)::close(int(fd));
 };
 if(keep<3){range(3,~0U);return;}
 if(keep>3)range(3,unsigned(keep)-1);
 range(unsigned(keep)+1,~0U);
}

QString executablePath(){return QFileInfo(QStringLiteral("/proc/self/exe")).canonicalFilePath();}
QString binaryDirectory(){return QFileInfo(executablePath()).absolutePath();}
// The private-library wrapper beside the binary, as login startup runs it.
QString systemLauncher(){const auto launcher=QDir(binaryDirectory()).filePath("putgd-launcher");return QFileInfo::exists(launcher)?launcher:executablePath();}

QList<QByteArray> environmentList(const QProcessEnvironment& environment){QList<QByteArray> list;for(const auto& key:environment.keys())list.append((key+'='+environment.value(key)).toLocal8Bit());return list;}
struct CStrings {
 QList<QByteArray> storage;std::vector<char*> pointers;
 explicit CStrings(QList<QByteArray> values):storage(std::move(values)){for(auto& value:storage)pointers.push_back(value.data());pointers.push_back(nullptr);}
 char** data(){return pointers.data();}
};
QList<QByteArray> encoded(const QStringList& values){QList<QByteArray> list;for(const auto& value:values)list.append(QFile::encodeName(value));return list;}

// Ends a wait when the server closes or uses one notification.
class NotificationWait final:public QObject {
 Q_OBJECT
public:
 explicit NotificationWait(QEventLoop& loop):loop_(loop) {}
 void track(uint id) {id_=id;}
public Q_SLOTS:
 void closed(uint id,uint) {if(id_&&id==id_)loop_.quit();}
 void invoked(uint id,const QString&) {if(id_&&id==id_)loop_.quit();}
private:
 uint id_=0;QEventLoop& loop_;
};
// How long the client stays to keep a notice on screen (see notify()).
constexpr int noticeHoldMs=120000;
// What the user sees: put.gd's own notification, the same server the resident uses.
// The client stays on the session bus until the notice is closed or used, for at
// most noticeHoldMs: Cinnamon ties a notice named "put.gd" to an open put.gd
// window and removes it the moment its sender leaves the bus.
// `unrecorded`: the error log's code for a refusal the resident doesn't know of, empty when it recorded it itself.
void notify(const QString& title,const QString& body,const QString& unrecorded){
 const auto bytes=(title+": "+body).toUtf8();std::fwrite(bytes.constData(),1,size_t(bytes.size()),stderr);std::fputc('\n',stderr);
 // The notice goes by itself, so it is kept where the person can look it up. No resident is started for it.
 const auto keep=[&]{if(!unrecorded.isEmpty())UploadClient::recordNotice(LocalServer::defaultSocketPath(),unrecorded,body);};
 // No notification server: the same notice in a dialog, or nothing shows at all.
 const auto dialog=[&]{
  keep();
  auto environment=host::environment();
  const auto libraries=withoutPrivateLibraries(environment.value("LD_LIBRARY_PATH"),binaryDirectory());
  if(libraries.isEmpty())environment.remove("LD_LIBRARY_PATH");else environment.insert("LD_LIBRARY_PATH",libraries);
  showDialog(title,body,environment);
 };
 auto bus=QDBusConnection::sessionBus();if(!bus.isConnected()){dialog();return;}
 // The AppImage integration names its stable icon copy; AppRun's points into a per-launch mount.
 const auto iconFile=qEnvironmentVariable("PUTGD_UPLOAD_ICON");
 const auto icon=QDir::isAbsolutePath(iconFile)&&QFileInfo(iconFile).isFile()?iconFile:putgd::notifications::appIcon();
 auto call=QDBusMessage::createMethodCall("org.freedesktop.Notifications","/org/freedesktop/Notifications","org.freedesktop.Notifications","Notify");
 // Resident: Cinnamon otherwise removes put.gd's notices at once while a put.gd window has focus.
 auto hints=putgd::notifications::noticeHints(true);hints.insert("desktop-entry",putgd::notifications::desktopEntry());hints.insert("resident",true);
 // A default action: clicking the notice then reports ActionInvoked, which ends the client's wait.
 call.setArguments({QStringLiteral("put.gd"),uint(0),icon,title.left(512),body.left(4096),QStringList{"default",putgd::strings::resident::upload_client::dismiss()},hints,10000});
 // Subscribed before Notify: a close that comes at once is delivered once the loop runs.
 QEventLoop loop;NotificationWait held(loop);
 bus.connect("org.freedesktop.Notifications","/org/freedesktop/Notifications","org.freedesktop.Notifications","NotificationClosed",&held,SLOT(closed(uint,uint)));
 bus.connect("org.freedesktop.Notifications","/org/freedesktop/Notifications","org.freedesktop.Notifications","ActionInvoked",&held,SLOT(invoked(uint,QString)));
 const auto reply=bus.call(call,QDBus::Block,5000);
 if(reply.type()!=QDBusMessage::ReplyMessage||reply.arguments().isEmpty()){dialog();return;}
 held.track(reply.arguments().first().toUInt());
 keep();
 QTimer::singleShot(noticeHoldMs,&loop,&QEventLoop::quit);
 loop.exec();
}
void refuse(const QString& body,bool recorded=false){notify(putgd::strings::resident::upload_client::upload_didnt_start(),body,recorded?QString():QStringLiteral("upload_not_started"));}
// After the resident accepted the files it may have got further than reading them,
// so these never say the upload didn't start.
void unconfirmed(const QString& body){notify(putgd::strings::resident::upload_client::upload_status_unknown(),body,QStringLiteral("upload_unconfirmed"));}

// Leaving the file manager's .service: re-exec under a scope of our own. The
// re-executed client reports that it started through an inherited pipe, so a
// systemd-run that can't make the scope leaves this process to go on in place.
int leaveServiceCgroup(int argc,char** argv){
 if(qEnvironmentVariableIsSet(scopedVariable))return -1;
 QFile cgroup(QStringLiteral("/proc/self/cgroup"));
 if(!cgroup.open(QIODevice::ReadOnly)||!leafUnitIsService(cgroup.read(64*1024)))return -1;
 auto environment=QProcessEnvironment::systemEnvironment();
 const auto runner=host::findProgram("systemd-run",environment);if(runner.isEmpty())return -1;
 int started[2];if(::pipe2(started,O_CLOEXEC)!=0)return -1;
 // systemd-run is a host program: no private SDK libraries; the wrapper adds them again.
 const auto libraries=withoutPrivateLibraries(environment.value("LD_LIBRARY_PATH"),binaryDirectory());
 if(libraries.isEmpty())environment.remove("LD_LIBRARY_PATH");else environment.insert("LD_LIBRARY_PATH",libraries);
 environment.insert(scopedVariable,"1");environment.insert(startedFdVariable,QString::number(started[1]));
 QStringList arguments{runner};arguments<<scopeArguments()<<systemLauncher();
 QList<QByteArray> argumentBytes=encoded(arguments);for(int i=1;i<argc;++i)argumentBytes.append(QByteArray(argv[i]));
 CStrings childArguments(argumentBytes),childEnvironment(environmentList(environment));
 const pid_t child=::fork();
 if(child<0){::close(started[0]);::close(started[1]);return -1;}
 if(child==0){closeInherited(started[1]);::fcntl(started[1],F_SETFD,0);::execve(childArguments.data()[0],childArguments.data(),childEnvironment.data());::_exit(127);}
 ::close(started[1]);
 char byte=0;ssize_t count;do count=::read(started[0],&byte,1);while(count<0&&errno==EINTR);
 ::close(started[0]);
 int status=0;
 if(count==1){while(::waitpid(child,&status,0)<0&&errno==EINTR){}return WIFEXITED(status)?WEXITSTATUS(status):1;}
 while(::waitpid(child,&status,0)<0&&errno==EINTR){}
 return -1;
}
void reportScoped(){
 if(!qEnvironmentVariableIsSet(startedFdVariable))return;
 bool ok=false;const int fd=qEnvironmentVariableIntValue(startedFdVariable,&ok);
 if(ok&&fd>2){const char one='1';[[maybe_unused]]const auto written=::write(fd,&one,1);::close(fd);}
 qunsetenv(startedFdVariable);
}

// `gio info` for the AppImage: the host's gio, with the host's own GIO modules
// (the image bundles GLib without them), in an English UTF-8 output locale.
// Plain C would print é as ?, matching a different real file.
struct Child { QByteArray out; bool complete=false; bool notRun=false; int exitCode=-1; };
Child runBounded(const QString& program,const QStringList& arguments,const QProcessEnvironment& environment,const QDeadlineTimer& deadline){
 Child result;
 int out[2],err[2];if(::pipe2(out,O_CLOEXEC)!=0)return result;if(::pipe2(err,O_CLOEXEC)!=0){::close(out[0]);::close(out[1]);return result;}
 QStringList all{program};all<<arguments;CStrings childArguments(encoded(all)),childEnvironment(environmentList(environment));
 const pid_t pid=::fork();
 if(pid<0){for(int fd:{out[0],out[1],err[0],err[1]})::close(fd);return result;}
 if(pid==0){
  const int null=::open("/dev/null",O_RDONLY);if(null>=0)::dup2(null,0);
  ::dup2(out[1],1);::dup2(err[1],2);closeInherited();
  ::execve(childArguments.data()[0],childArguments.data(),childEnvironment.data());::_exit(127);
 }
 ::close(out[1]);::close(err[1]);
 ::fcntl(out[0],F_SETFL,O_NONBLOCK);::fcntl(err[0],F_SETFL,O_NONBLOCK);
 // Both pipes drain together, so a child that fills stderr can't stall.
 bool outOpen=true,errOpen=true;char chunk[16384];
 while((outOpen||errOpen)&&!deadline.hasExpired()){
  pollfd fds[2]={{outOpen?out[0]:-1,POLLIN,0},{errOpen?err[0]:-1,POLLIN,0}};
  const int ready=::poll(fds,2,int(qMin<qint64>(deadline.remainingTime(),1000)));
  if(ready<0&&errno!=EINTR)break;
  for(int i=0;i<2;++i){
   if(!fds[i].revents)continue;
   const auto count=::read(fds[i].fd,chunk,sizeof(chunk));
   if(count>0){if(i==0&&result.out.size()<16*1024*1024)result.out.append(chunk,count);}
   else if(count==0||(errno!=EAGAIN&&errno!=EINTR)){if(i==0)outOpen=false;else errOpen=false;}
  }
 }
 ::close(out[0]);::close(err[0]);
 int status=0;
 if(outOpen||errOpen){
  // The deadline passed: TERM, then KILL a second later, and always reap.
  ::kill(pid,SIGTERM);
  for(int i=0;i<20&&::waitpid(pid,&status,WNOHANG)==0;++i)::usleep(50000);
  if(::waitpid(pid,&status,WNOHANG)==0){::kill(pid,SIGKILL);while(::waitpid(pid,&status,0)<0&&errno==EINTR){}}
  result.out.clear();return result;
 }
 // Output closed: the child is ending; wait for it inside the same deadline.
 while(!deadline.hasExpired()){const auto done=::waitpid(pid,&status,WNOHANG);if(done==pid)break;if(done<0&&errno!=EINTR)break;::usleep(10000);}
 if(::waitpid(pid,&status,WNOHANG)==0){::kill(pid,SIGKILL);while(::waitpid(pid,&status,0)<0&&errno==EINTR){}result.out.clear();return result;}
 result.complete=WIFEXITED(status);
 // Our failed execve above, or the dynamic loader or shell: the program never ran.
 if(result.complete)result.exitCode=WEXITSTATUS(status);
 result.notRun=result.exitCode==126||result.exitCode==127;
 if(!result.complete)result.out.clear();
 return result;
}
// The in-process GIO queries share the URI deadline: a timer thread cancels them
// when it passes, so a stalled GVfs backend can't keep the client from reporting.
class QueryDeadline {
public:
 explicit QueryDeadline(int ms):timer_([this,ms]{std::unique_lock lock(mutex_);if(!wake_.wait_for(lock,std::chrono::milliseconds(ms),[this]{return done_;}))g_cancellable_cancel(cancellable_);}) {}
 ~QueryDeadline(){{std::lock_guard lock(mutex_);done_=true;}wake_.notify_one();timer_.join();g_object_unref(cancellable_);}
 GCancellable* cancellable() const {return cancellable_;}
private:
 GCancellable* cancellable_=g_cancellable_new();
 std::mutex mutex_;std::condition_variable wake_;bool done_=false;
 std::thread timer_;
};
GioAnswer hostGioInfo(const QStringList& uris){
 GioAnswer answer;if(uris.isEmpty())return answer;
 const QDeadlineTimer deadline(resolveDeadlineMs);
 auto environment=host::environment();
 const auto gio=host::findProgram("gio",environment);if(gio.isEmpty()){answer.unavailable=true;return answer;}
 environment.insert("LC_ALL","C.UTF-8");
 for(const char* name:{"LANGUAGE","CHARSET","G_FILENAME_ENCODING","G_BROKEN_FILENAMES"})environment.remove(QString::fromLatin1(name));
 // C.UTF-8 comes from distribution packaging; trust gio's output only in a UTF-8 charset.
 const auto locale=host::findProgram("locale",environment);
 if(locale.isEmpty()||runBounded(locale,{"charmap"},environment,deadline).out.trimmed()!="UTF-8"){answer.unavailable=true;return answer;}
 QStringList arguments{"info","-a","standard::type,standard::target-uri"};arguments<<uris;
 const auto batch=runBounded(gio,arguments,environment,deadline);
 if(batch.notRun){answer.unavailable=true;return answer;}
 if(batch.complete)answer.found=parseGioInfo(batch.out);
 for(const auto& uri:uris){
  if(answer.found.contains(normalizedUri(uri))||deadline.hasExpired())continue;
  const auto single=runBounded(gio,{"info","-a","standard::type,standard::target-uri",uri},environment,deadline);
  if(single.notRun)answer.unavailable=true;
  if(single.complete)answer.found.insert(parseGioInfo(single.out));
 }
 return answer;
}

QJsonObject request(const QString& method,const QJsonObject& params,Error& error){return UploadClient::request(LocalServer::defaultSocketPath(),method,params,error);}
void sleepMs(int ms){QEventLoop loop;QTimer::singleShot(ms,&loop,&QEventLoop::quit);loop.exec();}

// #490: a resident left from an ended login session is retired, never used.
enum class Probe { Running, Absent, Failed };
Probe probeResident(){
 const auto path=LocalServer::defaultSocketPath();ResidentSession session;
 const auto activation=activateLocalSession(path,{},[&session](const LocalPeer& peer){
  if(peer.pid<=0)return true;
  session=residentSession(*LoginSessions::system(),peer.pid,QCoreApplication::applicationPid());
  return !session.ended;
 });
 if(!activation.connected)return Probe::Absent;
 if(!activation.refused)return Probe::Running;
 return retireResident(path,activation.peer).done?Probe::Absent:Probe::Failed;
}

// The resident runs detached in a scope of its own, from $HOME, so it never
// keeps the file manager's working directory (a USB stick) busy or lives in
// its cgroup. Plain setsid exec when there is no systemd-run or it fails.
struct Start { pid_t pid=-1; bool scoped=false; };
Start startResident(bool appImage,const QString& appImagePath,bool scoped){
 auto environment=appImage?host::environment():QProcessEnvironment::systemEnvironment();
 QString program;
 if(appImage)program=appImagePath;
 else {
  program=systemLauncher();
  const auto libraries=withoutPrivateLibraries(environment.value("LD_LIBRARY_PATH"),binaryDirectory());
  if(libraries.isEmpty())environment.remove("LD_LIBRARY_PATH");else environment.insert("LD_LIBRARY_PATH",libraries);
 }
 // The resident skips its no-tray Settings window for this start; activation
 // tokens belong to the click that ran this client, not to a later window.
 environment.insert("PUTGD_STARTED_FOR_UPLOAD","1");
 for(const char* name:{"XDG_ACTIVATION_TOKEN","DESKTOP_STARTUP_ID",scopedVariable,startedFdVariable})environment.remove(QString::fromLatin1(name));
 const auto runner=scoped?host::findProgram("systemd-run",environment):QString();
 QStringList arguments;
 if(!runner.isEmpty())arguments<<runner<<scopeArguments();
 arguments<<program<<"--background";
 CStrings childArguments(encoded(arguments)),childEnvironment(environmentList(environment));
 const auto home=QFile::encodeName(QDir::homePath());
 const pid_t pid=::fork();
 if(pid==0){
  ::setsid();if(::chdir(home.constData())!=0&&::chdir("/")!=0)::_exit(127);
  const int null=::open("/dev/null",O_RDWR);if(null>=0){::dup2(null,0);::dup2(null,1);::dup2(null,2);}
  closeInherited();
  ::execve(childArguments.data()[0],childArguments.data(),childEnvironment.data());::_exit(127);
 }
 return {pid,!runner.isEmpty()};
}

// The start lock: an O_CLOEXEC descriptor (the resident never inherits it),
// polled without blocking because flock has no timeout.
int takeStartLock(const QDeadlineTimer& deadline){
 const auto directory=LocalServer::defaultRuntimeDirectory();if(directory.isEmpty())return -1;
 QDir().mkpath(directory);QFile::setPermissions(directory,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);
 const auto path=QFile::encodeName(QDir(directory).filePath("start.lock"));
 const int fd=::open(path.constData(),O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);if(fd<0)return -1;
 while(::flock(fd,LOCK_EX|LOCK_NB)!=0){
  if(errno!=EWOULDBLOCK&&errno!=EINTR){::close(fd);return -1;}
  if(deadline.hasExpired()){::close(fd);return -1;}
  // Another client is starting the resident; it may be up already.
  if(probeLocalSession(LocalServer::defaultSocketPath(),200)==LocalSessionState::Connected){::close(fd);return -2;}
  ::usleep(100000);
 }
 return fd;
}
// Cold start: one starter, the resident started once, and the socket awaited.
bool ensureResident(bool appImage,const QString& appImagePath){
 const QDeadlineTimer deadline(startDeadlineMs);
 for(int attempt=0;attempt<2;++attempt){
  const auto probe=probeResident();
  if(probe==Probe::Running)return true;
  if(probe==Probe::Failed)return false;
  const int lock=takeStartLock(deadline);
  if(lock==-2)continue;
  if(lock<0)return false;
  const auto unlock=qScopeGuard([lock]{::close(lock);});
  if(probeLocalSession(LocalServer::defaultSocketPath(),200)==LocalSessionState::Connected)return true;
  auto started=startResident(appImage,appImagePath,true);
  if(started.pid<0)return false;
  while(!deadline.hasExpired()){
   if(probeLocalSession(LocalServer::defaultSocketPath(),200)==LocalSessionState::Connected)return true;
   int status=0;
   // A scope that could not be made ends at once; start the resident without one.
   if(started.pid>0&&::waitpid(started.pid,&status,WNOHANG)==started.pid){
    if(!started.scoped)return false;
    started=startResident(appImage,appImagePath,false);if(started.pid<0)return false;
    continue;
   }
   ::usleep(200000);
  }
  return false;
 }
 return probeResident()==Probe::Running;
}
}

bool requested(int argc,char** argv){return argc>=2&&std::strcmp(argv[1],"--upload")==0;}
int firstPath(int argc,char** argv,bool& encrypt){
 encrypt=argc>=3&&std::strcmp(argv[2],"--encrypt")==0;
 const int separator=encrypt?3:2;
 return argc>separator&&std::strcmp(argv[separator],"--")==0?separator+1:-1;
}
QJsonObject sendUpload(const Requester& send,const QJsonObject& params,Error& error){
 error={};
 if(params.contains("encrypt")) {
  const auto capabilities=send("capabilities",{},error);
  // Nothing was uploaded whatever happened to this question, so it is a definite "didn't start".
  if(error){error.details.remove("outcomeUnknown");return {};}
  // Only a resident that says it takes encrypt (and refuses an untested destination up front) gets the files.
  if(!capabilities["uploadFiles"].toObject()["encrypt"].toBool()){error={"resident_outdated",putgd::strings::resident::upload_client::put_gd_was_updated_quit(),{}};return {};}
 }
 return send("upload.files",params,error);
}

bool leafUnitIsService(const QByteArray& cgroup){
 for(const auto& line:cgroup.split('\n')){
  // cgroup v2 only: "0::/user.slice/.../app.slice/dbus-:1.2-org.gnome.Nautilus@0.service".
  if(!line.startsWith("0::"))continue;
  const auto path=line.mid(3).trimmed();const auto leaf=path.mid(path.lastIndexOf('/')+1);
  return leaf.endsWith(".service");
 }
 return false;
}
QString withoutPrivateLibraries(const QString& libraryPath,const QString& binaryDirectory){
 const auto prefix=QDir::cleanPath(binaryDirectory+"/..")+"/lib";QStringList kept;
 for(const auto& entry:libraryPath.split(':')){
  const auto clean=QDir::cleanPath(entry);
  if(!entry.isEmpty()&&clean.startsWith(prefix)&&clean.endsWith("/putgd"))continue;
  kept.append(entry);
 }
 while(!kept.isEmpty()&&kept.last().isEmpty())kept.removeLast();
 return kept.join(':');
}
QString normalizedUri(const QString& uri){
 const auto bytes=uri.toUtf8();GError* error=nullptr;
 GUri* parsed=g_uri_parse(bytes.constData(),GUriFlags(G_URI_FLAGS_ENCODED|G_URI_FLAGS_PARSE_RELAXED),&error);
 if(!parsed){g_clear_error(&error);return uri;}
 // Scheme and host compare case-blind, and a scheme's default port is the same as none.
 static const QHash<QString,int> defaultPorts{{"sftp",22},{"ssh",22},{"smb",445},{"ftp",21},{"ftps",990},{"dav",80},{"http",80},{"davs",443},{"https",443},{"afp",548},{"nfs",2049}};
 const auto scheme=QString::fromUtf8(g_uri_get_scheme(parsed)).toLower();
 const auto host=g_uri_get_host(parsed)?QString::fromUtf8(g_uri_get_host(parsed)).toLower().toUtf8():QByteArray();
 int port=g_uri_get_port(parsed);if(port==defaultPorts.value(scheme,-2))port=-1;
 char* text=g_uri_join(G_URI_FLAGS_ENCODED,scheme.toUtf8().constData(),g_uri_get_userinfo(parsed),g_uri_get_host(parsed)?host.constData():nullptr,port,g_uri_get_path(parsed),g_uri_get_query(parsed),g_uri_get_fragment(parsed));
 g_uri_unref(parsed);
 const auto result=QString::fromUtf8(text);g_free(text);
 return result;
}
bool decodedNewline(const QString& uri){
 const auto decoded=QByteArray::fromPercentEncoding(uri.toUtf8());
 return decoded.contains('\n')||decoded.contains('\r')||uri.contains('\n')||uri.contains('\r');
}
QHash<QString,QString> parseGioInfo(const QByteArray& output){
 QHash<QString,QString> found;QString current,path;QByteArray target;
 // A record's local path, else the local file its target URI names: Recent and
 // Starred items (recent://, starred://) have only a target (#1105).
 const auto settle=[&]{
  if(!current.isEmpty()&&path.isEmpty()&&target.startsWith("file:"))
   if(char* local=g_filename_from_uri(target.constData(),nullptr,nullptr)){path=QFile::decodeName(local);g_free(local);}
  if(!current.isEmpty()&&QDir::isAbsolutePath(path))found.insert(current,path);
  current.clear();path.clear();target.clear();
 };
 for(const auto& line:output.split('\n')){
  if(line.startsWith("uri: ")){settle();current=normalizedUri(QString::fromUtf8(line.mid(5)));continue;}
  if(line.startsWith("local path: "))path=QFile::decodeName(line.mid(12));
  else if(line.trimmed().startsWith("standard::target-uri: "))target=line.trimmed().mid(22);
 }
 settle();
 return found;
}
Resolution resolve(const QStringList& arguments,bool appImage,const GioInfo& gioInfo){
 Resolution result;QStringList remote;QList<int> remoteIndexes;
 QStringList paths(arguments.size());QList<bool> resolved(arguments.size(),false);
 static const QRegularExpression scheme(QStringLiteral("^[A-Za-z][A-Za-z0-9+.-]*:"));
 std::optional<QueryDeadline> deadline;
 for(int i=0;i<arguments.size();++i){
  const auto& argument=arguments[i];
  if(argument.startsWith('/')){paths[i]=argument;resolved[i]=true;continue;}
  if(!scheme.match(argument).hasMatch()||decodedNewline(argument))continue;
  const auto bytes=argument.toUtf8();
  if(appImage){
   // file:// needs no GIO module: the image's GLib decodes it in-process.
   if(argument.startsWith(QLatin1String("file:"),Qt::CaseInsensitive)){
    if(char* path=g_filename_from_uri(bytes.constData(),nullptr,nullptr)){paths[i]=QFile::decodeName(path);g_free(path);resolved[i]=QDir::isAbsolutePath(paths[i]);}
    continue;
   }
   remote.append(argument);remoteIndexes.append(i);continue;
  }
  // DEB/RPM: the host's GIO with its own modules, GVfs's FUSE paths included.
  GFile* file=g_file_new_for_uri(bytes.constData());
  char* path=g_file_get_path(file);
  // Recent and Starred items have no path of their own, only a target URI.
  // Recent, Starred and Trash items name a local file through their target; remote schemes aren't queried.
  const bool shortcut=argument.startsWith(QLatin1String("recent:"),Qt::CaseInsensitive)||argument.startsWith(QLatin1String("starred:"),Qt::CaseInsensitive)||argument.startsWith(QLatin1String("trash:"),Qt::CaseInsensitive);
  if(!path&&shortcut&&!deadline)deadline.emplace(resolveDeadlineMs);
  if(!path&&shortcut)if(GFileInfo* info=g_file_query_info(file,G_FILE_ATTRIBUTE_STANDARD_TARGET_URI,G_FILE_QUERY_INFO_NONE,deadline->cancellable(),nullptr)){
   // Only a file:// target: decoding it needs no GVfs call that could stall.
   if(const char* target=g_file_info_get_attribute_string(info,G_FILE_ATTRIBUTE_STANDARD_TARGET_URI);target&&g_str_has_prefix(target,"file:"))path=g_filename_from_uri(target,nullptr,nullptr);
   g_object_unref(info);
  }
  if(path){paths[i]=QFile::decodeName(path);g_free(path);resolved[i]=QDir::isAbsolutePath(paths[i]);}
  g_object_unref(file);
 }
 if(!remote.isEmpty()&&gioInfo){
  const auto answer=gioInfo(remote);
  for(int n=0;n<remote.size();++n){const auto path=answer.found.value(normalizedUri(remote[n]));if(QDir::isAbsolutePath(path)){paths[remoteIndexes[n]]=path;resolved[remoteIndexes[n]]=true;}else if(answer.unavailable)result.needingGio.append(remote[n]);}
 }
 for(int i=0;i<arguments.size();++i)(resolved[i]?result.paths:result.unresolved).append(resolved[i]?paths[i]:arguments[i]);
 return result;
}
QString noticeName(const QString& argument){
 const QUrl url(argument);
 if(!url.isValid())return argument.left(120);
 if(!url.fileName().isEmpty()&&!argument.startsWith(QLatin1String("recent:"),Qt::CaseInsensitive))return url.fileName();
 // A share's root has no file name; a password in its URI must not reach the notice.
 return url.toString(QUrl::RemoveUserInfo|QUrl::RemoveQuery|QUrl::RemoveFragment).left(120);
}
bool residentLacksUpload(const QString& code,const std::function<QString()>& codeWithoutParameters){
 if(code=="unknown_method")return true;
 return code=="invalid_request"&&codeWithoutParameters()=="unknown_method";
}
QStringList unreachableOverFuse(const QJsonArray& files,const QString& runtimeDirectory){
 QStringList names;const auto root=QDir(runtimeDirectory).filePath("gvfs")+'/';
 for(const auto& value:files){
  const auto file=value.toObject();const auto path=file["path"].toString();
  if(file["code"].toString()!="source_missing"||!path.startsWith(root))continue;
  // The resident's own check just returned, so this can't stall on a live mount.
  if(!QFileInfo::exists(root+path.mid(root.size()).section('/',0,0)))names.append(QFileInfo(path).fileName());
 }
 return names;
}
bool showDialog(const QString& title,const QString& body,const QProcessEnvironment& environment){
 if(environment.value("DISPLAY").isEmpty()&&environment.value("WAYLAND_DISPLAY").isEmpty())return false;
 // xmessage doesn't wrap.
 static const QRegularExpression line(QStringLiteral("(.{1,72})(\\s+|$)"));
 auto wrapped=body;wrapped.replace(line,QStringLiteral("\\1\n"));
 const QList<std::pair<QString,QStringList>> tools{
  {"zenity",{"--error","--no-markup","--title="+title,"--text="+body}},
  {"kdialog",{"--title",title,"--error",body}},
  {"xmessage",{"-center",title+"\n\n"+wrapped}}};
 for(const auto& [program,arguments]:tools){
  const auto path=host::findProgram(program,environment);if(path.isEmpty())continue;
  QElapsedTimer shown;shown.start();
  const auto child=runBounded(path,arguments,environment,QDeadlineTimer(noticeHoldMs));
  // Closed with its window's X, zenity and xmessage don't exit 0, but it was seen: no second
  // dialog. One still up at the deadline may never have opened a window, so the next one tries.
  if(child.exitCode==0||(child.complete&&shown.elapsed()>1000))return true;
 }
 return false;
}

int run(int argc,char** argv){
 // #2119: --encrypt, from an "Upload encrypted with put.gd" entry. A build before it
 // has no such option and refuses the whole command line, so it never uploads them plainly.
 bool encrypt=false;const int first=firstPath(argc,argv,encrypt);
 if(first<0){std::fputs(qUtf8Printable(putgd::strings::resident::upload_client::usage()+'\n'),stderr);return 2;}
 reportScoped();
 // Both are read before the host environment is built, which drops them.
 const auto installation=host::installationClass();const bool appImage=installation=="appimage";
 const auto appImagePath=appImage?qEnvironmentVariable("APPIMAGE"):QString();
 // DEB/RPM leave a D-Bus-activated file manager's cgroup here; the AppImage's
 // stable launcher does it on the host, before the image is mounted.
 if(!appImage)if(const int status=leaveServiceCgroup(argc,argv);status>=0)return status;
 QStringList arguments;for(int i=first;i<argc;++i)arguments.append(QFile::decodeName(argv[i]));
 // Everything is resolved and checked before a Qt application object exists:
 // Qt would treat a selected "-platform" or "--style" as its own option.
 const auto resolution=resolve(arguments,appImage,hostGioInfo);
 int fakeArgc=1;char* fakeArgv[]={argv[0],nullptr};
 QCoreApplication application(fakeArgc,fakeArgv);
 QCoreApplication::setOrganizationName("putgd");QCoreApplication::setApplicationName("putgd");
 if(arguments.isEmpty()){refuse(putgd::strings::resident::upload_client::no_files_were_selected());return 2;}
 if(!resolution.unresolved.isEmpty()){
  const auto listed=[](const QStringList& items){
   QStringList names;for(const auto& item:items.mid(0,8))names.append(noticeName(item));
   auto shown=names.value(0);for(qsizetype i=1;i<names.size();++i)shown=putgd::strings::core::list::middle(shown,names[i]);
   return items.size()>8?putgd::strings::resident::upload_client::names_and_more(shown,items.size()-8):shown;
  };
  auto others=resolution.unresolved;for(const auto& item:resolution.needingGio)others.removeOne(item);
  const auto noPath=putgd::strings::resident::upload_client::couldnt_read_these_items_because(listed(others));
  if(resolution.needingGio.isEmpty())refuse(noPath);
  else{const auto gio=putgd::strings::resident::upload_client::no_gio(listed(resolution.needingGio));refuse(others.isEmpty()?gio:putgd::strings::resident::upload_client::lines(gio,noPath));}
  return 1;
 }
 QJsonObject params{{"paths",QJsonArray::fromStringList(resolution.paths)},{"installation",installation}};
 // The destination's own passphrase setting applies; the resident refuses rather than send them unencrypted.
 if(encrypt)params["encrypt"]=QJsonObject{{"enabled",true}};
 if(QJsonDocument(params).toJson(QJsonDocument::Compact).size()>requestBudget){
  refuse(putgd::strings::resident::upload_client::too_many_items_were_selected(resolution.paths.size()));return 1;
 }
 if(appImage&&(appImagePath.isEmpty()||!QFileInfo(appImagePath).isFile())){refuse(putgd::strings::resident::upload_client::couldnt_find_the_put_gd());return 1;}
 if(!ensureResident(appImage,appImagePath)){refuse(putgd::strings::resident::upload_client::put_gd_didnt_start_open());return 1;}
 // initializing is a refusal before any operation exists, so it is safe to resend.
 const QDeadlineTimer ready(startDeadlineMs);
 Error error;QJsonObject accepted;
 for(;;){
  accepted=sendUpload([](const QString& method,const QJsonObject& body,Error& e){return request(method,body,e);},params,error);
  if(error.code!="initializing"||ready.hasExpired())break;
  sleepMs(pollIntervalMs);
 }
 // A destination rule's refusal (an image host's Other uploads, say): the resident says it with its own action
 // ("Choose what happens"), not as a failure, so this client posts nothing of its own (build note 3).
 if(isRuleRefusal(error))return 1;
 if(error){
  const bool recorded=error.details.contains("errorLogId");
  const auto fuseGone=unreachableOverFuse(error.details["files"].toArray(),qEnvironmentVariable("XDG_RUNTIME_DIR"));
  if(residentLacksUpload(error.code,[]{Error probe;request("upload.files",{},probe);return probe.code;}))refuse(putgd::strings::resident::upload_client::put_gd_was_just_updated());
  // #2119: a resident without capabilities.uploadFiles.encrypt never receives an encrypted upload.
  else if(error.code=="resident_outdated")refuse(error.message);
  else if(!fuseGone.isEmpty()){
   // The resident's own list still reports whatever else this selection had wrong.
   const bool others=error.details["files"].toArray().size()>fuseGone.size();
   auto names=fuseGone.value(0);for(qsizetype i=1;i<qMin<qsizetype>(8,fuseGone.size());++i)names=putgd::strings::core::list::middle(names,fuseGone[i]);
   const auto unreachable=putgd::strings::resident::upload_client::network_items_unreachable(names);
   refuse(others?putgd::strings::resident::upload_client::lines(unreachable,error.message):unreachable,recorded);
  }
  else if(error.details["outcomeUnknown"].toBool())notify(putgd::strings::resident::upload_client::upload_status_unknown(),putgd::strings::resident::upload_client::put_gd_didnt_confirm_the(),QStringLiteral("upload_unconfirmed"));
  else if(error.code=="client_unavailable"||error.code=="client_timeout")refuse(putgd::strings::resident::upload_client::put_gd_isnt_responding_again());
  else if(error.code=="initializing")refuse(putgd::strings::resident::upload_client::put_gd_is_still_starting());
  else refuse(error.message.isEmpty()?error.code:error.message,recorded);
  return 1;
 }
 // Wait until put.gd holds its own copy: a KIO temporary copy or a GVfs file
 // must stay readable until then. Any state past acquiring ends the wait.
 // A request that split (Other uploads) waits for every part's copy (build note 5).
 QStringList ids;for(const auto& value:accepted["operations"].toArray())if(value.isString())ids.append(value.toString());
 if(ids.isEmpty())ids.append(accepted["operationId"].toString());
 int result=0;
 for(const auto& id:std::as_const(ids))for(;;){
  Error inspectError;const auto operation=request("operation.inspect",{{"id",id}},inspectError);
  if(inspectError){
   if(inspectError.code=="client_unavailable"||inspectError.code=="client_timeout"||inspectError.code=="operation_not_found")
    unconfirmed(putgd::strings::resident::upload_client::put_gd_stopped_responding_before());
   else unconfirmed(inspectError.message.isEmpty()?inspectError.code:inspectError.message);
   return 1;
  }
  const auto state=operation["state"].toString();
  if(state=="accepted"||state=="acquiring"){sleepMs(pollIntervalMs);continue;}
  // The resident announces a failed operation itself; an interrupted one it doesn't.
  if(state=="interrupted"){notify(putgd::strings::resident::upload_client::upload_interrupted(),putgd::strings::resident::upload_client::put_gd_stopped_before_the(),{});return 1;}
  if(state=="failed"||state=="cancelled")result=1;
  break;
 }
 return result;
}
}
#include "UploadClient.moc"
