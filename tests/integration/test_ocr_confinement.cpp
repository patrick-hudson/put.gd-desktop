// putgd-ocr's confinement, from inside a test build of the helper (#1428): each
// forbidden thing fails. Every case is its own confined process and runs after
// a banded recognition with the distribution's Tesseract and OpenMP, so the
// filter is shown to hold on every thread the engine started. Runs in the CI
// containers too, where Landlock and seccomp have to be shown to work.
#include "core/TextJob.h"
#include "ocr/Confinement.h"
#include "ocr/OrtLoader.h"
#include "ocr/PaddleEngine.h"
#include "../fixtures/ocr/PaddleTestModels.h"
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QImage>
#include <QPainter>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <unistd.h>

namespace {
QString dataDirectory(){
 for(const auto& d:{QStringLiteral("/usr/share/tesseract-ocr/5/tessdata"),QStringLiteral("/usr/share/tesseract/tessdata"),QStringLiteral("/usr/share/tessdata")})
  if(QFileInfo::exists(d+QStringLiteral("/eng.traineddata")))return d;
 return {};
}
}
class OcrConfinement final:public QObject {
 Q_OBJECT
 QTemporaryDir home_{QDir::homePath()+QStringLiteral("/.putgd-ocr-probe-XXXXXX")};
private slots:
 void forbidden_data(){
  QTest::addColumn<QString>("action");QTest::addColumn<QString>("argument");
  QTest::addColumn<int>("errorOrSignal");  // a positive errno, or minus the signal that killed it
  QTest::addColumn<bool>("fromHome");      // run a copy of the probe installed under the home-like directory
  QVERIFY(home_.isValid());
  {
   // The Landlock ABI of this kernel, for the record kept per target.
   QProcess abi;abi.start(qEnvironmentVariable("PUTGD_OCR_PROBE"),{QStringLiteral("none")});
   if(abi.waitForFinished(30000))qInfo("%s",abi.readAllStandardOutput().split('\n').value(0).constData());
  }
  const auto secret=home_.filePath(QStringLiteral("secret.txt"));
  QFile file(secret);QVERIFY(file.open(QIODevice::WriteOnly));file.write("synthetic");file.close();
  const QString parent=QString::number(::getpid());
  QTest::newRow("socket")<<"socket-inet"<<""<<EPERM<<false;
  QTest::newRow("unix-socket")<<"socket-unix"<<""<<EPERM<<false;
  QTest::newRow("exec")<<"exec"<<""<<-SIGSYS<<false;
  QTest::newRow("child-process")<<"fork"<<""<<-SIGSYS<<false;
  QTest::newRow("write-home")<<"write"<<home_.filePath(QStringLiteral("written"))<<EACCES<<false;
  QTest::newRow("read-outside")<<"read"<<secret<<EACCES<<false;
  QTest::newRow("other-process-memory")<<"vm-read"<<parent<<-SIGSYS<<false;
  // Below Landlock ABI 6 only the seccomp filter stops this.
  QTest::newRow("signal-parent")<<"signal"<<parent<<EPERM<<false;
  // Metadata a write ban does not cover, and another process's limits.
  QTest::newRow("chmod-home")<<"chmod"<<secret<<EPERM<<false;
  QTest::newRow("parent-limit")<<"prlimit"<<parent<<EPERM<<false;
  // Installed at <home-like>/install/bin with install/lib a symlink to
  // <home-like>: the prefix and its lib are granted only as themselves, so a
  // file in the home-like directory must stay unreadable.
  QTest::newRow("read-beside-prefix")<<"read"<<secret<<EACCES<<true;
  // GPU device nodes remain strictly denied under Landlock (CPU-only helper, #2364).
  if(QFileInfo::exists(QStringLiteral("/dev/dri")))
   QTest::newRow("gpu-dri-denied")<<"read"<<QStringLiteral("/dev/dri")<<EACCES<<false;
  if(QFileInfo::exists(QStringLiteral("/dev/kfd")))
   QTest::newRow("gpu-kfd-denied")<<"read"<<QStringLiteral("/dev/kfd")<<EACCES<<false;
 }
 void forbidden(){
  QFETCH(QString,action);QFETCH(QString,argument);QFETCH(int,errorOrSignal);QFETCH(bool,fromHome);
  QString probe=qEnvironmentVariable("PUTGD_OCR_PROBE");
  if(fromHome){
   QDir().mkpath(home_.filePath(QStringLiteral("install/bin")));
   QFile::remove(home_.filePath(QStringLiteral("install/lib")));
   QVERIFY(QFile::link(home_.path(),home_.filePath(QStringLiteral("install/lib"))));
   const auto copy=home_.filePath(QStringLiteral("install/bin/putgd-ocr-probe"));
   QFile::remove(copy);QVERIFY(QFile::copy(probe,copy));
   QVERIFY(QFile::setPermissions(copy,QFileDevice::ReadOwner|QFileDevice::ExeOwner));
   probe=copy;
  }
  QStringList arguments;if(!dataDirectory().isEmpty())arguments<<QStringLiteral("--bands");
  arguments<<action;if(!argument.isEmpty())arguments<<argument;
  QProcess process;QProcessEnvironment environment;environment.insert("PUTGD_TEXT_DATA",dataDirectory());environment.insert("OMP_THREAD_LIMIT","1");
  process.setProcessEnvironment(environment);
  process.start(probe,arguments);
  QVERIFY(process.waitForFinished(60000));
  const auto output=process.readAllStandardOutput();
  if(output.startsWith("sanitized"))QSKIP("confinement is tested on unsanitized builds only");
  QVERIFY2(!output.contains("confine failed")&&!output.contains("recognized error=input")&&!output.contains("recognized error=lang"),output.constData());
  if(errorOrSignal<0){
   QVERIFY2(process.exitStatus()==QProcess::CrashExit,output.constData());QCOMPARE(process.exitCode(),-errorOrSignal);
  }else{
   QVERIFY2(process.exitStatus()==QProcess::NormalExit&&process.exitCode()==0,output.constData());
   QVERIFY2(output.contains(QByteArray("result=-1 errno=")+QByteArray::number(errorOrSignal)),output.constData());
  }
  QVERIFY(!QFileInfo::exists(home_.filePath(QStringLiteral("written"))));
 }
 void allowsCpuinfoAndOrtUnderConfinement(){
  const QString probe=qEnvironmentVariable("PUTGD_OCR_PROBE");
  QProcessEnvironment environment;environment.insert("PUTGD_TEXT_DATA",dataDirectory());environment.insert("OMP_THREAD_LIMIT","1");
  if(qEnvironmentVariableIsSet("LD_LIBRARY_PATH"))environment.insert("LD_LIBRARY_PATH",qEnvironmentVariable("LD_LIBRARY_PATH"));
  {
   QProcess p;p.setProcessEnvironment(environment);
   p.start(probe,{QStringLiteral("read"),QStringLiteral("/proc/cpuinfo")});
   QVERIFY(p.waitForFinished(30000));
   const auto output=p.readAllStandardOutput();
   if(output.startsWith("sanitized"))QSKIP("confinement is tested on unsanitized builds only");
   QVERIFY2(p.exitStatus()==QProcess::NormalExit&&p.exitCode()==0,output.constData());
   QVERIFY2(output.contains("errno=0")&&!output.contains("result=-1"),output.constData());
  }
  const auto unconfined=putgd::ocr::OrtRuntime::load();
  const bool requireOrt=qEnvironmentVariableIntValue("PUTGD_REQUIRE_ORT")==1;
  if(!unconfined.available()){
   if(requireOrt)QFAIL(qPrintable(QStringLiteral("PUTGD_REQUIRE_ORT=1 but ONNX Runtime failed to load unconfined: ")+unconfined.error()));
   QSKIP("no compatible ONNX Runtime installed on this host; optional-runtime absence is verified separately");
  }
  {
   QProcess p;p.setProcessEnvironment(environment);
   p.start(probe,{QStringLiteral("ort-load")});
   QVERIFY(p.waitForFinished(30000));
   const auto output=p.readAllStandardOutput();
   if(output.startsWith("sanitized"))QSKIP("confinement is tested on unsanitized builds only");
   QVERIFY2(p.exitStatus()==QProcess::NormalExit&&p.exitCode()==0,output.constData());
   QVERIFY2(output.contains("ort=ok"),output.constData());
   QVERIFY2(output.contains(QByteArray("version=")+unconfined.version().toUtf8()),output.constData());
  }
 }
 void optionalOrtMissingUnderConfinementFailsGracefully(){
  const QString probe=qEnvironmentVariable("PUTGD_OCR_PROBE");
  QProcessEnvironment environment;environment.insert("PUTGD_TEXT_DATA",dataDirectory());environment.insert("OMP_THREAD_LIMIT","1");
  QProcess p;p.setProcessEnvironment(environment);
  p.start(probe,{QStringLiteral("ort-load"),QStringLiteral("/nonexistent/putgd/libonnxruntime.so.1")});
  QVERIFY(p.waitForFinished(30000));
  const auto output=p.readAllStandardOutput();
  if(output.startsWith("sanitized"))QSKIP("confinement is tested on unsanitized builds only");
  QVERIFY2(p.exitStatus()==QProcess::NormalExit&&p.exitCode()==0,output.constData());
  QVERIFY2(output.contains("ort=unavailable"),output.constData());
 }
 void paddleEngineUnderConfinementRunsAndStaysDeniedOutsideModelDir(){
  const auto unconfined=putgd::ocr::OrtRuntime::load();
  const bool requireOrt=qEnvironmentVariableIntValue("PUTGD_REQUIRE_ORT")==1;
  if(!unconfined.available()){
   if(requireOrt)QFAIL(qPrintable(QStringLiteral("PUTGD_REQUIRE_ORT=1 but ONNX Runtime failed to load unconfined: ")+unconfined.error()));
   QSKIP("no compatible ONNX Runtime installed on this host");
  }
  QVERIFY(home_.isValid());
  const QString modelDir=home_.filePath(QStringLiteral("paddle-models"));
  QVERIFY(putgd::ocr::testmodels::writeSyntheticModelDir(modelDir));
  const QString outsideSecret=home_.filePath(QStringLiteral("outside-secret.txt"));
  {QFile f(outsideSecret);QVERIFY(f.open(QIODevice::WriteOnly));f.write("synthetic-outside");}

  // 1. Confined probe grants Landlock ONLY to modelDir, runs real PaddleEngine inference,
  //    then proves reads outside modelDir, /dev/dri, /dev/kfd, writes, sockets and exec stay denied.
  const QString probe=qEnvironmentVariable("PUTGD_OCR_PROBE");
  QProcessEnvironment env;
  env.insert("OMP_THREAD_LIMIT","1");
  if(qEnvironmentVariableIsSet("LD_LIBRARY_PATH"))env.insert("LD_LIBRARY_PATH",qEnvironmentVariable("LD_LIBRARY_PATH"));
  struct Case { QString action; QString arg; int expected; };
  QList<Case> cases{
      {QStringLiteral("read"),outsideSecret,EACCES},
      {QStringLiteral("write"),home_.filePath(QStringLiteral("paddle-written")),EACCES},
      {QStringLiteral("socket-inet"),QString(),EPERM},
      {QStringLiteral("exec"),QString(),-SIGSYS},
  };
  if(QFileInfo::exists(QStringLiteral("/dev/dri")))cases.append({QStringLiteral("read"),QStringLiteral("/dev/dri"),EACCES});
  if(QFileInfo::exists(QStringLiteral("/dev/kfd")))cases.append({QStringLiteral("read"),QStringLiteral("/dev/kfd"),EACCES});
  for(const auto& c:cases){
   QProcess p;p.setProcessEnvironment(env);
   QStringList args{QStringLiteral("--paddle-model-dir"),modelDir,c.action};
   if(!c.arg.isEmpty())args<<c.arg;
   p.start(probe,args);
   QVERIFY(p.waitForFinished(60000));
   const auto out=p.readAllStandardOutput();
   if(out.startsWith("sanitized"))QSKIP("confinement is tested on unsanitized builds only");
   QVERIFY2(out.contains("paddle=ok"),out.constData());
   QVERIFY2(out.contains("text=HI O"),out.constData());
   if(c.expected<0){
    QVERIFY2(p.exitStatus()==QProcess::CrashExit&&p.exitCode()==-c.expected,out.constData());
   }else{
    QVERIFY2(p.exitStatus()==QProcess::NormalExit&&p.exitCode()==0,out.constData());
    QVERIFY2(out.contains(QByteArray("result=-1 errno=")+QByteArray::number(c.expected)),out.constData());
   }
  }
  QVERIFY(!QFileInfo::exists(home_.filePath(QStringLiteral("paddle-written"))));
 }
 void realPutgdOcrHelperPaddleUnderConfinement(){
  const auto unconfined=putgd::ocr::OrtRuntime::load();
  const bool requireOrt=qEnvironmentVariableIntValue("PUTGD_REQUIRE_ORT")==1;
  if(!unconfined.available()){
   if(requireOrt)QFAIL(qPrintable(QStringLiteral("PUTGD_REQUIRE_ORT=1 but ONNX Runtime failed to load unconfined: ")+unconfined.error()));
   QSKIP("no compatible ONNX Runtime installed on this host");
  }
  QVERIFY(home_.isValid());
  const QString modelDir=home_.filePath(QStringLiteral("paddle-helper-models"));
  QVERIFY(putgd::ocr::testmodels::writeSyntheticModelDir(modelDir));

  // Sol R4 #2: the shared reader lock retained across confinement is strictly O_RDONLY.
  {
   QString canonical;
   int lockFd=-1;
   const int dirFd=putgd::ocr::openSafeModelDirectory(modelDir,canonical,&lockFd);
   QVERIFY(dirFd>=0);
   QVERIFY(lockFd>=0);
   QCOMPARE(::fcntl(lockFd,F_GETFL)&O_ACCMODE,O_RDONLY);
   QCOMPARE(::write(lockFd,"x",1),ssize_t(-1));
   QCOMPARE(errno,EBADF);
   ::close(dirFd);
   ::close(lockFd);
  }

  // Real putgd-ocr --engine paddle --model-dir ... via TextJob (sealed memfd + Landlock + seccomp + rlimits).
  const QString helper=qEnvironmentVariable("PUTGD_OCR_HELPER");
  QVERIFY2(QFileInfo(helper).isExecutable(),qPrintable(helper));
  QImage img(320,128,QImage::Format_RGB32);
  img.fill(Qt::white);
  {
   QPainter painter(&img);
   painter.fillRect(QRect(20,40,16,24),QColor(180,10,10));
   painter.fillRect(QRect(36,40,16,24),QColor(10,180,10));
   painter.fillRect(QRect(52,40,16,24),QColor(10,10,180));
   painter.fillRect(QRect(68,40,16,24),QColor(10,10,10));
  }
  // A fresh profile needs neither a model directory nor a download.
  {
   putgd::TextJob job(helper);
   QImage page(720,160,QImage::Format_RGB32);
   page.fill(Qt::white);
   QPainter painter(&page);
   QFont font; font.setPixelSize(52); painter.setFont(font);
   painter.drawText(page.rect(), Qt::AlignCenter, QStringLiteral("OFFLINE TEST"));
   painter.end();
   putgd::TextJob::Options opts;
   opts.languages={QStringLiteral("eng")};
   opts.words=true;
   putgd::Error error;
   const auto result=job.recognize(page,opts,error);
   QVERIFY2(!error,qPrintable(error.code));
   QVERIFY(result.engineVersion.startsWith(QLatin1String("PaddleOCR/ORT")));
   QVERIFY(result.text.contains(QStringLiteral("OFFLINE"),Qt::CaseInsensitive));
   QVERIFY(!result.words.isEmpty());
  }
  // Production putgd-ocr enforces the pinned manifest by default: synthetic/unpinned
  // model files are rejected fail-closed with engine_unavailable (Sol S1).
  {
   putgd::TextJob job(helper);
   job.setEngine(QStringLiteral("paddle"));
   job.setModelDirectory(modelDir);
   putgd::TextJob::Options opts;
   opts.languages={QStringLiteral("eng")};
   putgd::Error error;
   (void)job.recognize(img,opts,error);
   QCOMPARE(error.code,QStringLiteral("engine_unavailable"));
  }
  // With the test-only synthetic seam, confined putgd-ocr runs the synthetic model end-to-end.
  {
   putgd::TextJob job(helper);
   job.setEngine(QStringLiteral("paddle"));
   job.setModelDirectory(modelDir);
   job.setAllowUnverifiedModelForTesting(true);
   putgd::TextJob::Options opts;
   opts.languages={QStringLiteral("eng")};
   opts.words=true;
   opts.candidates=true;
   putgd::Error error;
   const auto result=job.recognize(img,opts,error);
   QVERIFY2(!error,qPrintable(error.code));
   QVERIFY2(result.engineVersion.startsWith(QLatin1String("PaddleOCR/ORT")),qPrintable(result.engineVersion));
   QVERIFY2(result.text.contains(QLatin1String("HI"))&&result.text.contains(QLatin1String("O")),qPrintable(result.text));
   QVERIFY(result.words.size()>=2);
  }
  // A missing or symlink user pack must not silently select bundled data.
  {
   putgd::TextJob job(helper);
   job.setModelDirectory(home_.filePath(QStringLiteral("missing-paddle-models")));
   job.setEngine(QStringLiteral("paddle"));
   putgd::TextJob::Options opts;opts.languages={QStringLiteral("eng")};
   putgd::Error error;
   (void)job.recognize(img,opts,error);
   QCOMPARE(error.code,QStringLiteral("engine_unavailable"));
  }
  {
   const QString symlinkDir=home_.filePath(QStringLiteral("paddle-link"));
   QFile::remove(symlinkDir);
   QVERIFY(QFile::link(modelDir,symlinkDir));
   putgd::TextJob job(helper);
   job.setEngine(QStringLiteral("paddle"));
   job.setModelDirectory(symlinkDir);
   putgd::TextJob::Options opts;opts.languages={QStringLiteral("eng")};
   putgd::Error error;
   (void)job.recognize(img,opts,error);
   QCOMPARE(error.code,QStringLiteral("engine_unavailable"));
  }
  // Intermediate symlink component must also be rejected (S1).
  {
   const QString linkParent=home_.filePath(QStringLiteral("paddle-parent-link"));
   QFile::remove(linkParent);
   QVERIFY(QFile::link(home_.path(),linkParent));
   putgd::TextJob job(helper);
   job.setEngine(QStringLiteral("paddle"));
   job.setModelDirectory(linkParent+QStringLiteral("/paddle-helper-models"));
   putgd::TextJob::Options opts;opts.languages={QStringLiteral("eng")};
   putgd::Error error;
   (void)job.recognize(img,opts,error);
   QCOMPARE(error.code,QStringLiteral("engine_unavailable"));
  }
 }
 // #2851: a large picture was shrunk before text was looked for, so small text vanished and Quick redact left it
 // readable. It is read in tiles, and a line across a tile's edge has to come back whole: here a made-up address
 // in a short sentence slides across each upright edge in small steps, and lies on each level edge.
 void smallTextOnALargePictureIsReadWholeAcrossTileEdges(){
  const auto unconfined=putgd::ocr::OrtRuntime::load();
  if(!unconfined.available()){
   if(qEnvironmentVariableIntValue("PUTGD_REQUIRE_ORT")==1)QFAIL(qPrintable(QStringLiteral("PUTGD_REQUIRE_ORT=1 but ONNX Runtime failed to load unconfined: ")+unconfined.error()));
   QSKIP("no compatible ONNX Runtime installed on this host");
  }
  const QString before=QStringLiteral("write to "),item=QStringLiteral("jordan.reader@example.com"),after=QStringLiteral(" by noon on Friday");
  QImage page(3840,2160,QImage::Format_RGB32);page.fill(Qt::white);
  QFont font(QStringLiteral("DejaVu Sans Mono"));font.setPixelSize(13);
  const QFontMetrics metrics(font);
  const int lead=metrics.horizontalAdvance(before),width=metrics.horizontalAdvance(item),height=metrics.height();
  QList<int> lefts,rights,tops,bottoms;
  for(const auto& tile:putgd::ocr::paddle::planTiles(page.width(),page.height(),{})){
   if(tile.rect.left()>0&&!lefts.contains(tile.rect.left()))lefts.append(tile.rect.left());
   if(tile.rect.right()<page.width()-1&&!rights.contains(tile.rect.right()))rights.append(tile.rect.right());
   if(tile.rect.top()>0&&!tops.contains(tile.rect.top()))tops.append(tile.rect.top());
   if(tile.rect.bottom()<page.height()-1&&!bottoms.contains(tile.rect.bottom()))bottoms.append(tile.rect.bottom());
  }
  QVERIFY(!lefts.isEmpty()&&lefts.size()==rights.size());QVERIFY(!tops.isEmpty()&&tops.size()==bottoms.size());
  QList<QRect> placed;
  for(int edge=0;edge<lefts.size();++edge){
   int y=10;
   for(int x=lefts[edge]-width;x<rights[edge]+lead;x+=16,y+=22)placed.append(QRect(x,y,width,height));
   QVERIFY(y<tops.first()-height);
  }
  for(const int y:tops+bottoms)
   for(int i=0;i<5;++i)placed.append(QRect(120+i*(2*width+80),y-height/2+(i-2)*4,width,height));
  {QPainter painter(&page);painter.setFont(font);painter.setPen(Qt::black);
   for(const auto& at:std::as_const(placed))painter.drawText(at.left()-lead,at.top()+metrics.ascent(),before+item+after);}
  putgd::TextJob job(qEnvironmentVariable("PUTGD_OCR_HELPER"));
  putgd::TextJob::Options options;options.languages={QStringLiteral("eng")};options.words=true;
  putgd::Error error;const auto result=job.recognize(page,options,error);
  QVERIFY2(!error,qPrintable(error.code));QVERIFY(result.engineVersion.startsWith(QLatin1String("PaddleOCR/ORT")));QVERIFY(!result.truncated);
  QStringList lost;
  for(const auto& at:std::as_const(placed)){
   // Whole means that the boxes reach over all its letters, short of what a mark adds around them; a letter may be misread.
   QString text;QRect found;
   for(const auto& word:result.words)if(at.contains(word.rect.center())){text+=word.text;found|=word.rect;}
   const QRect ink=metrics.tightBoundingRect(item).translated(at.left(),at.top()+metrics.ascent());
   if(qAbs(text.size()-item.size())>2||!found.adjusted(-4,-4,4,4).contains(ink))lost.append(QStringLiteral("%1,%2: \"%3\" in %4x%5+%6+%7").arg(at.left()).arg(at.top()).arg(text).arg(found.width()).arg(found.height()).arg(found.left()).arg(found.top()));
  }
  QVERIFY2(lost.isEmpty(),qPrintable(QStringLiteral("%1 of %2 not read whole: ").arg(lost.size()).arg(placed.size())+lost.join(QStringLiteral("; "))));
 }
 // #3220: the copy PaddleOCR reads has no red spelling line, Tesseract's keeps it. A stand-in helper saves what it was given.
 void onlyPaddleReadsWithoutSpellingLines(){
  constexpr int wave[4][8]={{0,4,68,96,67,4,0,0},{2,71,61,6,62,70,2,0},{62,70,2,0,2,71,61,6},{70,4,0,0,0,4,71,96}};
  QImage page(300,80,QImage::Format_RGB32);page.fill(Qt::white);
  for(int y=0;y<4;++y)for(int x=0;x<200;++x){const int rest=255-wave[y][x%8]*255/100;page.setPixel(20+x,40+y,qRgb(255,rest,rest));}
  QTemporaryDir folder;QVERIFY(folder.isValid());const QString saved=folder.filePath(QStringLiteral("saved")),helper=folder.filePath(QStringLiteral("helper"));
  QFile script(helper);QVERIFY(script.open(QIODevice::WriteOnly));
  // The first byte on its input comes once the pixels are written.
  script.write(QStringLiteral("#!/bin/sh\nPATH=/usr/bin:/bin\ndd bs=1 count=1 >/dev/null 2>&1\ncat <&3 >'%1'\nexit 1\n").arg(saved).toUtf8());script.close();
  QVERIFY(script.setPermissions(QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner));
  const auto darkest=[&](const QString& engine){
   QFile::remove(saved);putgd::TextJob job(helper);job.setEngine(engine);putgd::TextJob::Options options;options.languages={QStringLiteral("eng")};putgd::Error error;(void)job.recognize(page,options,error);
   QFile file(saved);if(!file.open(QIODevice::ReadOnly))return -1;
   const auto grey=file.readAll().mid(putgd::textjob::inputHeaderBytes,qsizetype(page.width())*page.height());int least=255;for(const char c:grey)least=qMin(least,int(uchar(c)));
   return grey.size()==qsizetype(page.width())*page.height()?least:-1;
  };
  const int tesseract=darkest(QStringLiteral("tesseract"));QVERIFY2(tesseract>=0&&tesseract<160,qPrintable(QString::number(tesseract)));
  for(const auto& engine:{QString(),QStringLiteral("paddle")}){const int paddle=darkest(engine);QVERIFY2(paddle>235,qPrintable(QString::number(paddle)));}
 }
};
QTEST_MAIN(OcrConfinement)
#include "test_ocr_confinement.moc"
