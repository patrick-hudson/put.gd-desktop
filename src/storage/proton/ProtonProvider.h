#pragma once
#include "core/StorageProvider.h"
#include <QHash>
#include <QProcessEnvironment>
#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
namespace putgd {
class ProtonProvider final : public StorageProvider {
public:
 bool reportsUploadProgress() const override {return true;}
 using SetupEvent=std::function<void(const QJsonObject&)>;
 static constexpr int MaximumRequestTimeoutMs=86400000;
 // An upload counts its stall limit from the last strictly increasing byte count, and switches once
 // to the finalize limit when the helper reports finalizing (the SDK's revision commit request).
 // Both have a 5-minute floor: the pinned SDK uploads up to 5 4-MiB blocks concurrently and reports
 // whole blocks, so a 1 Mbit/s uplink can take ~170 s before a block finishes, and commit plus
 // verification retries can take ~184 s.
 static constexpr int UploadStallFloorMs=300000,UploadFinalizeFloorMs=300000;
 // A session's helper nobody is registered to take is kept this long (boot clock, so time asleep
 // counts) for the next action. Every use of a kept helper follows a warm-up written to it after it
 // was kept, answered within KeptWarmMs of being written. A kept helper that is late, or one of this
 // provider's helpers ending while a request waits for its account, is given KeptGraceMs after its
 // input closes to end by itself before it is killed. A helper that took longer than KeptSlowMs to
 // answer a name check, link request, stat or reconcile is neither kept nor passed on (see Session).
 static constexpr int KeptHelperMs=90000,KeptWarmMs=2500,KeptGraceMs=3000,KeptSlowMs=2500;
 static QJsonObject defaults();
 std::optional<int> retryRequestTimeout(const Destination&,const QJsonObject&) const override;
 ProtonProvider();
 ~ProtonProvider() override;
 void shutdown();
 // Tests shorten the keep, re-warm, grace and slow-answer times instead of waiting them out.
 void setKeepTimesForTesting(int keptMs,int warmMs,int graceMs=KeptGraceMs,int slowMs=KeptSlowMs){keptHelperMs_=keptMs;keptWarmMs_=warmMs;keptGraceMs_=graceMs;keptSlowMs_=slowMs;}
 // Tests shorten the upload stall and finalize floors instead of waiting five minutes.
 void setUploadTimeoutsForTesting(int stallFloorMs,int finalizeFloorMs){uploadStallFloorMs_=stallFloorMs;uploadFinalizeFloorMs_=finalizeFloorMs;}
 // Tests run `hook` on a request's thread while it gets a helper: "awaited" when its wait for this
 // provider's retiring helpers has ended, "starting" just before it starts one. Set it while no request runs.
 void setAcquireHookForTesting(std::function<void(const char*)> hook){acquireHook_=std::move(hook);}
 // Checks the bundled runtime's hash on a thread of its own, ahead of the first request,
 // which otherwise waits most of a second for it. Later calls do nothing.
 void prepare();
 ProviderCapabilities capabilities(const Destination&) const override;
 QString defaultPublicationMode(const Destination&) const override;
 std::shared_ptr<void> openSession(const Destination&) override;
 std::shared_ptr<void> anticipate(const Destination&) override;
 QString serializationKey(const Destination&,const QJsonObject&,const QString&) const override;
 Error validateSettings(const QJsonObject&) const override;
 Error validateCredentials(const QJsonObject&) const override;
 QJsonObject diagnostics() const override;
 void checkName(const Destination&,const QString&,std::function<void(NameCheck)>, std::shared_ptr<std::atomic_bool> cancellation = {}) override;
 void upload(const UploadRequest&,std::function<void(UploadResult)>) override;
 void stat(const StorageReceipt&,std::function<void(StatResult)>) override;
 void reconcile(const UploadRequest&,std::function<void(StatResult)>) override;
 void remove(const DeleteRequest&,DurableCheckpoint,std::function<void(DeleteResult)>) override;
 void share(const ShareRequest&,DurableCheckpoint,std::function<void(ShareResult)>) override;
 // The helper's environment: the host's, as AppRun found it (#518). The helper is a self-contained
 // Bun program that loads the host libsecret; an AppImage's library path would bind that to the
 // image's older GLib. Caller-set Proton variables and Bun switches (BUN_*) never reach it.
 static QProcessEnvironment helperEnvironment(const QProcessEnvironment& host,const QString& dataDirectory);
 // Explicit account actions run on the application worker, never during validation.
 QJsonObject setup(const QString&,const Destination&,const QJsonObject&,Error&,SetupEvent={});
private:
 struct Helper;
 // One account's helper, kept between the requests its owning thread makes.
 struct Session;
 std::shared_ptr<Session> session(const QString& reference) const;
 std::unique_ptr<Helper> start(const QString& reference,bool lines,int lockWaitMs,bool mayHash,const std::shared_ptr<std::atomic_bool>& cancelled,Error&);
 std::unique_ptr<Helper> takeStandby(const QString& reference);
 // Ends a helper nobody will ask again on a thread of its own, counted as retiring for its account
 // until it has gone. `killNow` is for one that has said something it shouldn't.
 void retire(std::unique_ptr<Helper>,bool killNow=false);
 // Takes a helper out of the waiting set to be retired (waiting mutex held): it counts as retiring
 // for its account from this moment, so a request never finds the account held by nothing it can see.
 std::unique_ptr<Helper> leaveLocked(std::map<QString,std::unique_ptr<Helper>>::iterator);
 // Counts a helper about to be retired as retiring for its account (waiting mutex held), as leaveLocked does.
 void reserveLocked(Helper&);
 // Waits until none of this provider's helpers for the account is retiring, hurrying them meanwhile
 // (see KeptGraceMs). False when the wait was abandoned.
 bool awaitRetired(const QString& reference,const std::shared_ptr<std::atomic_bool>& cancelled,int boundMs);
 // With the waiting helpers' mutex held, once no operation is registered for the account: its
 // clean waiting helper is kept (the serial its expiry watches is returned, the watch already
 // counted in retiring_); any other is handed back to be retired.
 std::unique_ptr<Helper> keepLocked(const QString& reference,quint64& expiry);
 // Retires a kept helper when its time is up, unless it was taken, re-warmed or the provider stops
 // first. keepLocked counted it in retiring_ already.
 void watch(const QString& reference,quint64 serial);
 // Writes a kept helper a warm-up, its health check, after reading what it has said: only answers
 // to warm-ups it owes. False when it is not fit to be written to; `late` then says it is only slow.
 bool reWarm(Helper&,const Destination&,bool& late);
 // Helpers that wait for a request, until a request takes one. Sessions share it, to pass
 // their helper on when they end.
 struct Waiting;
 std::shared_ptr<Waiting> waiting_;
 // Retiring helpers and expiry watches, and by account the helpers retiring and the requests waiting
 // for them. The only lock order is the waiting set's mutex, then this one.
 std::mutex retiringMutex_;std::condition_variable retired_;int retiring_=0;std::map<QString,int> retiringAccounts_,awaitingAccounts_;
 // The storage host each account's last block upload went to, by keychain reference. It is
 // named in the next upload so the helper can open that connection early; never stored.
 std::mutex transferHostsMutex_;QHash<QString,QString> transferHosts_;
 QJsonObject call(const QString&,const Destination&,QJsonObject,Error&,
                 std::shared_ptr<std::atomic_bool> = {},SetupEvent={},bool* outcomeUncertain=nullptr,
                 std::function<void(const UploadProgress&)> progress={});
 // One helper's answer to one request; `call` asks a second helper when the first could not read its session.
 QJsonObject callOnce(const QString&,const Destination&,QJsonObject,Error&,
                 std::shared_ptr<std::atomic_bool>,SetupEvent,bool* outcomeUncertain,
                 std::function<void(const UploadProgress&)> progress);
 std::atomic_int active_{0};std::atomic_bool stopping_{false},prepared_{false};std::thread verifier_;
 std::atomic_int keptHelperMs_{KeptHelperMs},keptWarmMs_{KeptWarmMs},keptGraceMs_{KeptGraceMs},keptSlowMs_{KeptSlowMs};
 std::atomic_int uploadStallFloorMs_{UploadStallFloorMs},uploadFinalizeFloorMs_{UploadFinalizeFloorMs};
 std::function<void(const char*)> acquireHook_;
};
}
