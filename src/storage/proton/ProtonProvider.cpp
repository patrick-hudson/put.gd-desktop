#include "storage/worker/HelperProcess.h"
#include "OutputBudget.h"
#include "ProtonProvider.h"
#include "core/HostEnvironment.h"
#include "secrets/KeyringState.h"
#include "core/ByteSize.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QLocale>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QLockFile>
#include <QFileInfo>
#include <QStandardPaths>
#ifdef Q_OS_UNIX
#include <ctime>
#include <unistd.h>
#include <sys/stat.h>
#include <cerrno>
#endif
#include <chrono>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include "putgd/strings/storage.h"

namespace putgd {
namespace {
Error parseError(const QJsonObject& value) {auto code=value["code"].toString();if(code=="request_timeout")code="proton_request_timeout";return {code,value["message"].toString(),value["details"].toObject()};}
bool nodeUid(const QString& value) {
 static const QRegularExpression pattern("^([A-Za-z0-9=_-]{88,108}|[A-Za-z0-9_-]{22})~([A-Za-z0-9=_-]{88,108}|[A-Za-z0-9_-]{22})$");
 return pattern.match(value).hasMatch();
}
bool storageHost(const QString& value) {
 static const QRegularExpression pattern("^[a-z0-9-]{1,48}\\.proton\\.me$");
 return value!=QLatin1String("drive-api.proton.me")&&pattern.match(value).hasMatch();
}
QString runtimePath() {
 const auto app=QCoreApplication::applicationDirPath();
 if(app==QString::fromUtf8(PUTGD_PROTON_BUILD_APP_DIR))return QString::fromUtf8(PUTGD_PROTON_BUILD_RUNTIME);
 return QDir(app).filePath(PUTGD_PROTON_INSTALL_RELATIVE);
}
bool runtimeHashMatches() {
 QFile file(runtimePath());QCryptographicHash hash(QCryptographicHash::Sha512);
 return !QString::fromUtf8(PUTGD_PROTON_RUNTIME_SHA512).isEmpty() && file.open(QIODevice::ReadOnly)
   && hash.addData(&file) && hash.result().toHex()==QByteArray(PUTGD_PROTON_RUNTIME_SHA512);
}
// Hashing the runtime (about 110 MB) takes most of a second, so one verdict stands for
// as long as the file is the same one: a replaced or rewritten file has another inode,
// size or change time, and is hashed again. A caller waits for a hash already under way,
// unless it may not hash: it then learns only whether the file is already known good.
// The boot clock goes on while the machine sleeps: a helper kept before a suspend has expired on resume.
qint64 bootMs() {timespec now{};::clock_gettime(CLOCK_BOOTTIME,&now);return qint64(now.tv_sec)*1000+now.tv_nsec/1000000;}
// Which helper this is, among those started ahead and kept: an address can be used again, a number is not.
std::atomic<quint64> serials{0};
bool runtimeVerified(bool mayHash=true) {
#ifdef Q_OS_UNIX
 struct Identity {
  dev_t device=0;ino_t inode=0;off_t size=0;timespec modified{},changed{};
  bool operator==(const Identity& other) const {return device==other.device&&inode==other.inode&&size==other.size&&modified.tv_sec==other.modified.tv_sec&&modified.tv_nsec==other.modified.tv_nsec&&changed.tv_sec==other.changed.tv_sec&&changed.tv_nsec==other.changed.tv_nsec;}
 };
 const auto identify=[](Identity& identity){
  struct stat info;if(::stat(QFile::encodeName(runtimePath()).constData(),&info)!=0)return false;
  identity={info.st_dev,info.st_ino,info.st_size,info.st_mtim,info.st_ctim};return true;
 };
 static std::mutex mutex;static std::optional<Identity> verified;
 std::unique_lock lock(mutex,std::defer_lock);
 if(mayHash)lock.lock();else if(!lock.try_lock())return false;
 Identity before,after;if(!identify(before))return false;
 if(verified&&*verified==before)return true;
 if(!mayHash||!runtimeHashMatches())return false;
 // Only a file that stayed the same while it was hashed is remembered.
 if(identify(after)&&after==before)verified=after;
 return true;
#else
 return mayHash&&runtimeHashMatches();
#endif
}
}
struct ProtonProvider::Helper {
 QLockFile lock;QTemporaryDir root;HelperProcess process;
 // The keychain reference of the account it holds.
 QString reference;
 // It answers request lines in turn (--session) instead of one request to the end of its input.
 bool lines=false;
 // The warm-ups it was sent whose answers have not been read yet, oldest first, each as the boot
 // clock time its answer is due by: counted from when it was written, 30 s for a helper started for
 // it, KeptWarmMs for a kept one. What it has said that is not a whole line yet is in `heard`.
 std::deque<qint64> owed;QByteArray heard;
 // It was kept, and no warm-up has been written to it since: before any use it answers one.
 bool unchecked=false;
 // It has been kept at least once: a warm-up of its that is late ends it gently (see callOnce).
 bool keptOnce=false;
 // Which helper started ahead, or kept, this is (see `serials`).
 quint64 serial=0;
 // A finished session passed it on: to an operation that had asked for the account meanwhile, or
 // to the next action. No operation owns it; the waiting set does.
 bool passedOn=false;
 // No operation is registered for its account: it waits for the next action until `expires`
 // (bootMs), when `watch` retires it.
 bool kept=false;qint64 expires=0;
 // Already counted as retiring for its account (see leaveLocked).
 bool reserved=false;
 // It has answered something (a warm-up or a request): its next answer's time is the request's own,
 // not its start and sign-in.
 bool answered=false;
 // It took longer than KeptSlowMs to answer a request whose time is Proton's alone (see callOnce).
 // Never cleared: a connection keeps its Proton backend for its life (measured), so whatever made it
 // slow may last (not traced). A heuristic: it is neither kept nor passed on (see Session).
 bool slow=false;
 enum class Heard{Quiet,Spoke,Ended};
 // Reads what it has said, without waiting. Every whole line must be exactly the answer to the
 // oldest warm-up it owes, {"ok":true,"result":{}}; anything else, or a line it doesn't owe, is
 // Spoke. Ended: it has gone, or closed its output.
 Heard listen(){
  if(process.outputOpen())heard+=process.read(64*1024);
  while(heard.contains('\n')){
   const auto line=heard.left(heard.indexOf('\n'));heard.remove(0,line.size()+1);
   QJsonParseError parse;const auto value=QJsonDocument::fromJson(line,&parse);
   if(owed.empty()||parse.error!=QJsonParseError::NoError||!value.isObject()||value.object()!=QJsonObject{{"ok",true},{"result",QJsonObject{}}})return Heard::Spoke;
   owed.pop_front();answered=true;
  }
  // Part of a line is only ever the start of an answer it owes.
  if(heard.size()>=64*1024||(owed.empty()&&!heard.isEmpty()))return Heard::Spoke;
  return process.outputOpen()&&process.running()?Heard::Quiet:Heard::Ended;
 }
 // Lets a helper nobody will ask again end by itself. It finishes what it is doing first:
 // a helper killed while it refreshes the session loses the account. `hurry`, given how long
 // it has waited since the helper's input closed, ends the wait.
 void finish(const std::function<bool(qint64)>& hurry){
  process.closeInput();
  QElapsedTimer waited;waited.start();
  while(waited.elapsed()<30000&&!hurry(waited.elapsed())&&!process.waitForFinished(50)){}
  if(process.running()){process.kill();process.waitForFinished(5000);}
 }
 explicit Helper(const QString& lockPath):lock(lockPath),root(QDir::tempPath()+"/putgd-proton-XXXXXX"){}
 // A helper waiting for a request ends when its input closes.
 ~Helper(){
  if(!process.running())return;
  process.closeInput();if(!process.waitForFinished(2000)){process.kill();process.waitForFinished(5000);}
 }
};
// Helpers that wait for a request, by keychain reference: one started ahead of its operation,
// or one a finished session passed on. `asked` counts the operations registered for the account
// (see anticipate). `changed` wakes the expiry of a kept helper that was taken, re-warmed or stopped.
struct ProtonProvider::Waiting {
 std::mutex mutex;std::condition_variable changed;std::map<QString,std::unique_ptr<Helper>> helpers;std::map<QString,int> asked;bool closed=false;
};
struct ProtonProvider::Session {
 QString reference;std::unique_ptr<Helper> helper;std::shared_ptr<Waiting> waiting;ProtonProvider* owner=nullptr;
 // The session's helper, signed in and connected, waits for the next request instead of a new
 // one: an operation registered for this account (see anticipate) takes it, else the next action
 // within KeptHelperMs. Only a helper that waits for its next request, and has said nothing since
 // its last clean answer, is passed on; any other ends here. The session's own operation is
 // registered too, so its helper is kept once that operation ends, if no other took it.
 // A helper that was slow (see KeptSlowMs) is neither passed on nor kept: the pass exists only to
 // save time. It is retired, and an operation waiting for the account waits for it to go and then
 // starts its own, as the next action does.
 ~Session(){
  if(!helper||!waiting||!owner||!helper->lines)return;
  auto& process=helper->process;
  if(!process.running()||!process.outputOpen()||process.waitForReadable(0))return;
  quint64 expiry=0;std::unique_ptr<Helper> unclean;
  {
   std::lock_guard lock(waiting->mutex);
   if(waiting->closed||owner->stopping_.load()||waiting->helpers.count(reference))return;
   if(helper->slow){
    // Counted as retiring before the mutex is released: a request that looks for the account's
    // helpers from now on waits for it instead of finding the account busy.
    owner->reserveLocked(*helper);unclean=std::move(helper);
   }else{
    // It has answered cleanly and owes nothing.
    helper->serial=0;helper->passedOn=true;
    waiting->helpers[reference]=std::move(helper);
    // Its expiry's watch is counted here, under the mutex: a provider closing after this waits for it.
    if(!waiting->asked.count(reference))unclean=owner->keepLocked(reference,expiry);
   }
  }
  owner->retire(std::move(unclean));
  if(expiry)owner->watch(reference,expiry);
 }
};
namespace {
// One session per provider and thread: an operation's requests all run on its own thread.
QHash<const ProtonProvider*,std::weak_ptr<void>>& threadSessions() {thread_local QHash<const ProtonProvider*,std::weak_ptr<void>> sessions;return sessions;}
QByteArray warmRequest(const Destination& destination) {
 return QJsonDocument(QJsonObject{{"schemaVersion",1},{"method","warm"},{"destination",destination.toJson()}}).toJson(QJsonDocument::Compact)+'\n';
}
}
ProtonProvider::ProtonProvider():waiting_(std::make_shared<Waiting>()){}
ProtonProvider::~ProtonProvider() {
 stopping_.store(true);
 if(verifier_.joinable())verifier_.join();
 std::map<QString,std::unique_ptr<Helper>> unused;
 {std::lock_guard lock(waiting_->mutex);waiting_->closed=true;unused.swap(waiting_->helpers);}
 // Kept helpers' expiries end now; they are counted in retiring_ below.
 waiting_->changed.notify_all();
 for(auto& entry:unused)retire(std::move(entry.second));
 std::unique_lock lock(retiringMutex_);retired_.wait(lock,[this]{return retiring_==0;});
}
void ProtonProvider::shutdown() {
 // Under the mutex, so an expiry about to wait sees it.
 {std::lock_guard lock(waiting_->mutex);stopping_.store(true);}
 waiting_->changed.notify_all();
}
void ProtonProvider::prepare() {
 if(prepared_.exchange(true))return;
 verifier_=std::thread([]{runtimeVerified();});
}
std::shared_ptr<void> ProtonProvider::openSession(const Destination& destination) {
 const auto reference=destination.credentialReference["reference"].toString();
 if(reference.isEmpty()||threadSessions().value(this).lock())return {};
 auto opened=std::make_shared<Session>();opened->reference=reference;opened->waiting=waiting_;opened->owner=this;threadSessions().insert(this,opened);return opened;
}
std::shared_ptr<ProtonProvider::Session> ProtonProvider::session(const QString& reference) const {
 auto current=std::static_pointer_cast<Session>(threadSessions().value(this).lock());
 return current&&current->reference==reference?current:nullptr;
}
std::unique_ptr<ProtonProvider::Helper> ProtonProvider::start(const QString& reference,bool lines,int lockWaitMs,bool mayHash,const std::shared_ptr<std::atomic_bool>& cancelled,Error& error) {
 if(!runtimeVerified(mayHash)){error={"proton_runtime_unavailable",putgd::strings::storage::proton_provider::the_bundled_proton_runtime_is(),{}};return {};}
 // Separate helper processes share a rotating auth session. Serialize each
 // helper's whole life by keychain reference, including setup and token refresh.
 const auto lockRoot=QString("/tmp/putgd-proton-accounts-%1").arg(getuid());
 // mkdir is atomic and does not follow a pre-existing /tmp symlink.
 if(::mkdir(QFile::encodeName(lockRoot).constData(),0700)!=0&&errno!=EEXIST){error={"proton_lock_unavailable",putgd::strings::storage::proton_provider::couldnt_create_the_folder_proton(),{}};return {};}
 const QFileInfo lockInfo(lockRoot);
 if(lockInfo.ownerId()!=getuid()||lockInfo.permissions()&(QFile::ReadGroup|QFile::WriteGroup|QFile::ExeGroup|QFile::ReadOther|QFile::WriteOther|QFile::ExeOther)){error={"proton_lock_unavailable",putgd::strings::storage::proton_provider::the_proton_account_lock_folder(),{}};return {};}
 if(!lockInfo.isDir()||lockInfo.isSymLink()||lockInfo.canonicalFilePath()!=lockInfo.absoluteFilePath()){error={"proton_lock_unavailable",putgd::strings::storage::proton_provider::the_proton_account_lock_path(),{}};return {};}
 const auto accountKey=QString::fromLatin1(QCryptographicHash::hash(reference.toUtf8(),QCryptographicHash::Sha256).toHex());
 auto started=std::make_unique<Helper>(QDir(lockRoot).filePath(accountKey+".lock"));started->lock.setStaleLockTime(0);started->lines=lines;started->reference=reference;
 if(!started->lock.tryLock(lockWaitMs)){error={"proton_account_busy",putgd::strings::storage::proton_provider::another_upload_check_is_already(),{}};return {};}
 if(stopping_.load()||(cancelled&&cancelled->load())){error={"operation_cancelled",putgd::strings::storage::proton_provider::cancelled_before_the_request_was(),{}};return {};}
 if(!started->root.isValid()){error={"proton_private_storage",putgd::strings::storage::proton_provider::couldnt_create_a_temporary_folder(),{}};return {};}
 QFile::setPermissions(started->root.path(),QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);
 QString program=runtimePath();
 QStringList arguments{lines?"--session":"--stdio"};
#ifdef PUTGD_PROTON_LOADER
 // The bundled Bun executable must remain byte-identical to its source catalog.
 arguments.prepend(program);
 const auto libraries=QString::fromUtf8(PUTGD_PROTON_LIBRARY_PATH);
 if(!libraries.isEmpty()){arguments.prepend(libraries);arguments.prepend("--library-path");}
 program=QString::fromUtf8(PUTGD_PROTON_LOADER);
#endif
 if(!started->process.start(program,arguments,helperEnvironment(host::environment(),started->root.path()))){error={"proton_runtime_start",putgd::strings::storage::proton_provider::couldnt_start_the_bundled_proton(),{}};return {};}
 return started;
}
// Ends a helper nobody will ask again, without making the caller wait for it. Until it has gone it
// counts as retiring for its account, and a request for that account waits for it (awaitRetired)
// instead of finding the account busy.
void ProtonProvider::retire(std::unique_ptr<Helper> helper,bool killNow) {
 if(!helper)return;
 if(killNow)helper->process.kill();
 helper->process.closeInput();
 const auto reference=helper->reference;
 if(!helper->reserved){std::lock_guard lock(retiringMutex_);++retiring_;++retiringAccounts_[reference];}
 std::thread([this,reference,helper=std::move(helper)]() mutable {
  // It finishes what it is doing, unless put.gd is closing, or a request is waiting for the account:
  // then it has KeptGraceMs from when its input closed.
  helper->finish([this,&reference](qint64 waited){
   if(stopping_.load())return true;
   if(waited<keptGraceMs_.load())return false;
   std::lock_guard lock(retiringMutex_);return awaitingAccounts_.count(reference)>0;
  });
  helper.reset();
  std::lock_guard lock(retiringMutex_);--retiring_;
  if(const auto found=retiringAccounts_.find(reference);found!=retiringAccounts_.end()&&--found->second<=0)retiringAccounts_.erase(found);
  retired_.notify_all();
 }).detach();
}
void ProtonProvider::reserveLocked(Helper& helper) {
 {std::lock_guard lock(retiringMutex_);++retiring_;++retiringAccounts_[helper.reference];}
 helper.reserved=true;
}
std::unique_ptr<ProtonProvider::Helper> ProtonProvider::leaveLocked(std::map<QString,std::unique_ptr<Helper>>::iterator found) {
 auto helper=std::move(found->second);waiting_->helpers.erase(found);
 reserveLocked(*helper);return helper;
}
bool ProtonProvider::awaitRetired(const QString& reference,const std::shared_ptr<std::atomic_bool>& cancelled,int boundMs) {
 const auto abandoned=[&]{return stopping_.load()||(cancelled&&cancelled->load());};
 QElapsedTimer waited;waited.start();
 std::unique_lock lock(retiringMutex_);
 ++awaitingAccounts_[reference];
 while(retiringAccounts_.count(reference)&&!abandoned()&&waited.elapsed()<boundMs)retired_.wait_for(lock,std::chrono::milliseconds(50));
 if(--awaitingAccounts_[reference]<=0)awaitingAccounts_.erase(reference);
 return !abandoned();
}
std::unique_ptr<ProtonProvider::Helper> ProtonProvider::keepLocked(const QString& reference,quint64& expiry) {
 expiry=0;
 const auto found=waiting_->helpers.find(reference);if(found==waiting_->helpers.end())return {};
 auto& helper=*found->second;
 // Clean: a session helper, running, that has said nothing since its last clean answer but answers
 // to warm-ups it owes (one re-warmed for an action that then ended unused).
 const bool clean=!stopping_.load()&&!waiting_->closed&&helper.lines&&!helper.slow&&helper.listen()==Helper::Heard::Quiet;
 if(!clean)return leaveLocked(found);
 // It is used next only after a warm-up written from now on (see reWarm).
 helper.passedOn=helper.kept=helper.keptOnce=helper.unchecked=true;
 helper.expires=bootMs()+keptHelperMs_.load();expiry=helper.serial=++serials;
 // The expiry's watch is counted before the waiting set's mutex is released: a provider closing
 // after this waits for it, and one that closed before is seen as closed above.
 {std::lock_guard lock(retiringMutex_);++retiring_;}
 return {};
}
void ProtonProvider::watch(const QString& reference,quint64 serial) {
 std::thread([this,waiting=waiting_,reference,serial]{
  std::unique_ptr<Helper> expired;
  {
   std::unique_lock lock(waiting->mutex);
   for(;;){
    // Taken, re-warmed or replaced meanwhile: another helper, or none, is not this expiry's business.
    const auto found=waiting->helpers.find(reference);
    if(stopping_.load()||waiting->closed||found==waiting->helpers.end()||found->second->serial!=serial||!found->second->kept)break;
    const auto left=found->second->expires-bootMs();
    if(left<=0){expired=leaveLocked(found);break;}
    // The steady clock this waits on stops while the machine sleeps: look at the boot clock every second.
    waiting->changed.wait_for(lock,std::chrono::milliseconds(std::min<qint64>(left,1000)));
   }
  }
  // Through retire: a helper is let finish what it is doing (one killed during a session refresh loses the account).
  retire(std::move(expired));
  std::lock_guard lock(retiringMutex_);--retiring_;retired_.notify_all();
 }).detach();
}
bool ProtonProvider::reWarm(Helper& helper,const Destination& destination,bool& late) {
 late=false;
 // One that has gone, or said anything but answers it owes, is written nothing: its next line
 // would be read as the warm-up's answer.
 if(helper.listen()!=Helper::Heard::Quiet)return false;
 // One that hasn't answered an earlier warm-up within its bound is late, and written nothing more.
 if(!helper.owed.empty()&&helper.owed.front()<=bootMs()){late=true;return false;}
 const auto warm=warmRequest(destination);
 // A line it couldn't take whole is never read: it ends at the end of its input.
 if(helper.process.write(warm,0)!=warm.size()){late=true;return false;}
 helper.owed.push_back(bootMs()+keptWarmMs_.load());helper.unchecked=false;
 return true;
}
std::unique_ptr<ProtonProvider::Helper> ProtonProvider::takeStandby(const QString& reference) {
 std::unique_ptr<Helper> helper;
 {
  std::lock_guard lock(waiting_->mutex);
  const auto found=waiting_->helpers.find(reference);if(found==waiting_->helpers.end())return {};
  // A kept helper whose time ran out while the machine slept is not used.
  if(found->second->kept&&bootMs()>=found->second->expires)helper=leaveLocked(found);
  else{helper=std::move(found->second);waiting_->helpers.erase(found);helper->kept=false;}
 }
 waiting_->changed.notify_all();
 if(helper->reserved){retire(std::move(helper));return {};}
 return helper;
}
std::shared_ptr<void> ProtonProvider::anticipate(const Destination& destination) {
 const auto reference=destination.credentialReference["reference"].toString();
 if(stopping_.load()||destination.credentialReference["mode"]!="keychain"||reference.isEmpty())return {};
 // Every operation registers that it will ask, for as long as it lives: a session's helper is
 // passed on when the session ends (see Session) while a registered operation may take it.
 // That includes the operation that starts a helper below, because another operation's
 // session may take that helper first, and this one then asks for it afterwards. It registers
 // before it looks, so a session that ends meanwhile still passes its helper on.
 {std::lock_guard lock(waiting_->mutex);++waiting_->asked[reference];}
 std::shared_ptr<void> registered(this,[this,waiting=waiting_,reference](void*){
  std::unique_ptr<Helper> unclean;quint64 expiry=0;
  {
   std::lock_guard lock(waiting->mutex);
   // A provider that has closed took its helpers already.
   if(waiting->closed)return;
   const auto asked=waiting->asked.find(reference);
   if(asked==waiting->asked.end()||--asked->second>0)return;
   waiting->asked.erase(asked);
   // Nobody is left to ask a helper that was passed on and not taken: it is kept for the next action.
   // A helper started ahead is not here any more: its own operation retired it before this.
   const auto found=waiting->helpers.find(reference);
   if(found!=waiting->helpers.end()&&found->second->passedOn&&!found->second->kept)unclean=keepLocked(reference,expiry);
  }
  retire(std::move(unclean));
  if(expiry)watch(reference,expiry);
 });
 bool waitingAlready=false;std::unique_ptr<Helper> ended,spoke;
 {
  std::lock_guard lock(waiting_->mutex);
  const auto found=waiting_->helpers.find(reference);
  if(found!=waiting_->helpers.end()){
   auto& helper=*found->second;waitingAlready=true;
   if(helper.kept){
    // A kept helper is re-warmed: its answer is its health check (a dead connection, an expired
    // token, a changed destination all show there) and overlaps the capture. An answer it gave an
    // earlier warm-up is read now if it is there, without waiting. One already re-warmed is written
    // nothing more. While an operation is registered its expiry waits.
    bool late=false;
    if(bootMs()>=helper.expires){ended=leaveLocked(found);waitingAlready=false;}
    else if(!reWarm(helper,destination,late)){if(late)ended=leaveLocked(found);else{spoke=std::move(found->second);waiting_->helpers.erase(found);}waitingAlready=false;}
    else{helper.kept=false;helper.serial=++serials;}
   }
  }
 }
 waiting_->changed.notify_all();
 // An expired or late helper ends gently, on a thread of its own: it holds the account until it has
 // gone, so nothing is started ahead. One that has ended, or said what it shouldn't, is killed, as
 // a held helper is; it holds the account no longer, and a helper is started ahead in its place.
 if(ended){retire(std::move(ended));return registered;}
 if(spoke){spoke->process.kill();spoke.reset();}
 if(waitingAlready)return registered;
 // Never waits: not for the account, and not for the runtime's hash if it is not known yet.
 Error refused;auto helper=start(reference,true,0,false,{},refused);
 if(!helper)return refused.code=="proton_account_busy"?registered:std::shared_ptr<void>{};
 const auto warm=warmRequest(destination);
 if(helper->process.write(warm,0)!=warm.size()){helper->process.kill();return {};}
 helper->owed.push_back(bootMs()+30000);const auto mine=helper->serial=++serials;
 {std::lock_guard lock(waiting_->mutex);waiting_->helpers[reference]=std::move(helper);}
 // The helper it started ends with the operation if nobody took it; then its registration ends.
 return std::shared_ptr<void>(this,[this,waiting=waiting_,reference,mine,registered](void*) mutable {
  std::unique_ptr<Helper> unused;
  {std::lock_guard lock(waiting->mutex);const auto found=waiting->helpers.find(reference);if(!waiting->closed&&found!=waiting->helpers.end()&&found->second->serial==mine)unused=leaveLocked(found);}
  retire(std::move(unused));
  registered.reset();
 });
}
QProcessEnvironment ProtonProvider::helperEnvironment(const QProcessEnvironment& host,const QString& dataDirectory) {
 // Bun reads its switches from BUN_* (BUN_OPTIONS, BUN_FEATURE_FLAG_*, BUN_BE_BUN, ...): one could turn on
 // its experimental HTTP/3 client or make the helper run as the Bun CLI (#2005). The helper needs none.
 auto env=host;for(const auto& key:env.keys())if(key.startsWith("BUN_")||key.startsWith("PROTON_DRIVE_")||key.startsWith("PUTGD_PROTON_"))env.remove(key);
 env.insert("PUTGD_PROTON_DATA_DIR",dataDirectory);
 return env;
}
QJsonObject ProtonProvider::defaults() {
 return {{"accountRootUid",""},{"folderUid",""},{"shareByDefault",true},{"linkExpirationDays",0},
  {"sharePasswordReference",QJsonValue::Null},{"requestTimeoutMs",120000}};
}
std::optional<int> ProtonProvider::retryRequestTimeout(const Destination& accepted,const QJsonObject& profile) const {
 if(profile["id"]!=accepted.profileId||profile["provider"]!=accepted.providerId||profile["credentials"].toObject()!=accepted.credentialReference)return {};
 const auto current=profile["settings"].toObject();if(validateSettings(current))return {};
 for(const auto& field:QStringList{"accountRootUid","folderUid"})if(current[field]!=accepted.settings[field])return {};
 return std::max(accepted.settings["requestTimeoutMs"].toInt(120000),current["requestTimeoutMs"].toInt(120000));
}
ProviderCapabilities ProtonProvider::capabilities(const Destination&) const {
 ProviderCapabilities caps;caps.conditionalCreate=true;caps.stat=true;caps.urls=true;caps.maximumNameBytes=255;caps.sharing=true;caps.privateUploads=true;
 // The pinned Drive SDK (0.22.2) streams 4 MiB encrypted blocks and sets no file
 // size limit of its own. Proton enforces plan limits server-side (error 200003,
 // MAX_FILE_SIZE_FOR_FREE_USER, reported as destination_file_too_large_for_plan),
 // so none is declared.
 caps.maximumObjectBytes=0;
 caps.encryptUnavailable=putgd::strings::storage::proton_provider::proton_drive_already_encrypts_files();
 caps.pageUnavailable=putgd::strings::storage::proton_provider::proton_drive_share_links_open();
 caps.deletionEffect=putgd::strings::storage::proton_provider::remote_file_deletion_isnt_available();return caps;
}
QString ProtonProvider::defaultPublicationMode(const Destination& destination) const {return destination.settings["shareByDefault"].toBool(true)?"share":"private";}
QString ProtonProvider::serializationKey(const Destination& d,const QJsonObject& ref,const QString& candidate) const {
 const auto root=ref["accountRootUid"].toString(d.settings["accountRootUid"].toString());
 const auto folder=ref["folderUid"].toString(d.settings["folderUid"].toString());
 const auto name=ref["name"].toString(candidate);
 return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(QJsonArray{root,folder,name}).toJson(QJsonDocument::Compact),QCryptographicHash::Sha256).toHex());
}
Error ProtonProvider::validateSettings(const QJsonObject& s) const {
 const auto expected=defaults().keys();auto required=s;required.remove("folderName");if(required.keys()!=expected)return {"config_invalid",putgd::strings::storage::proton_provider::proton_settings_have_missing_unsupported(),{}};
 const auto root=s["accountRootUid"].toString(),folder=s["folderUid"].toString();
 if(!s["accountRootUid"].isString()||!s["folderUid"].isString()||(!root.isEmpty()&&!nodeUid(root))||(!folder.isEmpty()&&!nodeUid(folder))||(root.isEmpty()&&!folder.isEmpty()))return {"config_invalid",putgd::strings::storage::proton_provider::proton_account_folder_identifiers_are(),{}};
 // The optional name is a display hint; storage identity remains the folder UID.
 const auto name=s["folderName"];
 static const QRegularExpression controlCharacter("[\\x00-\\x1f\\x7f]");
 if(!name.isUndefined()&&(!name.isString()||name.toString().isEmpty()||name.toString().toUtf8().size()>255||name.toString().contains(controlCharacter)||folder.isEmpty()))return {"config_invalid",putgd::strings::storage::proton_provider::proton_folder_display_name_is(),{}};
 const auto days=s["linkExpirationDays"].toDouble(-1),timeout=s["requestTimeoutMs"].toDouble(-1);
 if(!s["shareByDefault"].isBool()||days<0||days>365||days!=int(days)||timeout<1000||timeout>MaximumRequestTimeoutMs||timeout!=int(timeout))return {"config_invalid",putgd::strings::storage::proton_provider::invalid_proton_drive_sharing_timeout(),{}};
 const auto password=s["sharePasswordReference"];
 if(!password.isNull()&&(!password.isString()||password.toString().isEmpty()||password.toString().size()>256))return {"config_invalid",putgd::strings::storage::proton_provider::use_a_secret_store_reference(),{}};
 return {};
}
Error ProtonProvider::validateCredentials(const QJsonObject& reference) const {
 if(reference["mode"]!="keychain"||!reference["reference"].isString()||reference["reference"].toString().isEmpty())
  return {"config_invalid",putgd::strings::storage::proton_provider::proton_a_keychain_account_reference(),{}};
 return {};
}
QJsonObject ProtonProvider::diagnostics() const {
 int kept=0;
 {std::lock_guard lock(waiting_->mutex);for(const auto& entry:waiting_->helpers)if(entry.second->kept)++kept;}
 // keptHelpers: signed-in helpers waiting for the next action (see KeptHelperMs), each a running process.
 return {{"activeHelpers",active_.load()},{"keptHelpers",kept},{"protocolVersion",1}};
}
// A helper that found no session in the keychain says `session_unread` and changes nothing:
// the desktop's secret service now and then answers a new process with nothing, or refuses
// it, for an entry that is there, and goes on doing so for as long as that process lives
// (#1418). The request is made once more, by a new helper that is told so and believes what
// it finds: an account that really is not connected answers as before, one helper later.
QJsonObject ProtonProvider::call(const QString& method,const Destination& destination,QJsonObject params,Error& error,std::shared_ptr<std::atomic_bool> cancelled,SetupEvent event,bool* outcomeUncertain,std::function<void(const UploadProgress&)> progress) {
 auto result=callOnce(method,destination,params,error,cancelled,event,outcomeUncertain,progress);
 if(error.code=="session_unread"){
  error={};params["sessionRetry"]=true;
  result=callOnce(method,destination,params,error,cancelled,event,outcomeUncertain,progress);
 }
 // checkName, stat, reconcile and share answer ok with the failure in result.error; the
 // status they report stays as it is.
 auto nested=result.value("error").toObject();
 const bool nestedAuth=nested.value("code")=="authentication_required";
 // A locked keyring hides its entries from a search (oo7-daemon, the Secret Service of Fedora 45,
 // answers no match at all, and an autologin leaves its login keyring locked), so the helper finds
 // no session and says authentication_required for an account that is still connected. Asking the
 // user to reconnect would save a second session beside the hidden one; unlocking the keychain
 // brings the first one back.
 // A cancelled request returns as it is, without waiting on the keychain.
 const bool wasCancelled=cancelled&&cancelled->load();
 if((error.code=="authentication_required"||nestedAuth)&&!wasCancelled&&defaultKeyringLocked()){
  const Error locked{"keychain_unavailable",putgd::strings::storage::proton_provider::keychain_locked(),{{"locked",true}}};
  if(error.code=="authentication_required")error=locked;
  if(nestedAuth)result["error"]=locked.toJson();
 }
 return result;
}
QJsonObject ProtonProvider::callOnce(const QString& method,const Destination& destination,QJsonObject params,Error& error,std::shared_ptr<std::atomic_bool> cancelled,SetupEvent event,bool* outcomeUncertain,std::function<void(const UploadProgress&)> progress) {
 if(outcomeUncertain)*outcomeUncertain=false;
 if(stopping_.load()){error={"operation_cancelled",putgd::strings::storage::common::put_gd_is_closing_so(),{}};return {};}
 const auto reference=destination.credentialReference;
 if(reference["mode"]!="keychain"||reference["reference"].toString().isEmpty()){error={"proton_credentials_invalid",putgd::strings::storage::proton_provider::proton_drive_a_keychain_account(),{}};return {};}
 // An open session's helper answers this request too, if it is still running. A helper
 // started ahead or kept (see anticipate) is used next. Any other request starts its own.
 const bool carried=QStringList{"checkName","upload","stat","reconcile","share"}.contains(method);
 const auto held=carried?session(reference["reference"].toString()):nullptr;
 std::unique_ptr<Helper> single;
 // A held helper that ended, or said anything since its last answer, is not asked again.
 if(held&&held->helper){
  auto& waiting=held->helper->process;
  if(waiting.waitForReadable(0)||!waiting.outputOpen()||!waiting.running()){
   if(waiting.running()){waiting.kill();waiting.waitForFinished(5000);}
   held->helper.reset();
  }
 }
 QElapsedTimer elapsed;elapsed.start();
 const int timeout=method=="connect"?600000:params["requestTimeoutMs"].toInt(destination.settings["requestTimeoutMs"].toInt(120000));
 if(!held||!held->helper){
  const auto account=reference["reference"].toString();
  const auto abandoned=[&]{return stopping_.load()||(cancelled&&cancelled->load());};
  // This provider's waiting helper for the account, if one is there and fit to be asked.
  const auto takeWaiting=[&]()->std::unique_ptr<Helper>{
   auto ready=takeStandby(account);
   if(ready&&!carried){
    // Account setup takes the account for itself, once the waiting helper has ended.
    ready->finish([&](qint64){return abandoned();});ready.reset();
   }else if(ready){
    // A waiting helper answers every warm-up it owes before our request, each within its bound
    // counted from when it was written (30 s for a helper started ahead, KeptWarmMs for a kept one);
    // an answer already there is taken at once. A kept helper that no warm-up was written to since it
    // was kept (its action was cancelled, or this request has no session or comes without an action)
    // is written one now. One that is late, refused or unclear is not used, and the request starts
    // its own. One a session passed on, and not kept since, owes nothing and has nothing to say.
    enum class Fit{Clean,Late,Unfit,Abandoned};
    const auto fit=[&](Helper& waiting){
     bool late=false;
     if(waiting.unchecked&&!reWarm(waiting,destination,late))return late?Fit::Late:Fit::Unfit;
     const qint64 limit=bootMs()+timeout;
     for(;;){
      if(waiting.listen()!=Helper::Heard::Quiet)return Fit::Unfit;
      if(waiting.owed.empty())return Fit::Clean;
      const auto left=std::min(waiting.owed.front(),limit)-bootMs();
      if(left<=0)return Fit::Late;
      if(abandoned())return Fit::Abandoned;
      waiting.process.waitForReadable(int(std::min<qint64>(left,100)));
     }
    };
    const auto verdict=fit(*ready);
    // A kept helper's late warm-up is the one most likely to be refreshing an expired session (it
    // waited up to KeptHelperMs since its last request), and one killed then loses the account. It
    // is closed and ends by itself as soon as that request is done; it is killed only KeptGraceMs
    // later (see retire), and the request's own helper starts only once it has gone. A helper started
    // fresh that is late, one that said what it shouldn't, and a cancelled wait end it at once.
    if(verdict==Fit::Late&&ready->keptOnce)retire(std::move(ready));
    else if(verdict!=Fit::Clean){ready->process.kill();ready->process.waitForFinished(5000);ready.reset();}
   }
   return ready;
  };
  auto ready=takeWaiting();
  // One of this provider's own helpers for the account may still be ending (its time ran out, its
  // warm-up was late, it was slow, nobody used it): the request waits for it, hurrying it, instead of
  // finding the account busy. The wait outlasts that hurry even under a short request deadline.
  // While it waits, or waits for the account lock, an action invoked meanwhile (anticipate, which
  // never waits) may start a helper ahead and publish it as waiting: the request looks for one again
  // after its wait, and again when the lock is busy, and takes it as it takes any waiting helper. If
  // none is there after a busy lock, the holder may have been one of this provider's helpers that has
  // been retired since: it waits for those once more and makes one more start, and only a second busy
  // lock is reported (another process holds the account). At most two starts, each wait given up on
  // cancel or stop.
  // Two helpers of one account are never alive at once on any of these paths: a helper process is
  // only spawned by start(), after it has taken the account's lock file, and a Helper releases that
  // lock only once its process has ended (~Helper ends it before the lock member goes). Taking a
  // waiting helper moves one that already holds the lock; it starts nothing.
  for(int attempt=0;!ready&&attempt<2;++attempt){
   if(!awaitRetired(account,cancelled,std::max(timeout,keptGraceMs_.load()+5000))){error={"operation_cancelled",putgd::strings::storage::proton_provider::cancelled_before_the_request_was(),{}};return {};}
   if(acquireHook_)acquireHook_("awaited");
   if((ready=takeWaiting())){error={};break;}
   if(acquireHook_)acquireHook_("starting");
   error={};ready=start(account,held!=nullptr,2000,true,cancelled,error);
   if(ready||error.code!="proton_account_busy")break;
   if((ready=takeWaiting()))error={};
  }
  if(!ready){
   if(abandoned()&&error.code=="proton_account_busy")error={"operation_cancelled",putgd::strings::storage::proton_provider::cancelled_before_the_request_was(),{}};
   return {};
  }
  (held?held->helper:single)=std::move(ready);
 }
 if(stopping_.load()||(cancelled&&cancelled->load())){error={"operation_cancelled",putgd::strings::storage::proton_provider::cancelled_before_the_request_was(),{}};return {};}
 auto& helper=*(held?held->helper:single);auto& process=helper.process;
 // A helper is asked again only after a clean answer; anything else ends it.
 const auto end=[&]{if(held)held->helper.reset();};
 params["schemaVersion"]=1;params["method"]=method;params["destination"]=destination.toJson();
 ++active_;struct Release{std::atomic_int& count;~Release(){--count;}} release{active_};
 auto bytes=QJsonDocument(params).toJson(QJsonDocument::Compact);bytes.append('\n');
 elapsed.restart(); // The request's deadline runs from its dispatch.
 if(bytes.size()>128*1024){process.kill();process.waitForFinished(5000);end();error={"proton_protocol",putgd::strings::storage::proton_provider::the_request_to_the_proton(),{}};return {};}
 // Once any request bytes are handed to the helper, a lost or malformed
 // completion cannot establish whether a remote mutation ran.
 const auto delivered=process.write(bytes);if(outcomeUncertain)*outcomeUncertain=delivered>0;
 if(delivered!=bytes.size()){process.kill();process.waitForFinished(5000);end();error={"proton_result_unknown",putgd::strings::storage::proton_provider::couldnt_send_the_request_to(),{}};return {};}
 if(!helper.lines)process.closeInput();
 bytes.fill('\0');bytes.clear();
 QByteArray pending;QJsonObject final;bool gotResult=false,gotAuth=false;ProtonOutputBudget outputBudget;
 const bool isUpload=method=="upload";
 const int stallLimit=isUpload?std::max(timeout,uploadStallFloorMs_.load()):timeout;
 const int finalizeLimit=isUpload?std::max(timeout,uploadFinalizeFloorMs_.load()):timeout;
 qint64 maxBytes=0,windowStart=0;
 int activeLimit=stallLimit;
 bool finalizing=false;
 const auto consume=[&]{
  // The first violation decides the outcome; output left after a kill is not parsed.
  if(error)return;
  auto chunk=process.read(ProtonOutputBudget::MaximumBurstBytes+1);pending+=chunk;
  if(pending.size()>ProtonOutputBudget::MaximumBurstBytes||!outputBudget.consume(chunk.size(),elapsed.elapsed())){error={"proton_protocol",putgd::strings::storage::proton_provider::the_proton_helper_sent_too(),{}};return;}
  while(pending.contains('\n')){
   const auto line=pending.left(pending.indexOf('\n'));pending.remove(0,line.size()+1);QJsonParseError parse;const auto doc=QJsonDocument::fromJson(line,&parse);
   if(parse.error!=QJsonParseError::NoError||!doc.isObject()){error={"proton_protocol",putgd::strings::storage::proton_provider::the_proton_helper_returned_an(),{}};return;}
   const auto value=doc.object();
   if(value["event"]=="auth"){
    if(method!="connect"||!event||gotAuth||gotResult||value.size()!=2||!value["url"].isString()){error={"proton_protocol",putgd::strings::storage::proton_provider::the_proton_helper_sent_an(),{}};return;}
    gotAuth=true;event(value);
   }else if(value["event"]=="progress"){
    auto fields=value;fields.remove("event");const auto report=UploadProgress::fromJson(fields);
    if(method!="upload"||gotResult||!report){error={"proton_protocol",putgd::strings::storage::proton_provider::the_proton_helper_sent_invalid(),{}};return;}
    if(isUpload&&!finalizing){
     if(report->phase=="finalizing"){
      finalizing=true;
      if(report->bytesTransferred&&*report->bytesTransferred>maxBytes)maxBytes=*report->bytesTransferred;
      windowStart=elapsed.elapsed();activeLimit=finalizeLimit;
     }else if(report->bytesTransferred&&*report->bytesTransferred>maxBytes){
      maxBytes=*report->bytesTransferred;windowStart=elapsed.elapsed();
     }
    }
    if(progress)progress(*report);
   }else if(gotResult||!value["ok"].isBool()||value.size()!=2||(value["ok"].toBool()?!value["result"].isObject():!value["error"].isObject())){error={"proton_protocol",putgd::strings::storage::proton_provider::invalid_final_reply(),{}};return;}
   else{final=value;gotResult=true;}
  }
 };
 // What an unconfirmed request may have changed (#2028): an upload may have stored the file,
 // a share change may have changed the link, and the other requests change nothing in Proton Drive.
 const bool sharing=method=="share"&&params["options"].toObject()["action"].toString()!="inspect";
 // What may have changed already, said after the event that left the result unconfirmed: one
 // whole sentence per event and effect.
 enum class Effect { File, ShareLink, Folder, Password, None };
 const Effect effect=method=="upload"?Effect::File:sharing?Effect::ShareLink:method=="createFolder"?Effect::Folder:method=="storeSharePassword"?Effect::Password:Effect::None;
 // The same words whether put.gd's clock or the helper's ran out.
 const auto deadlineMessage=[&](int limitMs,bool inFinalizing)->QString{
  const auto seconds=QStringLiteral("%1").arg(limitMs/1000.0);
  switch(effect){
  case Effect::File:return inFinalizing?putgd::strings::storage::proton_provider::deadline_file_finalizing(seconds)
                                       :putgd::strings::storage::proton_provider::deadline_file(seconds);
  case Effect::ShareLink:return putgd::strings::storage::proton_provider::deadline_share_link(seconds);
  case Effect::Folder:return putgd::strings::storage::proton_provider::deadline_folder(seconds);
  case Effect::Password:return putgd::strings::storage::proton_provider::deadline_password(seconds);
  case Effect::None:break;
  }
  return method=="connect"?putgd::strings::storage::proton_provider::deadline_connect(seconds)
                          :putgd::strings::storage::proton_provider::deadline_other(seconds);
 };
 const auto deadlineText=[&](const QJsonObject& details){
  const bool inFinalizing=isUpload&&(finalizing||details.value("phase").toString()=="finalizing");
  return deadlineMessage(inFinalizing?finalizeLimit:activeLimit,inFinalizing);
 };
 const auto cancelledMessage=[&]()->QString{
  switch(effect){
  case Effect::File:return putgd::strings::storage::proton_provider::cancelled_file();
  case Effect::ShareLink:return putgd::strings::storage::proton_provider::cancelled_share_link();
  case Effect::Folder:return putgd::strings::storage::proton_provider::cancelled_folder();
  case Effect::Password:return putgd::strings::storage::proton_provider::cancelled_password();
  case Effect::None:break;
  }
  return putgd::strings::storage::proton_provider::cancelled_other();
 };
 const auto exitedMessage=[&]()->QString{
  switch(effect){
  case Effect::File:return putgd::strings::storage::proton_provider::exited_file();
  case Effect::ShareLink:return putgd::strings::storage::proton_provider::exited_share_link();
  case Effect::Folder:return putgd::strings::storage::proton_provider::exited_folder();
  case Effect::Password:return putgd::strings::storage::proton_provider::exited_password();
  case Effect::None:break;
  }
  return putgd::strings::storage::proton_provider::exited_other();
 };
 while(process.running()){
  process.waitForReadable(100);consume();if(error){process.kill();break;}
  // A helper that answers in turn has answered, and waits for its next request.
  if(helper.lines&&gotResult)break;
  if(stopping_.load()||(cancelled&&cancelled->load())){error={"proton_result_unknown",cancelledMessage(),{{"reason",stopping_.load()?"shutdown":"cancelled"}}};process.kill();break;}
  if(elapsed.elapsed()-windowStart>activeLimit){QJsonObject details{{"reason","deadline"},{"timeoutMs",activeLimit},{"method",method}};if(finalizing)details["phase"]="finalizing";error={"proton_request_timeout",deadlineMessage(activeLimit,finalizing),details};process.kill();break;}
 }
 const bool waiting=helper.lines&&!error&&gotResult&&process.running();
 // A name check, link request, stat or reconcile that took longer than KeptSlowMs from its write to
 // its answer marks the helper slow: its connection's backend may lag, and a new helper, on a newly
 // chosen connection, may well be faster for the next action. An upload's time is the file's size and
 // the uplink's, and a helper's first answer includes its start and sign-in: neither counts.
 if(gotResult&&helper.answered&&elapsed.elapsed()>keptSlowMs_.load()&&QStringList{"checkName","share","stat","reconcile"}.contains(method))helper.slow=true;
 if(gotResult)helper.answered=true;
 if(!waiting){process.waitForFinished(5000);consume();}
 if(!pending.trimmed().isEmpty()&&!error)error={"proton_protocol",putgd::strings::storage::proton_provider::incomplete_reply(),{}};
 pending.fill('\0');pending.clear();
 if(error){if(process.running()){process.kill();process.waitForFinished(5000);}end();return {};}
 if(!gotResult||(!waiting&&!process.exitedCleanly())){end();error={"proton_result_unknown",exitedMessage(),{}};return {};}
 if(!final["ok"].toBool()||!final["result"].toObject()["error"].toObject().isEmpty())end();
 if(!final["ok"].toBool()){
  error=parseError(final["error"].toObject());if(!error)error={"proton_failed",putgd::strings::storage::proton_provider::proton_drive_request_failed(),{}};
  if(error.code=="proton_request_timeout")error.message=deadlineText(error.details);
  // Only protocol-defined pre-mutation failures prove no remote side effect.
  if(outcomeUncertain&&QStringList{"invalid_request","authentication_required","session_unread","account_changed","artifact_changed","keychain_unavailable","invalid_destination","invalid_receipt","keychain_required","unsupported_request","unsupported_condition","unsupported_safe_removal","unsafe_data_directory","destination_unavailable"}.contains(error.code))*outcomeUncertain=false;
  return {};
 }
 // An upload or share the helper stopped at its own deadline reports it inside the result.
 auto result=final["result"].toObject();
 if(auto nested=result.value("error").toObject();nested.value("code")=="request_timeout"){nested["message"]=deadlineText(nested.value("details").toObject());result["error"]=nested;}
 return result;
}
void ProtonProvider::checkName(const Destination& d,const QString& name,std::function<void(NameCheck)> reply,std::shared_ptr<std::atomic_bool> cancellation){Error e;auto r=call("checkName",d,{{"candidate",name}},e,cancellation);reply({e?"inconclusive":r["status"].toString("inconclusive"),r["objectReference"].toObject(),r["concurrencyToken"].toString(),e?e:parseError(r["error"].toObject())});}
void ProtonProvider::upload(const UploadRequest& req,std::function<void(UploadResult)> reply){
 if(req.condition!="absent"){reply({"failed",{}, {"unsupported_capability",putgd::strings::storage::common::replace_unsupported(putgd::strings::storage::brand::proton_drive()),{}}});return;}
 QJsonObject params{{"requestTimeoutMs",req.requestTimeoutMs?QJsonValue(*req.requestTimeoutMs):QJsonValue(req.destination.settings["requestTimeoutMs"])},{"artifact",req.artifact.toJson()},{"candidate",req.candidate},{"publicationId",req.publicationId},{"condition",req.condition},{"objectReference",req.objectReference},{"concurrencyToken",req.concurrencyToken}};
 if(req.linkFollows)params["linkFollows"]=true;
 const auto account=req.destination.credentialReference["reference"].toString();
 {std::lock_guard lock(transferHostsMutex_);const auto known=transferHosts_.value(account);if(!known.isEmpty())params["transferHostHint"]=known;}
 Error e;bool uncertain=false;auto r=call("upload",req.destination,params,e,req.cancellation,{},&uncertain,req.progress);
 // Only a Proton storage host is remembered, whatever the answer names.
 if(const auto used=r["transferHost"].toString();!e&&storageHost(used)){std::lock_guard lock(transferHostsMutex_);transferHosts_.insert(account,used);}
 auto error=e?e:parseError(r["error"].toObject());
 // The plan's per-file limit is Proton's own (#147): name the file's size beside it.
 if(error.code=="destination_file_too_large_for_plan"){
  error.message=putgd::strings::storage::proton_provider::file_too_large_for_plan(ByteSize::localized(req.artifact.bytes,1,QLocale::c()));
  error.details["bytes"]=double(req.artifact.bytes);
 }
 reply({e?(uncertain?"unknown":"failed"):r["status"].toString("unknown"),StorageReceipt::fromJson(r["receipt"].toObject()),error});
}
void ProtonProvider::stat(const StorageReceipt& receipt,std::function<void(StatResult)> reply){Error e;auto r=call("stat",receipt.destination,{{"receipt",receipt.toJson()}},e);reply({e?"unknown":r["status"].toString("unknown"),StorageReceipt::fromJson(r["receipt"].toObject()),e?e:parseError(r["error"].toObject())});}
void ProtonProvider::reconcile(const UploadRequest& req,std::function<void(StatResult)> reply){Error e;auto r=call("reconcile",req.destination,{{"requestTimeoutMs",req.requestTimeoutMs?QJsonValue(*req.requestTimeoutMs):QJsonValue(req.destination.settings["requestTimeoutMs"])},{"artifact",req.artifact.toJson()},{"candidate",req.candidate},{"publicationId",req.publicationId},{"objectReference",req.objectReference}},e,req.cancellation);reply({e?"unknown":r["status"].toString("unknown"),StorageReceipt::fromJson(r["receipt"].toObject()),e?e:parseError(r["error"].toObject())});}
void ProtonProvider::remove(const DeleteRequest&,DurableCheckpoint,std::function<void(DeleteResult)> reply){reply({"unsupported_safe_removal",{}, {"unsupported_capability",putgd::strings::storage::proton_provider::put_gd_cant_safely_a(),{}}});}
void ProtonProvider::share(const ShareRequest& req,DurableCheckpoint checkpoint,std::function<void(ShareResult)> reply){
 const QJsonObject progress{{"schemaVersion",1},{"phase",req.action=="inspect"?"inspect":"intent"},{"operationId",req.id},{"action",req.action}};
 if(req.action!="inspect"){
  auto promise=std::make_shared<std::promise<Error>>();auto future=promise->get_future();checkpoint(progress,[promise](Error e){promise->set_value(e);});
  if(auto e=future.get()){reply({"failed",req.receipt,req.progress,e});return;}
 }
 auto options=req.options;options["action"]=req.action;Error e;bool uncertain=false;auto r=call("share",req.receipt.destination,{{"receipt",req.receipt.toJson()},{"options",options}},e,req.cancellation,{},&uncertain);
 auto receipt=r.contains("receipt")?StorageReceipt::fromJson(r["receipt"].toObject()):req.receipt;
 if(e)receipt.directUrl.clear();
 ShareResult result{e?(uncertain?"unknown":"failed"):r["status"].toString("unknown"),receipt,r["progress"].toObject(),e?e:parseError(r["error"].toObject())};
 const auto expires=QDateTime::fromString(r.value("expiresAt").toString(),Qt::ISODateWithMs);
 if(!e&&expires.isValid())result.expiresAt=expires.toUTC().toString(Qt::ISODateWithMs);
 reply(result);
}
QJsonObject ProtonProvider::setup(const QString& method,const Destination& d,const QJsonObject& input,Error& e,SetupEvent event){
 if(method=="forgetCredentials"){
  // #3151: for a destination about to be removed. A locked keychain says so in the credential store's words, and
  // before the helper starts: it can't see the login there, but could still delete the link password.
  const Error locked{"credential_access_denied",putgd::strings::storage::proton_provider::keychain_locked(),{{"locked",true}}};
  if(defaultKeyringLocked()){e=locked;return {};}
  auto out=call(method,d,{{"options",input},{"requestTimeoutMs",120000}},e);
  if(e.code=="keychain_unavailable"&&(e.details["locked"].toBool()||defaultKeyringLocked()))e=locked;
  else if(e.code=="authentication_required"){e={};return {{"deleted",false}};}     // nothing was saved
  return out;
 }
 if(method!="testDestination")return call(method,d,{{"options",input}},e,{},std::move(event));
 const auto root=d.settings["accountRootUid"].toString(),folder=d.settings["folderUid"].toString();
 if(root.isEmpty()||folder.isEmpty()){
  e={"proton_setup_required",putgd::strings::storage::proton_provider::connect_your_proton_account_select(),{}};return {};
 }
 const auto account=call("inspectAccount",d,{{"options",input}},e,{},std::move(event));
 if(e)return {};
 if(account["accountRootUid"]!=root){e={"proton_account_changed",putgd::strings::storage::proton_provider::the_in_proton_account_no(),{}};return {};}
 bool found=folder==root;
 for(const auto& value:account["folders"].toArray())if(value.toObject()["uid"]==folder)found=true;
 if(!found){e={"proton_folder_unavailable",putgd::strings::storage::proton_provider::the_selected_upload_folder_is(),{}};return {};}
 return {{"testScope","account-folder"}};
}
}
