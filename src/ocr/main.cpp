// putgd-ocr: the temporary text-recognition helper (#1428). One job, then exit.
// It is the only binary that links Tesseract, Leptonica and ZXing-cpp, and it
// needs QtCore alone: no QtGui, QtSql, QtNetwork or QtDBus. The control
// protocol and the two memfds are the contract's (TextJobChild); this file
// confines the process and hands runChild the engine.
#include "Confinement.h"
#include "Cores.h"
#include "OrtLoader.h"
#include "PaddleEngine.h"
#include "Recognize.h"
#include "TextJobChild.h"
#include "core/BuildInfo.h"
#include "core/CpuShare.h"
#include "core/PaddleModelManifest.h"
#include <QCryptographicHash>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <QString>
#include <QStringList>
#include <cstdlib>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#if defined(__SANITIZE_ADDRESS__)
#define PUTGD_OCR_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PUTGD_OCR_ASAN 1
#endif
#endif
#ifdef PUTGD_OCR_ASAN
// LeakSanitizer stops the world with a clone that is not a thread, which the
// seccomp filter kills; sanitizer builds check the helper's memory otherwise.
extern "C" const char* __asan_default_options(){return "detect_leaks=0";}
#endif

namespace {
using namespace putgd;
using namespace putgd::ocr;
// The memory budget (decision 3): peak RSS under 320 MiB with the shipped
// English data, growing by other languages' data, 384 MiB at most. It gates
// the extra engines: 128 MiB left a 4K screen on one engine (#1808); four
// engines on a dense 24 MP page peak at 258 MiB. The helper exits after the
// job, so the memory is held only while recognition runs.
// RLIMIT_DATA is about one and a half times the budget.
// In Unhinged mode (#1937) memoryBudgets() scales both to the engines, within
// half the memory available.
// RLIMIT_CPU: just above the parent's 20 s deadline for each recognition thread,
// since CPU time adds up across threads.
constexpr int cpuSecondsPerThread=21;
// Recognition stops this long after the job starts and returns what it read,
// truncated, leaving the parent's 20 s deadline time for the rest: decoding,
// the memfd, the result and the copy.
constexpr int budgetMs=16000;
// #1981: what the script check's data may add to an English-only job's data
// limit: osd.traineddata (10.6 MB) and one language's LSTM model.
constexpr qint64 scriptDataAllowance=32*1024*1024;
// The parent's data path, read before confinement: Landlock may read only
// these language directories. Relative or dotted entries are not used.
QStringList dataDirectories(){
 QStringList out;
 for(const auto& d:QString::fromLocal8Bit(qgetenv(textjob::dataPathVariable)).split(QLatin1Char(':'),Qt::SkipEmptyParts))
  if(d.startsWith(QLatin1Char('/'))&&!d.contains(QLatin1String("/../"))&&!d.endsWith(QLatin1String("/.."))&&!out.contains(d))out.append(d);
 return out;
}
}

