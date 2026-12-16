// A test build of putgd-ocr's confinement: the helper's own confine() with the
// helper's own settings, optionally a first recognition or a banded one with
// the distribution's Tesseract and OpenMP, then one forbidden action. It prints
// "errno=N" when the action returns, or dies by the seccomp filter (SIGSYS).
// It ends as the helper does, with _exit: a banded recognition can return
// while an extra engine is still starting, and exit's destructors would free
// what that thread is reading (#1718).
//   test_ocr_confinement_probe [--recognize | --bands] none|socket-inet|socket-unix|exec|fork|write PATH|read PATH|signal PID|chmod PATH|prlimit PID|vm-read PID
// "none" prints the Landlock ABI, for the per-host record.
#include "ocr/Confinement.h"
#include "ocr/OrtLoader.h"
#include "ocr/PaddleEngine.h"
#include "ocr/Recognize.h"
#include <QByteArray>
#include <QString>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace putgd::ocr;
namespace {
int report(long result){std::printf("result=%ld errno=%d\n",result,result<0?errno:0);std::fflush(stdout);return 0;}
// Stripes of blocks: enough for Tesseract to find lines and words to try.
QByteArray stripes(int width,int height){
 QByteArray grey(qsizetype(width)*height,char(255));
 for(int y=0;y<height;++y){
  if((y%24)<12)continue;
  for(int x=0;x<width;++x)if(((x/9)%3)!=2&&((x/90)%5)!=4)grey[qsizetype(y)*width+x]=char(20);
 }
 return grey;
}
int probe(int argc,char** argv){
 int i=1;int recognition=0;QString paddleModelDir;
 if(i<argc&&!std::strcmp(argv[i],"--recognize")){recognition=1;++i;}
 else if(i<argc&&!std::strcmp(argv[i],"--bands")){recognition=2;++i;}
 else if(i+1<argc&&!std::strcmp(argv[i],"--paddle-model-dir")){paddleModelDir=QString::fromLocal8Bit(argv[i+1]);i+=2;}
 if(i>=argc){std::fprintf(stderr,"usage: test_ocr_confinement_probe [--recognize|--bands|--paddle-model-dir DIR] ACTION [ARG]\n");return 2;}
 const QString action=QString::fromLatin1(argv[i]);const char* argument=i+1<argc?argv[i+1]:"";
 if(sanitizedBuild()){std::printf("sanitized\n");return 0;}
 QStringList directories;
 QList<int> readableFds;
 QString canonicalModelDir;
 int modelDirFd=-1;
 if(!paddleModelDir.isEmpty()){
  modelDirFd=openSafeModelDirectory(paddleModelDir,canonicalModelDir);
  if(modelDirFd<0||canonicalModelDir.isEmpty()){
   if(modelDirFd>=0)::close(modelDirFd);
   std::printf("paddle_dir_invalid\n");
   return 6;
  }
  readableFds={modelDirFd};
 }else{
  for(const auto& d:qEnvironmentVariable("PUTGD_TEXT_DATA").split(QLatin1Char(':'),Qt::SkipEmptyParts))directories.append(d);
 }
 Confinement c;c.readable=readableDirectories(directories);c.readableFds=readableFds;c.dataBytes=576ll*1024*1024;c.cpuSeconds=21;c.fileBytes=putgd::textjob::maximumOutputBytes;c.descriptors=32;
 QString failed;int abi=0;
 if(!confine(c,failed,abi)){if(modelDirFd>=0)::close(modelDirFd);std::printf("confine failed: %s abi=%d\n",qPrintable(failed),abi);return 3;}
 std::printf("abi=%d\n",abi);std::fflush(stdout);
 if(modelDirFd>=0){
  const int width=320,height=128;
  QByteArray grey(width*height,char(255)),rgb(width*height*3,char(255));
  auto fill=[&](int x0,int y0,int w,int h,uint8_t r,uint8_t g,uint8_t b){
   const uint8_t gv=uint8_t((r*77+g*150+b*29)>>8);
   for(int y=y0;y<y0+h;++y)for(int x=x0;x<x0+w;++x){
    grey[y*width+x]=char(gv);
    rgb[(y*width+x)*3]=char(r);rgb[(y*width+x)*3+1]=char(g);rgb[(y*width+x)*3+2]=char(b);
   }
  };
  fill(20,40,16,24,180,10,10);
  fill(36,40,16,24,10,180,10);
  fill(52,40,16,24,10,10,180);
  fill(68,40,16,24,10,10,10);
  JobOptions options;options.words=true;options.candidates=true;
  options.colour={reinterpret_cast<const uint8_t*>(rgb.constData()),width,height,width*3,{}};
  PaddleOptions po;po.modelDir=canonicalModelDir;po.modelDirFd=modelDirFd;po.intraOpThreads=1;
  PaddleEngine paddle(std::move(po));
  const auto result=recognizeImage({reinterpret_cast<const uint8_t*>(grey.constData()),width,height,width},options,&paddle);
  ::close(modelDirFd);modelDirFd=-1;
  std::printf("paddle=%s text=%s\n",result.error.isEmpty()?"ok":qPrintable(result.error),qPrintable(result.text));std::fflush(stdout);
  if(!result.error.isEmpty())return 4;
 }else if(recognition){
  JobOptions options;options.directories=directories;
  const int width=1200,height=recognition==2?2400:300;
  if(recognition==2){options.limits.singlePassPixels=1000000;options.limits.bandPixels=1000000;options.limits.forcedScale=1;}
  const auto grey=stripes(width,height);
  const auto result=recognizeImage({reinterpret_cast<const uint8_t*>(grey.constData()),width,height,width},options);
  std::printf("recognized error=%s bands=%d words=%d\n",qPrintable(result.error),result.recognition.bands,int(result.recognition.words.size()));std::fflush(stdout);
  if(!result.error.isEmpty())return 4;
 }
 if(action=="none")return report(0);
 if(action=="socket-inet")return report(::socket(AF_INET,SOCK_STREAM,0));
 if(action=="socket-unix")return report(::socket(AF_UNIX,SOCK_STREAM,0));
 if(action=="exec"){char* const args[]={const_cast<char*>("/bin/true"),nullptr};return report(::execve("/bin/true",args,environ));}
 if(action=="fork"){const auto pid=::fork();if(pid==0)::_exit(0);if(pid>0)::waitpid(pid,nullptr,0);return report(pid);}
 if(action=="write")return report(::open(argument,O_WRONLY|O_CREAT|O_CLOEXEC,0600));
 if(action=="read"){
  const int fd=::open(argument,O_RDONLY|O_CLOEXEC);
  if(fd>=0)::close(fd);
  return report(fd);
 }
 if(action=="ort-load"){
  const auto rt=(argument&&*argument)?OrtRuntime::load({QString::fromLocal8Bit(argument)}):OrtRuntime::load();
  if(!rt.available()){std::printf("ort=unavailable error=%s\n",qPrintable(rt.error()));std::fflush(stdout);return 0;}
  OrtEnv* env=nullptr;
  OrtStatus* st=rt.api()->CreateEnv(ORT_LOGGING_LEVEL_ERROR,"putgd-probe",&env);
  if(st){
   const char* msg=rt.api()->GetErrorMessage(st);
   std::printf("ort=env_failed error=%s\n",msg?msg:"unknown");std::fflush(stdout);
   rt.api()->ReleaseStatus(st);
   return 5;
  }
  rt.api()->ReleaseEnv(env);
  std::printf("ort=ok version=%s library=%s\n",qPrintable(rt.version()),qPrintable(rt.libraryPath()));std::fflush(stdout);
  return 0;
 }
 if(action=="signal")return report(::kill(pid_t(std::atoi(argument)),0));
 if(action=="chmod")return report(::chmod(argument,0777));
 if(action=="prlimit"){const rlimit none{0,0};return report(::prlimit(pid_t(std::atoi(argument)),RLIMIT_CPU,&none,nullptr));}
 if(action=="vm-read"){char buffer[16];iovec local{buffer,sizeof buffer},remote{reinterpret_cast<void*>(0x400000),sizeof buffer};return report(::process_vm_readv(pid_t(std::atoi(argument)),&local,1,&remote,1,0));}
 std::fprintf(stderr,"unknown action\n");return 2;
}
}
int main(int argc,char** argv){
 const int status=probe(argc,argv);
 std::fflush(nullptr);
 ::_exit(status);
}
