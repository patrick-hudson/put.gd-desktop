#include "QuickRedactRunner.h"
#include "core/ParentDeath.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMutex>
#include <QMutexLocker>
#include <QProcess>
#include <QProcessEnvironment>
#include <QThread>
#include <QTimer>
#include <thread>
#include <QWaitCondition>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numeric>
#include <optional>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#if __has_include(<linux/landlock.h>)
#include <linux/landlock.h>
#endif
#ifndef CLOSE_RANGE_CLOEXEC
#define CLOSE_RANGE_CLOEXEC (1U << 2)
#endif

namespace putgd::ui {
namespace {
// What the worker has found so far, and whether it should stop. The worker
// and the interface thread both hold it, so neither outlives the other's data:
// the worker owns its inputs, and nothing here points at the editor.
struct Progress {
 QMutex mutex;
 std::optional<editor::quickRedact::Result> result;
 std::atomic_bool cancel{false};
 bool delivered=false; // interface thread only
 bool finished=false; // under mutex: the worker's final result is in `result`
};
// The workers still running. Read and written on the interface thread only,
// and never destroyed, since the exit wait runs while the application object
// goes away.
QHash<QThread*,std::shared_ptr<Progress>>& live() {static auto* value=new QHash<QThread*,std::shared_ptr<Progress>>;return *value;}
QMutex& settingsMutex() {static auto* value=new QMutex;return *value;}
AccountLookup& lookup() {static auto* value=new AccountLookup([](const std::function<bool()>& stopped){return currentAccount(stopped);});return *value;}
QString& matcherProgram() {static auto* value=new QString;return *value;}
std::atomic_int starts{0};
// The process is exiting (QApplication's destructor): an account lookup
// still running must not reach the system bus.
std::atomic_bool exiting{false};
// One account lookup at a time for the whole process, on a thread of its own
// (getpwuid_r cannot be interrupted). A run waits for it at most
// quickRedactAccountWaitMs; a run that starts while one is still going waits
// for that one instead of starting another, so a stalled directory service
// never stacks lookups. Never destroyed: the thread may outlive everything.
struct SharedLookup {QMutex mutex;QWaitCondition answered;bool running=false;bool done=false;Account account;};
SharedLookup& sharedLookup() {static auto* value=new SharedLookup;return *value;}
std::optional<Account> accountWithin(const AccountLookup& read,const std::atomic_bool& cancel) {
 auto& shared=sharedLookup();
 QMutexLocker lock(&shared.mutex);
 if(!shared.running){
  shared.running=true;shared.done=false;
  std::thread([read]{
   const auto account=read([]{return exiting.load();});
   auto& shared=sharedLookup();QMutexLocker lock(&shared.mutex);
   shared.account=account;shared.done=true;shared.running=false;shared.answered.wakeAll();
  }).detach();
 }
 const QDeadlineTimer deadline(quickRedactAccountWaitMs);
 while(!shared.done){
  if(cancel.load()||deadline.hasExpired())return std::nullopt;
  shared.answered.wait(&shared.mutex,QDeadlineTimer(qMin<qint64>(50,deadline.remainingTime())));
 }
 return shared.account;
}
// At exit the process's static data goes away, matching's compiled
// expressions among it. QApplication's destructor (a post routine) therefore
// stops the workers first: it sets their cancel flags, which they read after
// the password entry, before the AccountsService call and every 50 ms while
// the matcher child runs (which they then kill), and waits at most
// quickRedactExitWaitMs. A worker still running then (in a directory-service
// lookup that does not return, say) is left to end on its own.
void stopAtExit() {
 exiting.store(true);
 const QDeadlineTimer deadline(quickRedactExitWaitMs);
 stopQuickRedactWorkers(deadline);
 // A lookup still running gets the rest of the same limit: told the process is
 // exiting, it skips the bus and ends; one stuck in the directory service is
 // left behind.
 auto& shared=sharedLookup();QMutexLocker lock(&shared.mutex);
 while(shared.running&&!deadline.hasExpired())shared.answered.wait(&shared.mutex,deadline);
}
QString program() {
 QMutexLocker lock(&settingsMutex());
 if(!matcherProgram().isEmpty())return matcherProgram();
 // The editor is putgd-ui itself; anything else (a test) looks beside it.
 const QFileInfo self(QCoreApplication::applicationFilePath());
 return self.fileName()==QLatin1String("putgd-ui")?self.absoluteFilePath():self.absolutePath()+QStringLiteral("/putgd-ui");
}
// The pattern matcher in a child process, killed at `deadline` or on cancel.
// It reports each pattern as it ends, so the ones it finished survive a kill;
// the rest are missing, and find reports them skipped. Nothing about the
// patterns or the text is logged; they cross only the pipe.
// One outcome line from the child, checked whole: exactly {p, f, h}, p a pattern
// index, f a bool, h a list of [subject, start, length] with 0 <= start <=
// size and 1 <= length <= size - start. Anything else is not finished.
editor::quickRedact::PatternOutcome outcomeFrom(const QJsonObject& line,const QStringList& subjects) {
 editor::quickRedact::PatternOutcome outcome;outcome.pattern=-1;
 const auto whole=[](const QJsonValue& value,qint64 most,qint64& out){
  if(!value.isDouble())return false;const double d=value.toDouble();
  if(!(d>=0&&d<=double(most))||d!=std::floor(d))return false;out=qint64(d);return true;
 };
 qint64 pattern=0;
 if(line.size()!=3||!whole(line["p"],1<<20,pattern)||!line["f"].isBool()||!line["h"].isArray())return outcome;
 outcome.pattern=int(pattern);
 if(!line["f"].toBool())return outcome;
 for(const auto& value:line["h"].toArray()){
  const auto hit=value.toArray();qint64 subject=0,start=0,length=0;
  if(!value.isArray()||hit.size()!=3||!whole(hit.at(0),qint64(subjects.size())-1,subject))return outcome;
  const qint64 size=subjects.at(subject).size();
  if(!whole(hit.at(1),size,start)||!whole(hit.at(2),size-start,length)||length<1)return outcome;
  outcome.hits.append({int(subject),qsizetype(start),qsizetype(length)});
 }
 outcome.finished=true;
 return outcome;
}
QList<editor::quickRedact::PatternOutcome> matchInChild(const QStringList& subjects,const editor::quickRedact::Breaks& breaks,const QStringList& patterns,QDeadlineTimer deadline,const std::atomic_bool& cancel) {
 QList<editor::quickRedact::PatternOutcome> out;
 if(deadline.hasExpired()||cancel.load())return out;
 QProcess process;
 process.setProcessChannelMode(QProcess::SeparateChannels);process.setStandardErrorFile(QProcess::nullDevice());
 // Cleared: the child needs nothing from the environment.
 QProcessEnvironment environment;environment.insert(QStringLiteral("LC_ALL"),QStringLiteral("C.UTF-8"));process.setProcessEnvironment(environment);
 const auto parent=::getpid();
 process.setChildProcessModifier([parent]{
  // Only async-signal-safe calls between fork and exec.
  if(!dieWithParent(parent,SIGKILL))::_exit(127);
#ifdef SYS_close_range
  ::syscall(SYS_close_range,3U,~0U,CLOSE_RANGE_CLOEXEC);
#endif
 });
 QElapsedTimer clock;clock.start();
 process.start(program(),{QStringLiteral("--match-patterns")});
 if(!process.waitForStarted(int(qBound(qint64(1),deadline.remainingTime(),qint64(2000))))){process.kill();process.waitForFinished(1000);return out;}
 ++starts;
 QJsonArray offsets;for(const auto& subject:breaks){QJsonArray own;for(const auto offset:subject)own.append(qint64(offset));offsets.append(own);}
 QJsonObject request{{"subjects",QJsonArray::fromStringList(subjects)},{"breaks",offsets},{"patterns",QJsonArray::fromStringList(patterns)}};
 process.write(QJsonDocument(request).toJson(QJsonDocument::Compact));process.closeWriteChannel();
 // Each pattern counts once: a second outcome for it makes it not finished, and
 // a line cut short by the kill is no outcome at all.
 QByteArray pending;QHash<int,editor::quickRedact::PatternOutcome> seen;
 const auto take=[&]{
  pending+=process.readAllStandardOutput();
  for(qsizetype end;(end=pending.indexOf('\n'))>=0;){
   QJsonParseError error{};const auto document=QJsonDocument::fromJson(pending.left(end),&error);pending.remove(0,end+1);
   if(error.error!=QJsonParseError::NoError||!document.isObject())continue;
   // The line's pattern as sent, read before the line is judged: a pattern
   // with any malformed or second line is skipped, whatever else arrives.
   const auto object=document.object();const auto raw=object["p"];
   if(!raw.isDouble()||raw.toDouble()!=std::floor(raw.toDouble())||raw.toDouble()<0||raw.toDouble()>=double(patterns.size()))continue;
   const int pattern=int(raw.toDouble());
   auto outcome=outcomeFrom(object,subjects);
   if(seen.contains(pattern)||outcome.pattern!=pattern){editor::quickRedact::PatternOutcome skipped;skipped.pattern=pattern;seen.insert(pattern,skipped);continue;}
   seen.insert(pattern,std::move(outcome));
  }
 };
 while(process.state()!=QProcess::NotRunning&&seen.size()<patterns.size()&&!deadline.hasExpired()&&!cancel.load()){
  process.waitForReadyRead(int(qBound(qint64(1),deadline.remainingTime(),qint64(50))));
  take();
 }
 take();
 if(process.state()!=QProcess::NotRunning){process.kill();process.waitForFinished(1000);}
 // What reached the pipe before the kill still counts.
 take();
 for(auto it=seen.begin();it!=seen.end();++it)out.append(std::move(it.value()));
 return out;
}
#if defined(SYS_landlock_create_ruleset)&&defined(LANDLOCK_CREATE_RULESET_VERSION)
// Landlock with every file-system right handled and none granted, applied
// before the child reads its input: from then on it can open no file at all.
// Best effort: an older kernel keeps the other limits.
void denyFiles() {
 const long abi=::syscall(SYS_landlock_create_ruleset,nullptr,0,LANDLOCK_CREATE_RULESET_VERSION);
 if(abi<1)return;
 landlock_ruleset_attr attribute{};
 attribute.handled_access_fs=abi>=5?(1ULL<<16)-1:abi>=3?(1ULL<<15)-1:abi>=2?(1ULL<<14)-1:(1ULL<<13)-1;
 const int fd=int(::syscall(SYS_landlock_create_ruleset,&attribute,sizeof(attribute),0));
 if(fd<0)return;
 ::syscall(SYS_landlock_restrict_self,fd,0);::close(fd);
}
#else
void denyFiles() {}
#endif
}
void setQuickRedactAccountLookup(AccountLookup replacement) {
 QMutexLocker lock(&settingsMutex());
 lookup()=replacement?std::move(replacement):AccountLookup([](const std::function<bool()>& stopped){return currentAccount(stopped);});
}
bool quickRedactAccountLookupRunning() {auto& shared=sharedLookup();QMutexLocker lock(&shared.mutex);return shared.running;}
void setQuickRedactMatcherProgram(QString path) {QMutexLocker lock(&settingsMutex());matcherProgram()=std::move(path);}
int quickRedactMatcherStarts() {return starts.load();}
bool stopQuickRedactWorkers(QDeadlineTimer limit) {
 for(auto it=live().cbegin();it!=live().cend();++it)it.value()->cancel.store(true);
 bool all=true;
 for(auto it=live().cbegin();it!=live().cend();++it)all=it.key()->wait(limit)&&all;
 return all;
}
void runQuickRedact(QObject* context,QList<editor::RecognizedWord> candidates,QStringList categories,editor::quickRedact::Sources sources,std::function<void(editor::quickRedact::Result)> done,int budgetMs,QStringList codes) {
 auto progress=std::make_shared<Progress>();
 const bool patterns=categories.contains(QStringLiteral("list"))&&!sources.patterns.isEmpty();
 // Given up on before anything was found: every pattern is reported skipped,
 // never the page as checked.
 QList<int> allPatterns(patterns?sources.patterns.size():0);std::iota(allPatterns.begin(),allPatterns.end(),0);
 AccountLookup read;{QMutexLocker lock(&settingsMutex());read=lookup();}
 // The deadline counts from here: the account lookup, matching and the child.
 const QDeadlineTimer deadline(budgetMs);
 auto* thread=QThread::create([candidates=std::move(candidates),categories=std::move(categories),sources=std::move(sources),codes=std::move(codes),allPatterns,progress,budgetMs,read=std::move(read),deadline]() mutable {
  const auto stopped=[&progress]{return progress->cancel.load();};
  // #1941, #3777: classify QR codes for all non-pattern, non-account categories up front and record
  // them in `progress->result` immediately, so a slow account lookup or long-running find() that
  // hits the delivery grace timer never leaves a 2FA, Wi-Fi, contact or payment QR code uncovered.
  QList<editor::quickRedact::CodeMatch> earlyCodes;
  auto publishEarly=[&](bool nameUnchecked){
   QMutexLocker lock(&progress->mutex);
   if(!progress->result){
    editor::quickRedact::Result init;init.skippedPatterns=allPatterns;init.nameUnchecked=nameUnchecked;
    progress->result=std::move(init);
   }
   progress->result->codeMatches=earlyCodes;
   progress->result->nameUnchecked=nameUnchecked;
  };
  auto unmatchedCodes=[&](){
   QSet<int> matched;for(const auto& cm:std::as_const(earlyCodes))matched.insert(cm.index);
   QStringList remaining=codes;
   for(const int idx:matched)if(idx>=0&&idx<remaining.size())remaining[idx].clear();
   return remaining;
  };
  if(!codes.isEmpty()&&!stopped()){
   QStringList immediate=categories;
   if(immediate.contains(QStringLiteral("name"))&&sources.login.isEmpty())immediate.removeAll(QStringLiteral("name"));
   editor::quickRedact::Sources noPatterns=sources;noPatterns.patterns.clear();
   if(!immediate.isEmpty()){
    earlyCodes=editor::quickRedact::matchCodes(codes,immediate,noPatterns,0,&progress->cancel).codeMatches;
    if(!earlyCodes.isEmpty())publishEarly(false);
   }
  }
  // The account is read off the interface thread: getpwuid_r can wait on a
  // directory service and the AccountsService fallback on the system bus. The
  // other categories never wait longer than quickRedactAccountWaitMs for it:
  // without an answer by then they run on, and the name is reported unchecked.
  bool nameUnchecked=false;
  if(categories.contains(QStringLiteral("name"))&&sources.login.isEmpty()){
   if(const auto account=accountWithin(read,progress->cancel)){
    sources.login=account->login;sources.realName=account->realName;
    if(!codes.isEmpty()&&!stopped()){
     const auto remaining=unmatchedCodes();
     if(std::any_of(remaining.cbegin(),remaining.cend(),[](const QString& s){return !s.isEmpty();})){
      editor::quickRedact::Sources nameOnly=sources;nameOnly.patterns.clear();
      const auto byName=editor::quickRedact::matchCodes(remaining,{QStringLiteral("name")},nameOnly,0,&progress->cancel);
      if(!byName.codeMatches.isEmpty()){earlyCodes+=byName.codeMatches;publishEarly(false);}
     }
    }
   }else{categories.removeAll(QStringLiteral("name"));nameUnchecked=true;if(!earlyCodes.isEmpty())publishEarly(true);}
  }
  // The editor may have closed meanwhile.
  if(stopped())return;
  const editor::quickRedact::PatternMatcher matcher=[&](const QStringList& subjects,const editor::quickRedact::Breaks& breaks,const QStringList& patterns){return matchInChild(subjects,breaks,patterns,deadline,progress->cancel);};
  auto result=editor::quickRedact::find(candidates,categories,sources,budgetMs,[&progress,&earlyCodes,nameUnchecked](const editor::quickRedact::Result& partial){
   QMutexLocker lock(&progress->mutex);progress->result=partial;progress->result->codeMatches=earlyCodes;progress->result->nameUnchecked=nameUnchecked;
  },&progress->cancel,matcher);
  result.codeMatches=earlyCodes;
  if(!codes.isEmpty()&&!stopped()&&categories.contains(QStringLiteral("list"))&&!sources.patterns.isEmpty()){
   const auto remaining=unmatchedCodes();
   if(std::any_of(remaining.cbegin(),remaining.cend(),[](const QString& s){return !s.isEmpty();})){
    const int left=int(qBound(qint64(0),deadline.remainingTime(),qint64(qMax(0,budgetMs))));
    const auto codeResult=editor::quickRedact::matchCodes(remaining,{QStringLiteral("list")},sources,left,&progress->cancel,matcher);
    result.codeMatches+=codeResult.codeMatches;
    for(const int p:codeResult.skippedPatterns)if(!result.skippedPatterns.contains(p))result.skippedPatterns.append(p);
    std::sort(result.skippedPatterns.begin(),result.skippedPatterns.end());
    result.unfinished=result.unfinished||codeResult.unfinished;
   }
  }
  result.nameUnchecked=nameUnchecked;
  QMutexLocker lock(&progress->mutex);progress->result=std::move(result);progress->finished=true;
 });
 auto deliver=[progress,allPatterns,done=std::move(done)]{
  if(progress->delivered)return;
  progress->delivered=true;
  editor::quickRedact::Result result;result.skippedPatterns=allPatterns;
  // A worker that hadn't ended by the deadline says so (#1804: a check must never read that as clean).
  {QMutexLocker lock(&progress->mutex);if(progress->result)result=*progress->result;result.unfinished=!progress->finished;}
  if(done)done(std::move(result));
 };
 // Both run on the interface thread, and only while `context` exists; the
 // thread deletes itself when it ends, whether or not anyone still waits.
 QObject::connect(thread,&QThread::finished,context,deliver);
 QObject::connect(thread,&QThread::finished,thread,&QObject::deleteLater);
 QTimer::singleShot(budgetMs+quickRedactGraceMs,context,deliver);
 static const bool registered=[]{qAddPostRoutine(stopAtExit);return true;}();
 Q_UNUSED(registered);
 live().insert(thread,progress);
 QObject::connect(thread,&QObject::destroyed,[thread]{live().remove(thread);});
 thread->start(QThread::LowPriority);
}
int runQuickRedactMatcher() {
 // Confined before reading anything: no new privileges, not dumpable, no file
 // it may write (RLIMIT_FSIZE 0) or open (Landlock), few descriptors, no core
 // and a CPU limit as a backstop to the parent's kill.
 ::prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0);::prctl(PR_SET_DUMPABLE,0,0,0,0);
 const auto limit=[](int resource,rlim_t value){struct rlimit l{value,value};::setrlimit(resource,&l);};
 limit(RLIMIT_FSIZE,0);limit(RLIMIT_CORE,0);limit(RLIMIT_NOFILE,16);limit(RLIMIT_CPU,30);
 denyFiles();
 // The request: subjects and patterns, at most 64 MiB.
 QByteArray input;char buffer[65536];
 for(;;){
  const auto count=::read(STDIN_FILENO,buffer,sizeof buffer);
  if(count<0&&errno==EINTR)continue;
  if(count<=0)break;
  input.append(buffer,count);if(input.size()>64*1024*1024)return 2;
 }
 const auto request=QJsonDocument::fromJson(input).object();
 QStringList subjects,patterns;editor::quickRedact::Breaks breaks;
 for(const auto& value:request["subjects"].toArray())subjects.append(value.toString());
 for(const auto& value:request["breaks"].toArray()){auto& own=breaks.emplace_back();for(const auto& offset:value.toArray())own.append(qsizetype(offset.toInteger()));}
 for(const auto& value:request["patterns"].toArray())patterns.append(value.toString());
 // One line a pattern, written as it ends. A pattern with more hits than
 // could ever be words is reported unfinished rather than flooding the pipe;
 // hits that reach no break of a pair or a closed line are left out first.
 constexpr qsizetype maximumHits=200000;
 editor::quickRedact::matchPatterns(subjects,patterns,[](editor::quickRedact::PatternOutcome outcome){
  if(outcome.hits.size()>maximumHits){outcome.finished=false;outcome.hits.clear();}
  QJsonArray hits;for(const auto& hit:outcome.hits)hits.append(QJsonArray{hit.subject,qint64(hit.start),qint64(hit.length)});
  const auto line=QJsonDocument(QJsonObject{{"p",outcome.pattern},{"f",outcome.finished},{"h",hits}}).toJson(QJsonDocument::Compact)+'\n';
  std::fwrite(line.constData(),1,size_t(line.size()),stdout);std::fflush(stdout);
 },breaks);
 std::fflush(stdout);
 ::_exit(0);
}
}