int main(int argc,char** argv){
 if(argc==2&&std::strcmp(argv[1],"--version-json")==0){std::printf("%s\n",putgd::buildManifestJson());return 0;}
 if(argc==2&&(std::strcmp(argv[1],"--ort-probe")==0||std::strcmp(argv[1],"--verify-model")==0)){
  bool verified=true;
  for(const auto& pin:paddleManifest::entries){
   QFile file(QStringLiteral(":/paddle/")+QString::fromLatin1(pin.fileName));
   QCryptographicHash hash(QCryptographicHash::Sha256);
   if(!file.open(QIODevice::ReadOnly)||file.size()!=pin.bytes||!hash.addData(&file)||hash.result().toHex()!=pin.sha256){
    verified=false;break;
   }
  }
  if(std::strcmp(argv[1],"--verify-model")==0){
   if(verified)std::puts(paddleManifest::packId);
   return verified?0:1;
  }
  // Probe with the same read grants as bundled recognition. A configured
  // library outside them must not make an unusable engine look ready.
  Confinement confinement;confinement.readable=readableDirectories({});
  QString failed;int abi=0;
  const bool confined=confine(confinement,failed,abi);
  const auto rt=confined?OrtRuntime::load():OrtRuntime{};
  QJsonObject obj{{"bundled",verified}};
  obj.insert(QStringLiteral("available"),rt.available());
  obj.insert(QStringLiteral("version"),rt.version());
  obj.insert(QStringLiteral("library"),rt.libraryPath());
  obj.insert(QStringLiteral("error"),confined?rt.error():QStringLiteral("helper_sandbox_unavailable"));
  std::printf("%s\n",QJsonDocument(obj).toJson(QJsonDocument::Compact).constData());
  return rt.available()?0:1;
 }
 // Only the control pipes, stderr and the two memfds stay open.
 ::syscall(SYS_close_range,unsigned(textjob::outputDescriptor+1),~0u,0u);
 QString engineName=QStringLiteral("paddle");
 QString requestedModelDir;
 bool allowUnverifiedTestModel=false;
 bool cliInvalid=false;
 for(int i=1;i<argc;++i){
  const QString arg=QString::fromLocal8Bit(argv[i]);
  if(arg==QLatin1String("--engine")){
   if(i+1<argc)engineName=QString::fromLocal8Bit(argv[++i]);
   else cliInvalid=true;
  }else if(arg.startsWith(QLatin1String("--engine="))){
   engineName=arg.mid(9);
  }else if(arg==QLatin1String("--model-dir")){
   if(i+1<argc)requestedModelDir=QString::fromLocal8Bit(argv[++i]);
   else cliInvalid=true;
  }else if(arg.startsWith(QLatin1String("--model-dir="))){
   requestedModelDir=arg.mid(12);
#ifdef PUTGD_ENABLE_UNVERIFIED_TEST_MODEL
  }else if(arg==QLatin1String("--unverified-test-model")){
   allowUnverifiedTestModel=true;
#endif
  }else{
   cliInvalid=true;
  }
 }
 const bool usePaddle=(engineName==QLatin1String("paddle"));
 const bool validEngine=(engineName==QLatin1String("tesseract")||usePaddle);
 QString canonicalModelDir;
 int modelDirFd=-1;
 int modelReadLockFd=-1;
 QStringList directories;
 QStringList grantDirectories;
 QList<int> grantFds;
 QString startupError;
 if(cliInvalid||!validEngine){
  startupError=QStringLiteral("engine_unavailable");
 }else if(usePaddle&&requestedModelDir.isEmpty()&&!allowUnverifiedTestModel){
  modelDirFd=bundledModelFd;
 }else if(usePaddle){
  modelDirFd=openSafeModelDirectory(requestedModelDir,canonicalModelDir,&modelReadLockFd);
  if(modelDirFd<0||canonicalModelDir.isEmpty()){
   if(modelDirFd>=0){::close(modelDirFd);modelDirFd=-1;}
   if(modelReadLockFd>=0){::close(modelReadLockFd);modelReadLockFd=-1;}
   startupError=QStringLiteral("engine_unavailable");
  }else{
   grantFds={modelDirFd};
  }
 }else{
  directories=safeLanguageDirectories(dataDirectories());
  grantDirectories=directories;
 }
 Confinement confinement;confinement.readable=readableDirectories(grantDirectories);confinement.readableFds=grantFds;
 // The engines, counted before confinement: Landlock hides the cgroup's quota.
 // On a machine of mixed cores, one engine for each of the faster CPUs (#1929).
 // Unhinged mode (#1937): every CPU, no preference, and the memory budget the
 // free memory allows, read here too (/proc/meminfo).
 const bool unhinged=qgetenv(textjob::unhingedVariable)=="1";
 const auto cpus=unhinged?QList<int>{}:preferredCpus();
 const int threads=unhinged?workerThreads(0,std::numeric_limits<int>::max()):cpus.isEmpty()?workerThreads():std::min(workerThreads(),int(cpus.size()));
 // PaddleOCR physical-core count (capped at 6) must be measured BEFORE Landlock
 // confinement hides /sys/devices/system/cpu/*/topology/ and /sys/fs/cgroup.
 constexpr int maxPaddleThreads=6;
 int paddleThreads=1;
 if(usePaddle){
  paddleThreads=std::min(paddle::physicalCoreCount(maxPaddleThreads),workerThreads(0,maxPaddleThreads));
  if(!cpus.isEmpty())paddleThreads=std::min(paddleThreads,int(cpus.size()));
  paddleThreads=std::max(1,paddleThreads);
 }
 // The inherited hard RLIMIT_DATA bounds the scaled budget too: a limit the
 // helper can't raise to would fail its confinement.
 rlimit inherited{};const qint64 dataLimit=::getrlimit(RLIMIT_DATA,&inherited)==0&&inherited.rlim_max!=RLIM_INFINITY?qint64(inherited.rlim_max):-1;
 const auto budgets=memoryBudgets(unhinged,threads,unhinged?cpu::memoryAvailable():-1,dataLimit);
 confinement.dataBytes=budgets.ceiling*3/2;confinement.cpuSeconds=cpuSecondsPerThread*(usePaddle?paddleThreads:threads);
 confinement.fileBytes=textjob::maximumOutputBytes;confinement.descriptors=32;
 QString failed;int abi=0;
 const bool confined=confine(confinement,failed,abi);
 if(!confined)startupError=QStringLiteral("helper_sandbox_unavailable");
 // Strictly AFTER Landlock/seccomp confinement, overlap ORT dlopen + det
 // session initialization with parent writePixels() and bootstrap/activate.
 std::unique_ptr<PaddleEngine> paddleBackend;
 if(usePaddle&&startupError.isEmpty()){
  PaddleOptions paddleOptions;
  paddleOptions.modelDir=canonicalModelDir;
  paddleOptions.modelDirFd=modelDirFd;
  paddleOptions.intraOpThreads=paddleThreads;
  if(!allowUnverifiedTestModel){
   paddleOptions.requirePinnedManifest=true;
   for(std::size_t idx=0;idx<paddleManifest::entryCount;++idx){
    const auto& e=paddleManifest::entries[idx];
    const PinnedModelFile pin{QString::fromLatin1(e.fileName),qint64(e.bytes),QString::fromLatin1(e.sha256)};
    if(std::strcmp(e.fileName,"det.onnx")==0)paddleOptions.expectedDet=pin;
    else if(std::strcmp(e.fileName,"rec.onnx")==0)paddleOptions.expectedRec=pin;
    else if(std::strcmp(e.fileName,paddleManifest::dictFileName)==0)paddleOptions.expectedDict=pin;
    else if(std::strcmp(e.fileName,"LICENSE")==0)paddleOptions.expectedLicense=pin;
   }
  }
  paddleBackend=std::make_unique<PaddleEngine>(std::move(paddleOptions));
  // Apply preferred hybrid-CPU affinity before spawning preWarm() so the
  // detector thread pool inherits the performance-core mask (preserve the
  // inherited mask when no preferred CPUs were selected).
  if(!cpus.isEmpty()){
   cpu_set_t set;CPU_ZERO(&set);
   for(const int c:cpus)if(c>=0&&c<CPU_SETSIZE)CPU_SET(c,&set);
   if(CPU_COUNT(&set)>0)(void)::sched_setaffinity(0,sizeof set,&set);
  }
  paddleBackend->preWarm();
 }
 const textjob::Engine engine=[&](const textjob::InputImage& image,const textjob::Options& options,const QStringList&,TextResult& result)->textjob::ChildFailure {
  JobOptions job;job.languages=options.languages;job.strictLanguages=options.languagesRequired;
  // Emoji from the colour plane (#1748), named by the templates built in.
  job.colour={image.colour,image.width,image.height,image.colourStride,image.releaseColour};job.emojiTemplates=&EmojiTemplates::builtIn();
  job.words=options.words;job.candidates=options.candidates;job.directories=directories;job.budgetMs=budgetMs;job.threads=threads;job.memoryBudget=budgets.base;job.memoryCeiling=budgets.ceiling;job.cpus=cpus;
  // More engines, more second reads in the cap: four engines or fewer keep it.
  if(unhinged)job.secondReadScale=std::max(1.0,threads/4.0);
  // #1981: lines in another script may be read again in its language.
  job.detectScript=options.detectScript;
  // An English-only job's data limit comes down to one and a half times the
  // budget; with the script check, plus room for its osd and language data.
  if(job.languages==QStringList{QStringLiteral("eng")}&&!lowerDataLimit((budgets.base+(job.detectScript?scriptDataAllowance:0))*3/2))return {QStringLiteral("helper_sandbox_unavailable"),{}};
  JobResult recognized;
  if(usePaddle){
   if(!paddleBackend)return {QStringLiteral("engine_unavailable"),{}};
   recognized=recognizeImage({image.data,image.width,image.height,image.stride},job,paddleBackend.get());
   paddleBackend.reset();
   if(modelDirFd>=0){::close(modelDirFd);modelDirFd=-1;}
   if(modelReadLockFd>=0){::close(modelReadLockFd);modelReadLockFd=-1;}
  }else{
   recognized=recognizeImage({image.data,image.width,image.height,image.stride},job);
  }
  if(!recognized.error.isEmpty())return {recognized.error,recognized.failedLanguage};
  result=toTextResult(recognized,job);
  return {};
 };
 const int status=textjob::runChild(argc,argv,engine,startupError);
 paddleBackend.reset();
 if(modelDirFd>=0){::close(modelDirFd);modelDirFd=-1;}
 if(modelReadLockFd>=0){::close(modelReadLockFd);modelReadLockFd=-1;}
 // One job, then out, without exit's destructors and without waiting for an
 // engine thread the job left behind at its time budget (still in an Init or
 // a recognition that overran): the result and checkpoint are already sent
 // and accepted, and nothing such a thread does can reach them.
 std::fflush(nullptr);
 ::_exit(status);
}
