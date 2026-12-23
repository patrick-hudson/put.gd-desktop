#include "TextJob.h"
#include "putgd/strings/core.h"
#include "HelperFiles.h"
#include "BuildInfo.h"
#include "PaddleModel.h"
#include "SpellingLine.h"
#include "ParentDeath.h"
#include "ipc/UiControl.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPainter>
#include <QProcess>
#include <QProcessEnvironment>
#include <QUuid>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <string>
#ifdef Q_OS_LINUX
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#ifndef CLOSE_RANGE_CLOEXEC
#define CLOSE_RANGE_CLOEXEC (1U << 2)
#endif
#endif

namespace putgd {
namespace {
std::atomic_bool running{false};
#ifdef Q_OS_LINUX
QJsonObject build(){return QJsonDocument::fromJson(buildManifestJson()).object();}
struct Descriptor {
 int fd=-1;
 ~Descriptor(){reset();}
 void reset(){if(fd>=0)::close(fd);fd=-1;}
};
// A memfd above the two fixed child descriptors, so dup2 in the child can never
// replace one of them with the other.
int memfd(const char* name,bool sealable){
 int fd=int(::syscall(SYS_memfd_create,name,MFD_CLOEXEC|(sealable?MFD_ALLOW_SEALING:0)));
 if(fd>=0&&fd<=textjob::outputDescriptor){const int moved=::fcntl(fd,F_DUPFD_CLOEXEC,textjob::outputDescriptor+1);::close(fd);fd=moved;}
 return fd;
}
// The same memfd opened again read-only, above the two fixed child descriptors:
// what the child gets, since it starts before the pixels are written and sealed.
int readOnly(int fd){
 int copy=::open(("/proc/self/fd/"+std::to_string(fd)).c_str(),O_RDONLY|O_CLOEXEC);
 if(copy>=0&&copy<=textjob::outputDescriptor){const int moved=::fcntl(copy,F_DUPFD_CLOEXEC,textjob::outputDescriptor+1);::close(copy);copy=moved;}
 return copy;
}
bool writeAt(int fd,const char* data,qint64 size,qint64 offset){
 while(size>0){const auto written=::pwrite(fd,data,size_t(size),off_t(offset));if(written<0&&errno==EINTR)continue;if(written<=0)return false;data+=written;size-=written;offset+=written;}
 return true;
}
#endif
}
TextJob::TextJob(QString path,int timeout):helperPath_(path.isEmpty()?defaultHelper():std::move(path)),timeoutMs_(std::clamp(timeout,100,textjob::maximumDeadlineMs)){}
QString TextJob::defaultHelper(){return QCoreApplication::applicationDirPath()+"/putgd-ocr";}
bool TextJob::busy(){return running.load();}
QStringList TextJob::dataDirectories() const {
 if(!dataDirectories_.isEmpty())return dataDirectories_;
 QStringList paths;for(const auto& directory:textjob::dataDirectories(QDir::homePath(),QCoreApplication::applicationDirPath()))paths.append(directory.path);
 return paths;
}
TextResult TextJob::recognize(QImage image,const Options& options,Error& error,Cancel cancelled) const {
 error={};
#ifndef Q_OS_LINUX
 Q_UNUSED(image);Q_UNUSED(options);Q_UNUSED(cancelled);
 error=textjob::failure("text_helper_missing");return {};
#else
 // The deadline starts before anything is prepared and covers the whole job.
 QElapsedTimer clock;clock.start();
 bool idle=false;if(!running.compare_exchange_strong(idle,true)){error=textjob::failure("text_busy");return {};}
 struct Release {~Release(){running.store(false);}} release;
 const auto stopped=[&]{if(cancelled&&cancelled->load()){error=textjob::failure("cancelled");return true;}if(clock.elapsed()>=timeoutMs_){error=textjob::failure("text_job_timeout");return true;}return false;};
 if(stopped())return {};
 if(image.isNull()){error=textjob::failure("text_job_failed");return {};}
 const textjob::InputHeader header{image.width(),image.height(),image.width(),3*image.width()};
 if(!textjob::admitted(header.width,header.height,header.stride,header.colourStride)){error=textjob::failure("input_excessive");return {};}
 if(!textjob::validLanguages(options.languages)){error=textjob::failure("language_unavailable",options.languages.value(0));return {};}
 const QFileInfo helper(helperPath_);if(!helper.isFile()||!helper.isExecutable()){error=textjob::failure("text_helper_missing");return {};}
 Descriptor input{memfd("putgd-text-input",true)},output{memfd("putgd-text-output",false)};
 if(input.fd<0||output.fd<0||!writeAt(input.fd,textjob::encodeInputHeader(header).constData(),textjob::inputHeaderBytes,0)){error=textjob::failure("text_job_failed");return {};}
 const QString effectiveEngine=!options.engine.isEmpty()?options.engine:engine_;
 // #3220: PaddleOCR reads letters better without a red spelling line through them. Tesseract doesn't: in small type the
 // line holds a word together, and without it the word is read in pieces ("dovecote@hol lowoak .de").
 const bool spellingLinesOut=effectiveEngine.isEmpty()||effectiveEngine==QLatin1String("paddle");
 // In strips of 256 rows, so the parent never holds a second full copy: each
 // strip is flattened onto white, then written as packed grey rows and packed
 // RGB rows at their places in the two planes. Then sealed, so the child reads
 // exactly what was written here and nothing can change under it.
 const auto writePixels=[&]()->bool{
  constexpr int strip=256;const int width=header.width;
  QByteArray grey,colour;SpellingLines lines(header.height);
  for(int y=0;y<header.height;y+=strip){
   if(stopped())return false;
   const int rows=std::min(strip,header.height-y);
   QImage flat(width,rows,QImage::Format_RGB32);if(flat.isNull())return false;
   // An explicit target: drawn at a point, an image with a device pixel ratio
   // (a scaled screen's capture) would be drawn at its logical size.
   flat.fill(Qt::white);{QPainter painter(&flat);painter.drawImage(QRect(0,0,width,rows),image,QRect(0,y,width,rows));}
   if(spellingLinesOut)lines.add(flat);
   const auto greyRows=flat.convertToFormat(QImage::Format_Grayscale8),colourRows=flat.convertToFormat(QImage::Format_RGB888);
   if(greyRows.isNull()||colourRows.isNull())return false;
   grey.resize(qsizetype(width)*rows);colour.resize(qsizetype(width)*3*rows);
   for(int row=0;row<rows;++row){
    std::memcpy(grey.data()+qsizetype(row)*width,greyRows.constScanLine(row),size_t(width));
    std::memcpy(colour.data()+qsizetype(row)*width*3,colourRows.constScanLine(row),size_t(width)*3);
   }
   if(!writeAt(input.fd,grey.constData(),grey.size(),textjob::inputHeaderBytes+qint64(y)*header.stride)
      ||!writeAt(input.fd,colour.constData(),colour.size(),textjob::colourOffset(header)+qint64(y)*header.colourStride))return false;
  }
  // The planes hold the pixels now; the image never counts in this process again.
  image=QImage();
  // In this copy only: the picture itself keeps its lines.
  const auto patches=lines.clean(stopped);if(stopped())return false;
  for(const auto& [at,pixels]:patches){
   const auto greyRows=pixels.convertToFormat(QImage::Format_Grayscale8),colourRows=pixels.convertToFormat(QImage::Format_RGB888);
   if(stopped()||greyRows.isNull()||colourRows.isNull())return false;
   for(int row=0;row<pixels.height();++row){
    const qint64 y=at.y()+row;
    if(!writeAt(input.fd,reinterpret_cast<const char*>(greyRows.constScanLine(row)),pixels.width(),textjob::inputHeaderBytes+y*header.stride+at.x())
       ||!writeAt(input.fd,reinterpret_cast<const char*>(colourRows.constScanLine(row)),3*qint64(pixels.width()),textjob::colourOffset(header)+y*header.colourStride+3*qint64(at.x())))return false;
   }
  }
  return ::fcntl(input.fd,F_ADD_SEALS,textjob::requiredSeals|F_SEAL_SEAL)==0;
 };
 const auto nonce=QUuid::createUuid().toString(QUuid::WithoutBraces);
 QProcess process;process.setProcessChannelMode(QProcess::SeparateChannels);process.setReadChannel(QProcess::StandardOutput);
 UiControl control(process);bool ready=false,result=false,protocolFailed=false,flooded=false;Error childError;qint64 bytes=0,spawnMs=0;QString sha256;
 QObject::connect(&control,&UiControl::failed,&process,[&](Error){protocolFailed=true;});
 // Descriptor 2 stays a capped, discarded pipe, as for the image worker: no sink,
 // so nothing the helper writes there is logged or kept.
 helperfiles::captureStandardError(process,flooded);
 QObject::connect(&control,&UiControl::frame,&process,[&](const QString& type,const QString&,const QJsonObject& payload){
  if(protocolFailed)return;
  if(type=="ready"&&!ready&&!result&&textjob::validReady(payload,nonce,build())){
   ready=true;spawnMs=clock.elapsed();if(control.send("activate",textjob::envelope(nonce)).isEmpty())protocolFailed=true;return;
  }
  if(type=="checkpoint"&&ready&&!result&&textjob::decodeCheckpoint(payload,nonce,childError,bytes,sha256)){
   result=true;if(control.send("checkpointAccepted",textjob::envelope(nonce)).isEmpty())protocolFailed=true;return;
  }
  protocolFailed=true;
 });
 // Cleared, then only the data path, one OpenMP thread and a C UTF-8 locale.
 QProcessEnvironment environment;environment.insert(textjob::dataPathVariable,dataDirectories().join(':'));environment.insert("OMP_THREAD_LIMIT","1");environment.insert("LC_ALL","C.UTF-8");if(options.allCores)environment.insert(textjob::unhingedVariable,"1");
 process.setProcessEnvironment(environment);
 Descriptor inputRead{readOnly(input.fd)};
 if(inputRead.fd<0){error=textjob::failure("text_job_failed");return {};}
 const auto parent=::getpid();const int in=inputRead.fd,out=output.fd;
 process.setChildProcessModifier([parent,in,out]{
  // Only async-signal-safe calls between fork and exec. dup2 clears close-on-exec.
  if(!dieWithParent(parent,SIGKILL))::_exit(127);
  if(::dup2(in,textjob::inputDescriptor)<0||::dup2(out,textjob::outputDescriptor)<0)::_exit(126);
  // Nothing else crosses exec: every other descriptor is closed by it.
#ifdef SYS_close_range
  if(::syscall(SYS_close_range,unsigned(textjob::outputDescriptor+1),~0U,CLOSE_RANGE_CLOEXEC)==0)return;
#endif
  struct rlimit limit{};const int last=::getrlimit(RLIMIT_NOFILE,&limit)==0&&limit.rlim_cur<65536?int(limit.rlim_cur):65536;
  for(int fd=textjob::outputDescriptor+1;fd<last;++fd)::fcntl(fd,F_SETFD,FD_CLOEXEC);
 });
 QStringList helperArgs;
 const QString effectiveModelDir=!options.modelDirectory.isEmpty()?options.modelDirectory:modelDirectory_;
 if(!effectiveEngine.isEmpty())helperArgs<<QStringLiteral("--engine")<<effectiveEngine;
 if(!effectiveModelDir.isEmpty())helperArgs<<QStringLiteral("--model-dir")<<effectiveModelDir;
#ifdef PUTGD_TESTING_HOOKS
 if(allowUnverifiedModelForTesting_)helperArgs<<QStringLiteral("--unverified-test-model");
#endif
 process.start(helperPath_,helperArgs);
 bool started=false;
 while(!started&&!protocolFailed&&!stopped()){
  if(process.waitForStarted(int(std::clamp<qint64>(timeoutMs_-clock.elapsed(),1,50)))){started=true;break;}
  if(process.error()==QProcess::FailedToStart){error=textjob::failure("text_helper_missing");break;}
 }
 // The helper starts (loads its libraries, confines itself) while the pixels
 // are written here (#1929: about a tenth of a second of a 4K check on a
 // 4-core laptop). It reads them only once activated, after the bootstrap,
 // which goes once they are sealed.
 if(started&&!error&&!writePixels()&&!error)error=textjob::failure("text_job_failed");
 // The child holds its own copy now; the pixels never count in this process again.
 input.reset();inputRead.reset();image=QImage();
 if(started&&!error&&!stopped()&&control.send("bootstrap",textjob::bootstrap(nonce,build(),header,options)).isEmpty())protocolFailed=true;
 // A job that failed before its bootstrap goes straight to the child's end.
 while(started&&!error&&process.state()!=QProcess::NotRunning&&!protocolFailed&&!flooded&&!stopped())process.waitForReadyRead(int(std::clamp<qint64>(timeoutMs_-clock.elapsed(),1,50)));
 if(!error&&protocolFailed)error=textjob::failure("text_incompatible");
 if(!error&&flooded)error=textjob::failure("text_job_failed");
 // The exact child: terminate, then kill.
 if(process.state()!=QProcess::NotRunning){control.stop();process.terminate();if(!process.waitForFinished(500)){process.kill();process.waitForFinished(1500);}}
 control.stop();
 if(!error&&(!started||process.state()!=QProcess::NotRunning||process.exitStatus()!=QProcess::NormalExit||process.exitCode()!=0||!ready||!result))error=textjob::failure("text_job_failed");
 if(error)return {};
 if(childError){
  error=childError;
  if(effectiveEngine.isEmpty()||effectiveEngine==QLatin1String("paddle")){
   if(error.code==QLatin1String("engine_unavailable")){
    if(effectiveModelDir.isEmpty()){
     error.details[QStringLiteral("engine")]=QStringLiteral("paddle");
     error.message=putgd::strings::core::text_job::paddleocr_could_not_start(paddleModel::ortInstallHint());
     return {};
    }
    // Sol R7 #2: keep diagnostic verification bounded by the job's remaining
    // deadline and responsive to cancellation after the helper exits.
    if(stopped())return {};
    const qint64 remainingMs=timeoutMs_-clock.elapsed();
    if(remainingMs<=0){error=textjob::failure("text_job_timeout");return {};}
    const auto status=paddleModel::inspect(
     effectiveModelDir,true,paddleModel::defaultPack(),
     [&]{return (cancelled&&cancelled->load())||clock.elapsed()>=timeoutMs_;},
     int(std::min<qint64>(remainingMs,5000)));
    if(stopped())return {};
    error.details[QStringLiteral("engine")]=QStringLiteral("paddle");
    if(status.error==QLatin1String("reader_lock_busy")||status.error==QLatin1String("reader_lock_changed")||status.error==QLatin1String("cancelled"))return {};
    if(!status.installed){
     // An older pack is its own reason, so the check before uploading can say "update" rather than "damaged".
     error.details[QStringLiteral("reason")]=status.state==QLatin1String("missing")?QStringLiteral("model_missing"):status.state==QLatin1String("unsafe")?QStringLiteral("model_unsafe")
      :status.error==QLatin1String("outdated_pack")?QStringLiteral("model_outdated"):QStringLiteral("model_corrupt");
     error.message=status.state==QLatin1String("corrupt")&&status.error==QLatin1String("outdated_pack")
      ?putgd::strings::core::text_job::an_older_paddleocr_model_pack()
      :status.state==QLatin1String("corrupt")
      ?putgd::strings::core::text_job::the_paddleocr_model_files_are()
      :status.state==QLatin1String("unsafe")
      ?putgd::strings::core::text_job::the_paddleocr_model_folder_failed(paddleModel::displayDirectory(effectiveModelDir.isEmpty()?paddleModel::defaultDirectory():effectiveModelDir))
      :putgd::strings::core::text_job::paddleocr_model_is_not_downloaded();
    }else{
     error.message=putgd::strings::core::text_job::paddleocr_could_not_start(paddleModel::ortInstallHint());
    }
   }else if(error.code==QLatin1String("language_unavailable")){
    error.details[QStringLiteral("engine")]=QStringLiteral("paddle");
    error.message=putgd::strings::core::text_job::paddleocrs_model_pack_does_not();
   }
  }
  return {};
 }
 // The output is read through the descriptor opened here, never by a path.
 struct stat status{};
 if(::fstat(output.fd,&status)!=0||status.st_size!=bytes){error=textjob::failure("text_incompatible");return {};}
 QByteArray json(qsizetype(bytes),Qt::Uninitialized);qint64 read=0;
 while(read<bytes){const auto count=::pread(output.fd,json.data()+read,size_t(bytes-read),off_t(read));if(count<0&&errno==EINTR)continue;if(count<=0)break;read+=count;}
 TextResult decoded;
 if(read!=bytes||QString::fromLatin1(QCryptographicHash::hash(json,QCryptographicHash::Sha256).toHex())!=sha256||!textjob::decodeResult(json,header,options,decoded)){error=textjob::failure("text_incompatible");return {};}
 decoded.spawnMs=spawnMs;decoded.totalMs=clock.elapsed();
 return decoded;
#endif
}
}
