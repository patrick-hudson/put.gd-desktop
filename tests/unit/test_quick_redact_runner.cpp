// Quick redact's runner (#1618, rounds 1 to 3 of #1631): matching off the
// interface thread, user patterns in a child process killed at the deadline,
// the account read on the worker, and exit.
#include "ui/AccountName.h"
#include "ui/QuickRedactRunner.h"
#include "fixtures/Waits.h"
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QFile>
#include <QProcess>
#include <QThread>
#include <QTimer>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QProcessEnvironment>
#include <QTest>
#include <atomic>
#include <cstdio>
#include <memory>
#include <optional>
using namespace putgd;
using namespace putgd::editor;
namespace {
QList<RecognizedWord> words(const QString& page) {
 QList<RecognizedWord> out;int line=0,x=0;
 for(const auto& token:page.split(' ',Qt::SkipEmptyParts)){
  if(token=="|"){++line;x=0;continue;}
  out.append({token,QRect(x,line*30,int(token.size())*8,20),90,line});x+=int(token.size())*8+8;
 }
 return out;
}
QStringList found(const QList<RecognizedWord>& candidates,const quickRedact::Result& result) {
 QStringList out;
 for(const auto& match:result.matches){QStringList text;for(const int w:match.words)text.append(candidates.at(w).text);out.append(match.category+": "+text.join(' '));}
 return out;
}
// Round 3's measured runaways: lookarounds PCRE2 does not count toward its
// limit (seconds a search on m74), and the classic nested repeat.
const QStringList runaways{R"((?:(?=.*+)){3000}\w{12})",R"((?:(?=.*+).)+\d)","(a+)+$"};
QString longLine() {QStringList filler;for(int i=0;i<120;++i)filler.append(QStringLiteral("aaaaaaa"));return filler.join(' ');}
// The real-exit child (M20): PUTGD_RUNNER_EXIT_CHILD=cooperative|stuck.
int exitChild(int argc,char** argv) {
 QCoreApplication app(argc,argv);
 ui::setQuickRedactMatcherProgram(QStringLiteral(PUTGD_UI_BINARY));
 const bool stuck=qEnvironmentVariable("PUTGD_RUNNER_EXIT_CHILD")=="stuck";
 ui::setQuickRedactAccountLookup([stuck](const std::function<bool()>& stopped){
  std::puts("lookup");std::fflush(stdout);
  // The quit timer starts only now, so the exit always meets a running lookup.
  QMetaObject::invokeMethod(QCoreApplication::instance(),[]{QTimer::singleShot(200,QCoreApplication::instance(),[]{std::puts("quit");std::fflush(stdout);QCoreApplication::quit();});},Qt::QueuedConnection);
  if(stuck)QThread::msleep(10000);
  else{while(!stopped())QThread::msleep(5);std::puts("cancel seen");std::fflush(stdout);}
  return ui::Account{QStringLiteral("someone"),{}};
 });
 QObject context;
 ui::runQuickRedact(&context,words("someone filed JIRA-9"),{"name","list"},quickRedact::Sources{{},{},{},{R"(JIRA-\d)"}},[](quickRedact::Result){},10000);
 return app.exec();
}
}
// CodeRabbit 4613753658: a test that replaces the matcher program or the
// account lookup restores both however it ends, so a failed assertion cannot
// leave later tests on a deleted script.
struct Restore {~Restore(){ui::setQuickRedactMatcherProgram(QStringLiteral(PUTGD_UI_BINARY));ui::setQuickRedactAccountLookup({});}};
class QuickRedactRunnerTest final:public QObject {
 Q_OBJECT
private slots:
 void initTestCase() {ui::setQuickRedactMatcherProgram(QStringLiteral(PUTGD_UI_BINARY));}
 void deliversOnTheInterfaceThread() {
  const auto candidates=words("Hammond filed JIRA-9");
  quickRedact::Sources sources;sources.terms={"Hammond"};sources.patterns={R"(JIRA-\d)"};
  std::optional<quickRedact::Result> result;QThread* thread=nullptr;
  ui::runQuickRedact(this,candidates,{"list"},sources,[&](quickRedact::Result r){result=std::move(r);thread=QThread::currentThread();});
  PUTGD_TRY_VERIFY(result.has_value());
  QCOMPARE(thread,QThread::currentThread());
  QCOMPARE(found(candidates,*result),(QStringList{"list: Hammond","list: JIRA-9"}));
  QVERIFY(ui::stopQuickRedactWorkers(QDeadlineTimer(5000)));
 }
 // M9: with no login given, the worker reads the account itself.
 void readsTheAccountOnTheWorker() {
  const auto account=ui::currentAccount();
  if(account.login.size()<3)QSKIP("this account's login is too short to match on its own");
  const auto candidates=words("cd /home/"+account.login+"/project");
  std::optional<quickRedact::Result> result;
  ui::runQuickRedact(this,candidates,{"name"},{},[&](quickRedact::Result r){result=std::move(r);});
  PUTGD_TRY_VERIFY(result.has_value());
  QCOMPARE(found(candidates,*result),QStringList{"name: /home/"+account.login+"/project"});
 }
 // Round 3: the kill is the bound. Patterns that would run for seconds are
 // killed at the deadline and named; the other categories, the terms and the
 // pattern that finished first all land.
 void runawayPatternsAreKilledAtTheDeadline() {
  const auto candidates=words("Write to jane@example.com about Hammond and JIRA-5 | "+longLine()+" 7");
  quickRedact::Sources sources;sources.terms={"Hammond"};sources.patterns=QStringList{R"(JIRA-\d)"}+runaways;
  constexpr int budget=1000;
  std::optional<quickRedact::Result> result;qint64 elapsed=-1;
  QElapsedTimer clock;clock.start();
  ui::runQuickRedact(this,candidates,{"email","list"},sources,[&](quickRedact::Result r){result=std::move(r);elapsed=clock.elapsed();},budget);
  PUTGD_TRY_VERIFY_WITH_TIMEOUT(result.has_value(),10000);
  qInfo("deadline %d ms, result after %lld ms (kill and reap: %lld ms)",budget,elapsed,elapsed-budget);
  QVERIFY2(elapsed>=budget-50&&elapsed<budget+test::scaled(500),qPrintable(QString::number(elapsed)));
  QCOMPARE(found(candidates,*result),(QStringList{"email: jane@example.com","list: Hammond","list: JIRA-5"}));
  QVERIFY(!result->skippedPatterns.contains(0));
  for(const int p:{1,2,3})QVERIFY2(result->skippedPatterns.contains(p),qPrintable(QString::number(p)));
 }
 // What starting the child costs once per run: a run with one quick pattern,
 // against the same run without patterns (which never starts it).
 void startsTheChildOnlyForPatterns() {
  const auto candidates=words("Hammond filed JIRA-9");
  quickRedact::Sources plain;plain.login=QStringLiteral("someone");plain.terms={"Hammond"};
  auto patterned=plain;patterned.patterns={R"(JIRA-\d)"};
  const int before=ui::quickRedactMatcherStarts();
  qint64 without=0,with=0;
  for(int i=0;i<10;++i){
   const bool child=i>=5;
   std::optional<quickRedact::Result> result;QElapsedTimer clock;clock.start();qint64 elapsed=0;
   ui::runQuickRedact(this,candidates,{"list","name"},child?patterned:plain,[&](quickRedact::Result r){result=std::move(r);elapsed=clock.elapsed();});
   PUTGD_TRY_VERIFY_WITH_TIMEOUT(result.has_value(),5000);
   (child?with:without)=qMax(child?with:without,elapsed);
   QCOMPARE(ui::quickRedactMatcherStarts(),before+(child?i-4:0));
  }
  qInfo("slowest run of 5 without patterns %lld ms, with one pattern %lld ms",without,with);
 }
 // A missing matcher program skips the patterns and nothing else.
 void aMissingMatcherSkipsOnlyPatterns() {
  Restore restore;ui::setQuickRedactMatcherProgram(QStringLiteral("/nonexistent/putgd-ui"));
  const auto candidates=words("Hammond filed JIRA-9");
  std::optional<quickRedact::Result> result;
  ui::runQuickRedact(this,candidates,{"list"},quickRedact::Sources{{},{},{"Hammond"},{R"(JIRA-\d)"}},[&](quickRedact::Result r){result=std::move(r);});
  PUTGD_TRY_VERIFY(result.has_value());
  ui::setQuickRedactMatcherProgram(QStringLiteral(PUTGD_UI_BINARY));
  QCOMPARE(found(candidates,*result),QStringList{"list: Hammond"});QCOMPARE(result->skippedPatterns,QList<int>{0});
 }
 // Round 4 (S1): every outcome line is checked whole. A finished pattern with
 // no hit list, a second outcome for one pattern, a range past its subject (or
 // one whose start plus length would overflow) and a line cut short each leave
 // that pattern skipped; a well-formed outcome lands.
 void malformedOutcomesSkipTheirPattern() {
  QTemporaryDir dir;QVERIFY(dir.isValid());
  QFile script(dir.filePath("matcher"));QVERIFY(script.open(QIODevice::WriteOnly));
  script.write("#!/bin/sh\n/bin/cat >/dev/null\n"
   "printf '%s\\n' '{\"p\":0,\"f\":true}'\n"
   "printf '%s\\n' '{\"p\":1,\"f\":true,\"h\":[[0,0,5]]}' '{\"p\":1,\"f\":true,\"h\":[[0,0,5]]}'\n"
   "printf '%s\\n' '{\"p\":2,\"f\":true,\"h\":[[0,9223372036854775807,9223372036854775807]]}'\n"
   "printf '%s\\n' '{\"p\":3,\"f\":true,\"h\":[[0,0,3]],\"x\":1}'\n"
   "printf '%s\\n' '{\"p\":4,\"f\":true,\"h\":[[0,14,6]]}'\n"
   "printf '%s' '{\"p\":5,\"f\":true,\"h\":[[0,0'\n");
  script.close();QVERIFY(script.setPermissions(QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner));
  Restore restore;ui::setQuickRedactMatcherProgram(script.fileName());
  const auto candidates=words("Hammond filed JIRA-9");
  std::optional<quickRedact::Result> result;
  ui::runQuickRedact(this,candidates,{"list"},quickRedact::Sources{{},{},{},{"a","b","c","d","e","f"}},[&](quickRedact::Result r){result=std::move(r);},1500);
  PUTGD_TRY_VERIFY_WITH_TIMEOUT(result.has_value(),5000);
  ui::setQuickRedactMatcherProgram(QStringLiteral(PUTGD_UI_BINARY));
  QCOMPARE(found(candidates,*result),QStringList{"list: JIRA-9"});
  QCOMPARE(result->skippedPatterns,(QList<int>{0,1,2,3,5}));
 }
 // Round 5 (S1): a malformed line still names its pattern. With a valid line
 // for the same pattern before or after it, the pattern is skipped all the same.
 void aMalformedLineSkipsItsPatternWhateverElseArrives() {
  QTemporaryDir dir;QVERIFY(dir.isValid());
  QFile script(dir.filePath("matcher"));QVERIFY(script.open(QIODevice::WriteOnly));
  script.write("#!/bin/sh\n/bin/cat >/dev/null\n"
   "printf '%s\\n' '{\"p\":0,\"f\":true}' '{\"p\":0,\"f\":true,\"h\":[[0,14,6]]}'\n"
   "printf '%s\\n' '{\"p\":1,\"f\":true,\"h\":[[0,14,6]]}' '{\"p\":1,\"f\":true,\"h\":[[0,99,1]]}'\n"
   "printf '%s\\n' '{\"p\":2,\"f\":true,\"h\":[[0,14,6]]}'\n");
  script.close();QVERIFY(script.setPermissions(QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner));
  Restore restore;ui::setQuickRedactMatcherProgram(script.fileName());
  const auto candidates=words("Hammond filed JIRA-9");
  std::optional<quickRedact::Result> result;
  ui::runQuickRedact(this,candidates,{"list"},quickRedact::Sources{{},{},{},{"a","b","c"}},[&](quickRedact::Result r){result=std::move(r);},1500);
  PUTGD_TRY_VERIFY_WITH_TIMEOUT(result.has_value(),5000);
  ui::setQuickRedactMatcherProgram(QStringLiteral(PUTGD_UI_BINARY));
  QCOMPARE(found(candidates,*result),QStringList{"list: JIRA-9"});
  QCOMPARE(result->skippedPatterns,(QList<int>{0,1}));
 }
 // Round 4 (S3): pair hits that do not cross the break are left out in the
 // child, so a pattern hitting every character of a large page still fits
 // under the child's cap (lines alone: 80 000 hits; with every pair: 238 400).
 void pairHitsDoNotFillTheCap() {
  QStringList lines;
  for(int l=0;l<100;++l){QStringList line;for(int w=0;w<40;++w)line.append(QString(20,QChar('a'+(w+l)%26)));lines.append(line.join(' '));}
  const auto candidates=words(lines.join(" | "));
  std::optional<quickRedact::Result> result;
  ui::runQuickRedact(this,candidates,{"list"},quickRedact::Sources{{},{},{},{R"(\S)"}},[&](quickRedact::Result r){result=std::move(r);},10000);
  PUTGD_TRY_VERIFY_WITH_TIMEOUT(result.has_value(),15000);
  QCOMPARE(result->skippedPatterns,QList<int>{});
  QCOMPARE(result->matches.size(),4000);
 }
 // M2, U6: exit cancels the worker, which kills the child within 50 ms.
 void exitKillsTheChild() {
  auto* context=new QObject;bool called=false;
  // CodeRabbit 4613753668: cancel only once the matcher child is running.
  const int before=ui::quickRedactMatcherStarts();
  ui::runQuickRedact(context,words(longLine()+" 7"),{"list"},quickRedact::Sources{{},{},{},runaways},[&](quickRedact::Result){called=true;},10000);
  PUTGD_TRY_VERIFY(ui::quickRedactMatcherStarts()>before);
  // The editor closes mid-way: its window (the context) goes first.
  delete context;
  QElapsedTimer clock;clock.start();
  QVERIFY(ui::stopQuickRedactWorkers(QDeadlineTimer(ui::quickRedactExitWaitMs)));
  qInfo("exit wait with the child running: %lld ms",qint64(clock.elapsed()));
  QVERIFY2(clock.elapsed()<test::scaled(300),qPrintable(QString::number(clock.elapsed())));
  PUTGD_VERIFY_STEADY(!called,200);
 }
 // U6: the stop check comes between the password entry and the bus.
 void aStoppedLookupSkipsTheBus() {
  bool asked=false;
  const auto account=ui::currentAccount([&asked]{asked=true;return true;});
  QVERIFY(!account.login.isEmpty());
  // Asked only when the password entry had no full name to give.
  if(!account.realName.isEmpty())QVERIFY(!asked);else QVERIFY(asked);
 }
 // CodeRabbit 4612083939, 4613753618: a stalled account lookup never holds
 // the other categories. After quickRedactAccountWaitMs they run on, the name
 // is reported unchecked, and a second run while the lookup is still stalled
 // waits for that same lookup rather than starting another.
 void aSlowAccountLookupNeverHoldsTheRest() {
  Restore restore;
  // #1662: the lookup stalls until the test lets it go, not for a fixed time a
  // loaded runner could outlast across both runs. Shared, since the lookup
  // thread is detached; however the test ends, the lookup is let go and has
  // ended before the next test starts.
  struct Stall {std::atomic_int calls{0};std::atomic_bool release{false};};
  const auto stall=std::make_shared<Stall>();
  struct Release {std::shared_ptr<Stall> stall;~Release(){
   stall->release=true;
   const bool stopped=ui::stopQuickRedactWorkers(QDeadlineTimer(test::scaled(5000)));
   const bool idle=test::waitFor([]{return !ui::quickRedactAccountLookupRunning();});
   if(!stopped||!idle)QTest::qFail("the stalled lookup or a worker did not end",__FILE__,__LINE__);
  }} releaseAtEnd{stall};
  ui::setQuickRedactAccountLookup([stall](const std::function<bool()>&){++stall->calls;while(!stall->release.load())QThread::msleep(5);return ui::Account{QStringLiteral("someone"),{}};});
  const auto candidates=words("Write to jane@example.com about Hammond and JIRA-9 someone");
  quickRedact::Sources sources;sources.terms={"Hammond"};sources.patterns={R"(JIRA-\d)"};
  for(int run=0;run<2;++run){
   std::optional<quickRedact::Result> result;qint64 elapsed=0;QElapsedTimer clock;clock.start();
   ui::runQuickRedact(this,candidates,{"email","name","list"},sources,[&](quickRedact::Result r){result=std::move(r);elapsed=clock.elapsed();});
   PUTGD_TRY_VERIFY_WITH_TIMEOUT(result.has_value(),5000);
   QVERIFY2(elapsed<ui::quickRedactAccountWaitMs+test::scaled(500),qPrintable(QString::number(elapsed)));
   QVERIFY(result->nameUnchecked);
   QCOMPARE(found(candidates,*result),(QStringList{"email: jane@example.com","list: Hammond","list: JIRA-9"}));
  }
  QCOMPARE(stall->calls.load(),1);
  QVERIFY(ui::quickRedactAccountLookupRunning());
  // The stalled lookup ends on its own; the next run asks again.
  stall->release=true;
  PUTGD_TRY_VERIFY_WITH_TIMEOUT(!ui::quickRedactAccountLookupRunning(),5000);
 }
 // M2, U6: a worker waiting on a stalled lookup stops at once when the editor
 // closes; the lookup is left to end on its own.
 void exitDoesNotWaitOnAStalledLookup() {
  Restore restore;
  ui::setQuickRedactAccountLookup([](const std::function<bool()>&){QThread::msleep(1500);return ui::Account{QStringLiteral("someone"),{}};});
  std::optional<quickRedact::Result> result;
  ui::runQuickRedact(this,words("someone filed JIRA-9"),{"name","list"},quickRedact::Sources{{},{},{},{R"(JIRA-\d)"}},[&](quickRedact::Result r){result=std::move(r);});
  PUTGD_TRY_VERIFY(ui::quickRedactAccountLookupRunning());
  QElapsedTimer clock;clock.start();
  QVERIFY(ui::stopQuickRedactWorkers(QDeadlineTimer(ui::quickRedactExitWaitMs)));
  QVERIFY2(clock.elapsed()<test::scaled(200),qPrintable(QString::number(clock.elapsed())));
  PUTGD_TRY_VERIFY(result.has_value());
  QVERIFY(result->matches.isEmpty());QCOMPARE(result->skippedPatterns,QList<int>{0});
  PUTGD_TRY_VERIFY_WITH_TIMEOUT(!ui::quickRedactAccountLookupRunning(),5000);
 }
 // #3777 (Opus S1): a 2FA, Wi-Fi or contact QR code is classified before account lookup and slow
 // matching start, so a runaway pattern or delivery timeout never leaves those QR codes uncovered.
 void qrCodesSurviveRunawayPatternAndTimeout() {
  Restore restore;
  const QString otp=QStringLiteral("otpauth://totp/Example:maren?secret=")+QStringLiteral("JBSWY3DP")+QStringLiteral("EHPK3PXP");
  const QString vcard=QStringLiteral("BEGIN:VCARD\nVERSION:3.0\nEMAIL:maren@northwind.example\nEND:VCARD");
  // 1. Runaway pattern killed at deadline still delivers QR code matches.
  {std::optional<quickRedact::Result> result;
   ui::runQuickRedact(this,words(longLine()+" 7"),{"key","email","list"},
    quickRedact::Sources{{},{},{},runaways},
    [&](quickRedact::Result r){result=std::move(r);},
    test::scaled(250),{otp,vcard});
   PUTGD_TRY_VERIFY_WITH_TIMEOUT(result.has_value(),5000);
   QCOMPARE(result->codeMatches.size(),2);
   QCOMPARE(result->codeMatches.at(0),(quickRedact::CodeMatch{0,"key","otp"}));
   QCOMPARE(result->codeMatches.at(1),(quickRedact::CodeMatch{1,"email","email"}));
   QVERIFY(!result->skippedPatterns.isEmpty());}
  // 2. Delivery timer firing before the worker finishes (result.unfinished == true) still carries
  // the early QR code matches rather than dropping them.
  {struct Stall {std::atomic_bool release{false};};
   const auto stall=std::make_shared<Stall>();
   struct Release {std::shared_ptr<Stall> stall;~Release(){
    stall->release=true;
    const bool stopped=ui::stopQuickRedactWorkers(QDeadlineTimer(test::scaled(5000)));
    const bool idle=test::waitFor([]{return !ui::quickRedactAccountLookupRunning();});
    if(!stopped||!idle)QTest::qFail("the stalled lookup or a worker did not end",__FILE__,__LINE__);
   }} releaseAtEnd{stall};
   ui::setQuickRedactAccountLookup([stall](const std::function<bool()>&){while(!stall->release.load())QThread::msleep(5);return ui::Account{QStringLiteral("someone"),{}};});
   std::optional<quickRedact::Result> result;
   ui::runQuickRedact(this,words("plain text"),{"key","email","name"},{},
    [&](quickRedact::Result r){result=std::move(r);},
    -500,{otp,vcard});
   PUTGD_TRY_VERIFY_WITH_TIMEOUT(result.has_value(),5000);
   QVERIFY(result->unfinished);
   QCOMPARE(result->codeMatches.size(),2);
   QCOMPARE(result->codeMatches.at(0),(quickRedact::CodeMatch{0,"key","otp"}));
   QCOMPARE(result->codeMatches.at(1),(quickRedact::CodeMatch{1,"email","email"}));
   stall->release=true;
   PUTGD_TRY_VERIFY_WITH_TIMEOUT(!ui::quickRedactAccountLookupRunning(),5000);}
 }
 // M20: a real exit. A child process starts a run whose account lookup does
 // not return, then quits; QApplication's destructor must cancel the worker
 // and the process must end within quickRedactExitWaitMs + 500 ms, with exit
 // code 0. Without the post routine the cooperative lookup never sees the
 // cancel, so the first case fails.
 void aRealExitEndsWithinTheLimit_data() {QTest::addColumn<QString>("mode");QTest::newRow("cooperative lookup")<<"cooperative";QTest::newRow("stuck lookup")<<"stuck";}
 void aRealExitEndsWithinTheLimit() {
  QFETCH(QString,mode);
  QProcess child;auto environment=QProcessEnvironment::systemEnvironment();environment.insert("PUTGD_RUNNER_EXIT_CHILD",mode);
  child.setProcessEnvironment(environment);child.setProcessChannelMode(QProcess::SeparateChannels);
  child.start(QCoreApplication::applicationFilePath(),{});
  QVERIFY(child.waitForStarted(5000));
  QByteArray out;QElapsedTimer sinceQuit;
  PUTGD_TRY_VERIFY_WITH_TIMEOUT((out+=child.readAllStandardOutput(),out.contains("quit\n")),10000);
  sinceQuit.start();
  // waitForFinished is false for a process that already ended (the cooperative one ends at once).
  QVERIFY(child.state()==QProcess::NotRunning||child.waitForFinished(test::scaled(5000)));
  const auto ended=sinceQuit.elapsed();
  out+=child.readAllStandardOutput();
  qInfo("%s: ended %lld ms after quitting",qPrintable(mode),ended);
  QCOMPARE(child.exitStatus(),QProcess::NormalExit);QCOMPARE(child.exitCode(),0);
  QVERIFY2(out.startsWith("lookup\n"),out.constData());
  QVERIFY2(ended<ui::quickRedactExitWaitMs+test::scaled(500),qPrintable(QString::number(ended)));
  // #1662: no lower bound for the stuck case. The clock starts when this
  // process notices "quit", which a loaded runner delays by a poll or more, so
  // a floor fails on a correct child; the bound that matters is the upper one.
  if(mode=="cooperative"){QVERIFY2(out.contains("cancel seen\n"),out.constData());QVERIFY2(ended<test::scaled(300),qPrintable(QString::number(ended)));}
 }
};
int main(int argc,char** argv) {
 if(qEnvironmentVariableIsSet("PUTGD_RUNNER_EXIT_CHILD"))return exitChild(argc,argv);
 QCoreApplication app(argc,argv);
 QuickRedactRunnerTest test;
 return QTest::qExec(&test,argc,argv);
}
#include "test_quick_redact_runner.moc"
