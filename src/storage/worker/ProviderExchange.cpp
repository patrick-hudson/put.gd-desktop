#include "core/Recovery.h"
#include "ProviderExchange.h"
#include "HelperProcess.h"
#include "core/BuildInfo.h"
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QProcess>
#include <QProcessEnvironment>
#include <QUuid>
#include <cerrno>
#include <cstring>
#include <deque>
#include <future>
#include <map>
#include <mutex>
#include <vector>
#include "putgd/strings/storage.h"
namespace putgd::worker {
StartFailure classifyStartFailure(const QString& program, const QString& reason) {
    // A directory or a missing file is not a helper: only a regular executable file is.
    const QFileInfo file(program);
    if (!file.isFile() || !file.isExecutable()) return StartFailure::Installation;
    // Shortages that pass: descriptors (EMFILE, ENFILE), memory (ENOMEM), processes or
    // threads (EAGAIN), and a program file that is being written just then (ETXTBSY).
    for (const int code : {EMFILE, ENFILE, ENOMEM, EAGAIN, ETXTBSY})
        if (reason.contains(QString::fromLocal8Bit(std::strerror(code)), Qt::CaseInsensitive)) return StartFailure::Temporary;
    return StartFailure::Unclear;
}
QString startFailureMessage(StartFailure failure, const QString& installationMessage, StartSubject subject) {
    // Qt's own text stays in the error details: for an existing helper it can name the
    // wrong cause ("No such file or directory" when Qt ran out of descriptors).
    if (failure == StartFailure::Installation) return installationMessage;
    const bool s3 = subject == StartSubject::S3Support;
    if (failure == StartFailure::Temporary)
        return s3 ? putgd::strings::storage::exchange::start_s3_temporary()
                  : putgd::strings::storage::exchange::start_helper_temporary();
    return s3 ? putgd::strings::storage::exchange::start_s3_unclear()
              : putgd::strings::storage::exchange::start_helper_unclear();
}
QString unconfirmedMessage(Unconfirmed how, const QString& helper, const QString& method, bool mutation, Place place,
                           const QString& service, const QString& upload) {
    if (method == "upload") return upload;
    const bool remove = method == "remove";
    if (!remove && !mutation) {
        switch (how) {
        case Unconfirmed::Stalled: return putgd::strings::storage::exchange::stalled_retry(helper);
        case Unconfirmed::Exited: return putgd::strings::storage::exchange::exited_retry(helper);
        case Unconfirmed::Quit: return putgd::strings::storage::exchange::quit_retry(helper);
        }
    }
    switch (how) {
    case Unconfirmed::Stalled:
        switch (place) {
        case Place::Bucket:
            return remove ? putgd::strings::storage::exchange::stalled_remove_bucket(helper)
                          : putgd::strings::storage::exchange::stalled_change_bucket(helper);
        case Place::Server:
            return remove ? putgd::strings::storage::exchange::stalled_remove_server(helper)
                          : putgd::strings::storage::exchange::stalled_change_server(helper);
        case Place::Service:
            return remove ? putgd::strings::storage::exchange::stalled_remove_service(helper, service)
                          : putgd::strings::storage::exchange::stalled_change_service(helper, service);
        }
        break;
    case Unconfirmed::Exited:
        switch (place) {
        case Place::Bucket:
            return remove ? putgd::strings::storage::exchange::exited_remove_bucket(helper)
                          : putgd::strings::storage::exchange::exited_change_bucket(helper);
        case Place::Server:
            return remove ? putgd::strings::storage::exchange::exited_remove_server(helper)
                          : putgd::strings::storage::exchange::exited_change_server(helper);
        case Place::Service:
            return remove ? putgd::strings::storage::exchange::exited_remove_service(helper, service)
                          : putgd::strings::storage::exchange::exited_change_service(helper, service);
        }
        break;
    case Unconfirmed::Quit:
        // put.gd's own quit names no provider place: the server is what holds the file.
        return remove ? putgd::strings::storage::exchange::quit_remove(helper)
                      : putgd::strings::storage::exchange::quit_change(helper);
    }
    return {};
}
QJsonObject exchange(const QString& program, const QString& method, QJsonObject params, qint64 perRequest,
                     const ExchangePolicy& policy, std::atomic_bool& stopping_, Error& error, bool* uncertain,
                     std::shared_ptr<std::atomic_bool> cancellation, std::function<void(const UploadProgress&)> progress, DurableCheckpoint checkpoint, std::shared_ptr<std::atomic_bool> kill,
                     std::function<int()> lanes, std::function<void(const QJsonObject&)> notice) {
    QProcess process;
    process.setProcessChannelMode(QProcess::SeparateChannels);
    process.start(program, {"--stdio"});
    if (!process.waitForStarted(10000)) {
        // A helper that is installed but cannot start right now is not a broken installation: say whether trying again helps, with Qt's reason in the details.
        const auto reason = process.errorString();
        error = {policy.prefix + "_worker_start", startFailureMessage(classifyStartFailure(program, reason), policy.startMessage), {{"reason", reason}}};
        return {};
    }
    auto bytes = QJsonDocument(params).toJson(QJsonDocument::Compact);
    params = {};
    bytes.append('\n');
    // Keys travel only on this pipe. Once request bytes are delivered, a lost or
    // malformed completion cannot establish whether a change reached the server.
    const auto delivered = process.write(bytes);
    bytes.fill('\0');
    bytes.clear();
    if (uncertain) *uncertain = delivered > 0 && policy.mutation;
    if (!process.waitForBytesWritten(10000)) { process.kill(); process.waitForFinished(5000); error = {policy.unknownCode, putgd::strings::storage::exchange::didnt_accept(policy.name), {}}; return {}; }
    // A bound on the whole call: every HTTP request has its own deadline in the worker.
    QElapsedTimer silence;
    silence.start();
    QByteArray pending;
    QJsonObject final;
    bool got = false, cancelSent = false;
    QElapsedTimer cancelClock;
    QElapsedTimer lanesPoll;
    lanesPoll.start();
    int lentLanes = 0;
    const auto handle = [&](const QJsonObject& value) -> bool {
        if (value["event"] == "progress") {
            auto fields = value;
            fields.remove("event");
            const auto report = UploadProgress::fromJson(fields);
            if (!report) { error = {policy.prefix + "_protocol", putgd::strings::storage::exchange::invalid_progress(policy.name), {}}; return false; }
            if (progress && method == "upload") progress(*report);
            return true;
        }
        if (value["event"] == "checkpoint") {
            if (!value["journal"].isObject() || !policy.checkpointMethods.contains(method)) { error = {policy.prefix + "_protocol", putgd::strings::storage::exchange::unexpected_checkpoint(policy.name), {}}; return false; }
            Error saved;
            if (checkpoint) {
                auto promise = std::make_shared<std::promise<Error>>();
                auto future = promise->get_future();
                checkpoint(value["journal"].toObject(), [promise](Error e) { promise->set_value(e); });
                saved = future.get();
            }
            QJsonObject ack{{"ack", !saved}};
            if (saved) ack["error"] = QJsonObject{{"code", saved.code}, {"message", saved.message}};
            process.write(QJsonDocument(ack).toJson(QJsonDocument::Compact) + '\n');
            return true;
        }
        if (value["event"] == "signIn" && notice) { notice(value); return true; }
        if (got || !value["ok"].isBool()) { error = {policy.prefix + "_protocol", putgd::strings::storage::exchange::invalid_final_reply(policy.name), {}}; return false; }
        final = value;
        got = true;
        return true;
    };
    while (process.state() != QProcess::NotRunning || process.bytesAvailable()) {
        process.waitForReadyRead(100);
        process.readAllStandardError();
        process.setReadChannel(QProcess::StandardOutput);
        const auto chunk = process.readAll();
        if (!chunk.isEmpty()) silence.restart();
        pending += chunk;
        if (pending.size() > 8 * 1024 * 1024) { error = {policy.prefix + "_protocol", putgd::strings::storage::exchange::too_much_output(policy.outputName), {}}; break; }
        bool failed = false;
        while (pending.contains('\n')) {
            const auto line = pending.left(pending.indexOf('\n'));
            pending.remove(0, line.size() + 1);
            QJsonParseError parse;
            const auto document = QJsonDocument::fromJson(line, &parse);
            if (parse.error != QJsonParseError::NoError || !document.isObject() || !handle(document.object())) {
                if (!error) error = {policy.prefix + "_protocol", putgd::strings::storage::exchange::unreadable_reply(policy.name), {}};
                failed = true;
                break;
            }
        }
        if (failed || got) break;
        // Quit: the helper is killed, not asked to stop, so it sends no further request.
        // What it had sent may have reached the server: a mutation's outcome is unknown.
        if (kill && kill->load()) {
            process.kill();
            process.waitForFinished(5000);
            error = {policy.unknownCode, unconfirmedMessage(Unconfirmed::Quit, policy.name, method, policy.mutation, Place::Server, {},
                                        putgd::strings::storage::exchange::quit_upload(policy.name)), {{"reason", "quit"}}};
            return {};
        }
        if (lanes && !cancelSent && lanesPoll.elapsed() >= 100) {
            lanesPoll.restart();
            int lent = 0;
            try { lent = qMax(0, lanes()); } catch (...) {}
            if (lent != lentLanes) {
                process.write("{\"lanes\":" + QByteArray::number(lent) + "}\n");
                lentLanes = lent;
            }
        }
        if (!cancelSent && (stopping_.load() || (cancellation && cancellation->load()))) {
            process.write("{\"cancel\":true}\n");
            cancelSent = true;
            cancelClock.start();
        }
        // Stuck work: no output for several request deadlines, or a cancellation the
        // worker did not finish within a grace period.
        if ((cancelSent && cancelClock.elapsed() > 30000) || silence.elapsed() > 3 * perRequest + 60000) {
            error = recoveryError(policy.unknownCode, policy.stalledMessage, policy.nextStep, {{"reason", cancelSent ? "cancelled" : "deadline"}});
            break;
        }
        if (process.state() == QProcess::NotRunning && !process.bytesAvailable()) break;
    }
    process.closeWriteChannel();
    if (!process.waitForFinished(got ? 5000 : 100)) { process.kill(); process.waitForFinished(5000); }
    if (error) { if (policy.reclassifyOnError && uncertain && !got) *uncertain = policy.mutation; return {}; }
    if (!got) { error = recoveryError(policy.unknownCode, policy.missingMessage, policy.nextStep, {}); return {}; }
    return final;
}

namespace {
struct KeptWorker {
    HelperProcess process;
    QString nonce;
    QString identity;
    QString evictionKey;
    quint64 seq = 0;
};

bool matchesSeq(const QJsonValue& value, quint64 expected) {
    if (!value.isDouble()) return false;
    const double d = value.toDouble(-1);
    return d >= 1.0 && d == double(expected);
}

QJsonObject buildManifest() {
    return QJsonDocument::fromJson(QByteArray(putgd::buildManifestJson())).object();
}

void retireWorkers(std::vector<std::unique_ptr<KeptWorker>>& workers, const SessionLimits& limits) {
    if (workers.empty()) return;
    for (auto& w : workers) {
        if (!w || !w->process.running()) continue;
        const auto line = QJsonDocument(QJsonObject{{"event", "shutdown"}, {"nonce", w->nonce}}).toJson(QJsonDocument::Compact) + '\n';
        w->process.write(line, 500);
        w->process.closeInput();
    }
    const qint64 graceMs = limits.shutdownGraceMs > 0 ? limits.shutdownGraceMs : 2000;
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < graceMs) {
        bool anyRunning = false;
        for (auto& w : workers) {
            if (w && w->process.running()) { anyRunning = true; break; }
        }
        if (!anyRunning) break;
        timespec nap{0, 2000000};
        ::nanosleep(&nap, nullptr);
    }
    for (auto& w : workers) {
        if (!w) continue;
        if (w->process.running()) {
            w->process.kill();
            w->process.waitForFinished(5000);
        }
    }
    workers.clear();
}

void retireWorker(std::unique_ptr<KeptWorker> worker, const SessionLimits& limits) {
    if (!worker) return;
    std::vector<std::unique_ptr<KeptWorker>> one;
    one.push_back(std::move(worker));
    retireWorkers(one, limits);
}

void killAndReap(std::unique_ptr<KeptWorker>& worker) {
    if (!worker) return;
    worker->process.kill();
    worker->process.waitForFinished(5000);
    worker.reset();
}

bool isHealthyIdle(KeptWorker& worker) {
    return worker.process.running() && worker.process.outputOpen() && !worker.process.waitForReadable(0);
}

std::unique_ptr<KeptWorker> startSessionWorker(const QString& program, const QString& method, const ExchangePolicy& policy,
                                               std::atomic_bool& stopping, const std::shared_ptr<std::atomic_bool>& cancellation,
                                               const std::shared_ptr<std::atomic_bool>& kill, const SessionLimits& limits,
                                               const QString& identity, const QString& evictionKey, Error& error) {
    auto worker = std::make_unique<KeptWorker>();
    worker->identity = identity;
    worker->evictionKey = evictionKey;
    int startErr = 0;
    if (!worker->process.start(program, {QStringLiteral("--session")}, QProcessEnvironment::systemEnvironment(), &startErr)) {
        const auto reason = QString::fromLocal8Bit(std::strerror(startErr));
        error = {policy.prefix + "_worker_start", startFailureMessage(classifyStartFailure(program, reason), policy.startMessage), {{"reason", reason}}};
        return {};
    }
    worker->nonce = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto manifest = buildManifest();
    const auto bootLine = QJsonDocument(QJsonObject{
        {"event", "bootstrap"},
        {"schemaVersion", 1},
        {"nonce", worker->nonce},
        {"build", manifest}}).toJson(QJsonDocument::Compact) + '\n';
    if (worker->process.write(bootLine, 5000) != bootLine.size()) {
        killAndReap(worker);
        error = {policy.prefix + "_worker_start", policy.startMessage, {{"reason", "bootstrap_write"}}};
        return {};
    }

    const qint64 bootstrapLimit = limits.bootstrapMs > 0 ? limits.bootstrapMs : 10000;
    QElapsedTimer clock;
    clock.start();
    QByteArray pending;
    bool ready = false;
    QString failReason;
    while (!ready) {
        if (kill && kill->load()) {
            killAndReap(worker);
            error = {policy.unknownCode, unconfirmedMessage(Unconfirmed::Quit, policy.name, method, false, Place::Server, {},
                                        putgd::strings::storage::exchange::quit_upload(policy.name)), {{"reason", "quit"}}};
            return {};
        }
        if (stopping.load()) {
            killAndReap(worker);
            error = {QStringLiteral("operation_cancelled"), putgd::strings::storage::common::put_gd_is_closing_so(), {}};
            return {};
        }
        if (cancellation && cancellation->load()) {
            killAndReap(worker);
            error = {QStringLiteral("cancelled"), putgd::strings::storage::common::request_was_cancelled(), {}};
            return {};
        }
        if (clock.elapsed() >= bootstrapLimit) {
            failReason = QStringLiteral("bootstrap_timeout");
            break;
        }
        const int waitMs = int(qMin<qint64>(20, qMax<qint64>(1, bootstrapLimit - clock.elapsed())));
        worker->process.waitForReadable(waitMs);
        const auto chunk = worker->process.read(64 * 1024);
        if (!chunk.isEmpty()) pending += chunk;
        if (pending.size() > 256 * 1024) {
            failReason = QStringLiteral("bootstrap_overflow");
            break;
        }
        if (pending.contains('\n')) {
            const auto line = pending.left(pending.indexOf('\n'));
            pending.remove(0, line.size() + 1);
            if (!pending.isEmpty()) {
                failReason = QStringLiteral("bootstrap_trailing");
                break;
            }
            QJsonParseError parse;
            const auto doc = QJsonDocument::fromJson(line, &parse);
            if (parse.error != QJsonParseError::NoError || !doc.isObject()) {
                failReason = QStringLiteral("bootstrap_unreadable");
                break;
            }
            const auto obj = doc.object();
            if (obj.size() != 4 || obj["event"].toString() != QLatin1String("ready") || obj["schemaVersion"].toInt() != 1) {
                failReason = QStringLiteral("bootstrap_invalid");
                break;
            }
            if (obj["nonce"].toString() != worker->nonce) {
                failReason = QStringLiteral("wrong_nonce");
                break;
            }
            if (!obj["build"].isObject() || obj["build"].toObject() != manifest) {
                failReason = QStringLiteral("wrong_build");
                break;
            }
            if (!worker->process.running() || !worker->process.outputOpen()) {
                failReason = QStringLiteral("bootstrap_exited");
                break;
            }
            ready = true;
            break;
        }
        if (!worker->process.outputOpen() || !worker->process.running()) {
            failReason = QStringLiteral("bootstrap_exited");
            break;
        }
    }
    if (!ready) {
        killAndReap(worker);
        error = {policy.prefix + "_worker_start", policy.startMessage, {{"reason", failReason.isEmpty() ? QStringLiteral("bootstrap") : failReason}}};
        return {};
    }
    return worker;
}
}

struct SessionPool::State {
    int maxIdlePerScope = 8;
    SessionLimits limits;
    mutable std::mutex mutex;
    bool closed = false;
    quint64 globalEpoch = 0;
    QHash<QString, quint64> evictionEpochs;
    QHash<QString, int> activeSessions;
    std::map<QString, std::deque<std::unique_ptr<KeptWorker>>> idleWorkers;

    quint64 epochLocked(const QString& evictionKey) const {
        return globalEpoch + (evictionKey.isEmpty() ? 0 : evictionEpochs.value(evictionKey, 0));
    }

    void closeSession(const QString& scopeKey) {
        std::vector<std::unique_ptr<KeptWorker>> toRetire;
        {
            std::lock_guard lock(mutex);
            const auto it = activeSessions.find(scopeKey);
            if (it == activeSessions.end()) return;
            if (--(*it) > 0) return;
            activeSessions.erase(it);
            const auto wit = idleWorkers.find(scopeKey);
            if (wit != idleWorkers.end()) {
                while (!wit->second.empty()) {
                    toRetire.push_back(std::move(wit->second.front()));
                    wit->second.pop_front();
                }
                idleWorkers.erase(wit);
            }
        }
        retireWorkers(toRetire, limits);
    }

    void evict(const QString& evictionKey) {
        std::vector<std::unique_ptr<KeptWorker>> toRetire;
        {
            std::lock_guard lock(mutex);
            if (evictionKey.isEmpty()) {
                ++globalEpoch;
                for (auto& [key, list] : idleWorkers) {
                    while (!list.empty()) {
                        toRetire.push_back(std::move(list.front()));
                        list.pop_front();
                    }
                }
                idleWorkers.clear();
            } else {
                evictionEpochs[evictionKey] = evictionEpochs.value(evictionKey, 0) + 1;
                for (auto it = idleWorkers.begin(); it != idleWorkers.end();) {
                    std::deque<std::unique_ptr<KeptWorker>> kept;
                    while (!it->second.empty()) {
                        auto w = std::move(it->second.front());
                        it->second.pop_front();
                        if (w && w->evictionKey == evictionKey) toRetire.push_back(std::move(w));
                        else if (w) kept.push_back(std::move(w));
                    }
                    if (kept.empty()) it = idleWorkers.erase(it);
                    else { it->second = std::move(kept); ++it; }
                }
            }
        }
        retireWorkers(toRetire, limits);
    }

    void shutdown() {
        std::vector<std::unique_ptr<KeptWorker>> toRetire;
        {
            std::lock_guard lock(mutex);
            closed = true;
            ++globalEpoch;
            for (auto& [key, list] : idleWorkers) {
                while (!list.empty()) {
                    toRetire.push_back(std::move(list.front()));
                    list.pop_front();
                }
            }
            idleWorkers.clear();
        }
        retireWorkers(toRetire, limits);
    }
};

SessionPool::SessionPool(int maxIdlePerScope, SessionLimits limits) : state_(std::make_shared<State>()) {
    state_->maxIdlePerScope = qMax(1, maxIdlePerScope);
    state_->limits = limits;
}

SessionPool::~SessionPool() {
    if (state_) state_->shutdown();
}

std::shared_ptr<void> SessionPool::openSession(const QString& scopeKey) {
    if (scopeKey.isEmpty() || !state_) return {};
    {
        std::lock_guard lock(state_->mutex);
        if (state_->closed) return {};
        state_->activeSessions[scopeKey] = state_->activeSessions.value(scopeKey, 0) + 1;
    }
    auto shared = state_;
    return std::shared_ptr<void>(new char(0), [shared = std::move(shared), scopeKey](void* handle) {
        delete static_cast<char*>(handle);
        shared->closeSession(scopeKey);
    });
}

void SessionPool::evict(const QString& evictionKey) {
    if (state_) state_->evict(evictionKey);
}

void SessionPool::shutdown() {
    if (state_) state_->shutdown();
}

int SessionPool::retainedWorkers() const {
    if (!state_) return 0;
    std::lock_guard lock(state_->mutex);
    int total = 0;
    for (const auto& [key, list] : state_->idleWorkers)
        total += int(list.size());
    return total;
}

QJsonObject SessionPool::exchange(const QString& program, const QString& method, QJsonObject params, qint64 perRequest,
                                  const ExchangePolicy& policy, std::atomic_bool& stopping, Error& error, bool* uncertain,
                                  const QString& scopeKey, const QString& workerIdentity, const QString& evictionKey,
                                  bool allowKeep, std::shared_ptr<std::atomic_bool> cancellation,
                                  std::function<void(const UploadProgress&)> progress, DurableCheckpoint checkpoint,
                                  std::shared_ptr<std::atomic_bool> kill, std::function<int()> lanes,
                                  std::function<void(const QJsonObject&)> notice) {
    bool keep = allowKeep && !scopeKey.isEmpty() && !workerIdentity.isEmpty() && !stopping.load() && state_ != nullptr;
    quint64 startEpoch = 0;
    if (keep) {
        std::lock_guard lock(state_->mutex);
        keep = !state_->closed && state_->activeSessions.value(scopeKey, 0) > 0;
        if (keep) startEpoch = state_->epochLocked(evictionKey);
    }
    if (!keep) {
        return putgd::worker::exchange(program, method, std::move(params), perRequest, policy, stopping, error, uncertain,
                                       std::move(cancellation), std::move(progress), std::move(checkpoint),
                                       std::move(kill), std::move(lanes), std::move(notice));
    }

    const auto& limits = state_->limits;
    const qint64 activationLimit = limits.activationMs > 0 ? limits.activationMs : 10000;
    const qint64 cancelGraceLimit = limits.cancelGraceMs > 0 ? limits.cancelGraceMs : 30000;
    const qint64 idleConfirmLimit = limits.idleConfirmMs > 0 ? limits.idleConfirmMs : 5000;
    const qint64 silenceLimit = limits.silenceMs > 0 ? limits.silenceMs : (3 * perRequest + 60000);

    // Pop the most recent matching idle worker, retiring any dead/noisy/mismatched ones.
    std::unique_ptr<KeptWorker> worker;
    {
        std::vector<std::unique_ptr<KeptWorker>> stale;
        {
            std::lock_guard lock(state_->mutex);
            const auto it = state_->idleWorkers.find(scopeKey);
            if (it != state_->idleWorkers.end()) {
                while (!it->second.empty()) {
                    auto candidate = std::move(it->second.back());
                    it->second.pop_back();
                    if (!candidate) continue;
                    if (candidate->identity == workerIdentity && candidate->evictionKey == evictionKey &&
                        isHealthyIdle(*candidate)) {
                        worker = std::move(candidate);
                        break;
                    }
                    stale.push_back(std::move(candidate));
                }
                if (it->second.empty()) state_->idleWorkers.erase(it);
            }
        }
        retireWorkers(stale, limits);
    }

    // Attempt 0 may use a reused worker; if a reused worker died before acknowledging activation,
    // nothing reached the remote service, so attempt 1 runs once more on a fresh worker.
    for (int attempt = 0; attempt < 2; ++attempt) {
        const bool reused = worker != nullptr;
        error = {};
        if (uncertain) *uncertain = false;

        if (!worker) {
            worker = startSessionWorker(program, method, policy, stopping, cancellation, kill, limits,
                                        workerIdentity, evictionKey, error);
            if (!worker) {
                params = {};
                return {};
            }
        }

        const quint64 seq = ++worker->seq;
        QJsonObject wire = reused ? params : std::move(params);
        if (!reused) params = {};
        wire["nonce"] = worker->nonce;
        wire["seq"] = double(seq);
        auto bytes = QJsonDocument(wire).toJson(QJsonDocument::Compact);
        wire = {};
        bytes.append('\n');

        const auto delivered = worker->process.write(bytes, 10000);
        const bool fullWrite = delivered == bytes.size();
        bytes.fill('\0');
        bytes.clear();

        if (!fullWrite) {
            killAndReap(worker);
            const bool canRetry = reused && attempt == 0 && !stopping.load() &&
                                  !(kill && kill->load()) && !(cancellation && cancellation->load());
            if (canRetry) continue;
            params = {};
            if (uncertain) *uncertain = delivered > 0 && policy.mutation;
            error = {policy.unknownCode, putgd::strings::storage::exchange::didnt_accept(policy.name), {}};
            return {};
        }

        if (uncertain) *uncertain = policy.mutation;

        QElapsedTimer requestClock, silence, cancelClock, idleClock, lanesPoll;
        requestClock.start();
        silence.start();
        lanesPoll.start();
        QByteArray pending;
        QJsonObject final;
        bool activated = false, got = false, idle = false, cancelSent = false, failed = false;
        int lentLanes = 0;

        const auto handle = [&](const QJsonObject& value) -> bool {
            if (value["nonce"].toString() != worker->nonce || !matchesSeq(value["seq"], seq)) {
                error = {policy.prefix + "_protocol", putgd::strings::storage::exchange::unreadable_reply(policy.name), {{"reason", "envelope"}}};
                return false;
            }
            const auto event = value["event"].toString();
            if (!activated) {
                if (value.size() == 4 && event == QLatin1String("activated") && value["method"].toString() == method) {
                    activated = true;
                    params = {}; // Request is active; no retry possible, drop buffered copy immediately.
                    return true;
                }
                error = {policy.prefix + "_protocol", putgd::strings::storage::exchange::unreadable_reply(policy.name), {{"reason", "expected_activated"}}};
                return false;
            }
            if (got) {
                if (value.size() == 3 && event == QLatin1String("idle")) {
                    idle = true;
                    return true;
                }
                error = {policy.prefix + "_protocol", putgd::strings::storage::exchange::invalid_final_reply(policy.name), {{"reason", "expected_idle"}}};
                return false;
            }
            if (event == QLatin1String("progress")) {
                auto fields = value;
                fields.remove("event");
                fields.remove("nonce");
                fields.remove("seq");
                const auto report = UploadProgress::fromJson(fields);
                if (!report) {
                    error = {policy.prefix + "_protocol", putgd::strings::storage::exchange::invalid_progress(policy.name), {}};
                    return false;
                }
                if (progress && method == QLatin1String("upload")) progress(*report);
                return true;
            }
            if (event == QLatin1String("checkpoint")) {
                if (!value["journal"].isObject() || !policy.checkpointMethods.contains(method)) {
                    error = {policy.prefix + "_protocol", putgd::strings::storage::exchange::unexpected_checkpoint(policy.name), {}};
                    return false;
                }
                Error saved;
                if (checkpoint) {
                    auto promise = std::make_shared<std::promise<Error>>();
                    auto future = promise->get_future();
                    checkpoint(value["journal"].toObject(), [promise](Error e) { promise->set_value(e); });
                    saved = future.get();
                }
                silence.restart();
                QJsonObject ack{{"ack", !saved}, {"nonce", worker->nonce}, {"seq", double(seq)}};
                if (saved) ack["error"] = QJsonObject{{"code", saved.code}, {"message", saved.message}};
                const auto ackBytes = QJsonDocument(ack).toJson(QJsonDocument::Compact) + '\n';
                if (worker->process.write(ackBytes, 5000) != ackBytes.size()) {
                    error = recoveryError(policy.unknownCode, policy.missingMessage, policy.nextStep, {{"reason", "checkpoint_ack_write"}});
                    return false;
                }
                return true;
            }
            if (event == QLatin1String("signIn") && notice) {
                auto clean = value;
                clean.remove("nonce");
                clean.remove("seq");
                notice(clean);
                return true;
            }
            if (value.contains("event") || !value["ok"].isBool()) {
                error = {policy.prefix + "_protocol", putgd::strings::storage::exchange::invalid_final_reply(policy.name), {}};
                return false;
            }
            final = value;
            final.remove("nonce");
            final.remove("seq");
            got = true;
            idleClock.start();
            const auto resultAck = QJsonDocument(QJsonObject{
                {"event", "resultAck"},
                {"nonce", worker->nonce},
                {"seq", double(seq)}}).toJson(QJsonDocument::Compact) + '\n';
            if (worker->process.write(resultAck, 5000) != resultAck.size()) {
                error = recoveryError(policy.unknownCode, policy.missingMessage, policy.nextStep, {{"reason", "result_ack_write"}});
                return false;
            }
            return true;
        };

        while (!idle && !failed) {
            if (kill && kill->load()) {
                killAndReap(worker);
                params = {};
                error = {policy.unknownCode, unconfirmedMessage(Unconfirmed::Quit, policy.name, method, policy.mutation, Place::Server, {},
                                            putgd::strings::storage::exchange::quit_upload(policy.name)), {{"reason", "quit"}}};
                if (policy.reclassifyOnError && uncertain) *uncertain = policy.mutation;
                return {};
            }
            if (lanes && activated && !got && !cancelSent && lanesPoll.elapsed() >= 100) {
                lanesPoll.restart();
                int lent = 0;
                try { lent = qMax(0, lanes()); } catch (...) {}
                if (lent != lentLanes) {
                    const auto laneLine = QJsonDocument(QJsonObject{
                        {"lanes", lent}, {"nonce", worker->nonce}, {"seq", double(seq)}}).toJson(QJsonDocument::Compact) + '\n';
                    worker->process.write(laneLine, 2000);
                    lentLanes = lent;
                }
            }
            if (!cancelSent && (stopping.load() || (cancellation && cancellation->load()))) {
                const auto cancelLine = QJsonDocument(QJsonObject{
                    {"cancel", true}, {"nonce", worker->nonce}, {"seq", double(seq)}}).toJson(QJsonDocument::Compact) + '\n';
                worker->process.write(cancelLine, 2000);
                cancelSent = true;
                cancelClock.start();
            }

            worker->process.waitForReadable(20);
            const auto chunk = worker->process.read(1024 * 1024);
            if (!chunk.isEmpty()) {
                silence.restart();
                pending += chunk;
            }
            if (pending.size() > 8 * 1024 * 1024) {
                error = {policy.prefix + "_protocol", putgd::strings::storage::exchange::too_much_output(policy.outputName), {}};
                failed = true;
                break;
            }
            while (pending.contains('\n')) {
                const auto line = pending.left(pending.indexOf('\n'));
                pending.remove(0, line.size() + 1);
                QJsonParseError parse;
                const auto document = QJsonDocument::fromJson(line, &parse);
                if (parse.error != QJsonParseError::NoError || !document.isObject() || !handle(document.object())) {
                    if (!error) error = {policy.prefix + "_protocol", putgd::strings::storage::exchange::unreadable_reply(policy.name), {}};
                    failed = true;
                    break;
                }
                if (idle) break;
            }
            if (failed || idle) break;

            if (!activated && requestClock.elapsed() > activationLimit) {
                error = recoveryError(policy.unknownCode, policy.stalledMessage, policy.nextStep, {{"reason", "activation_timeout"}});
                failed = true;
                break;
            }
            if ((cancelSent && cancelClock.elapsed() > cancelGraceLimit) ||
                (!got && silence.elapsed() > silenceLimit)) {
                error = recoveryError(policy.unknownCode, policy.stalledMessage, policy.nextStep, {{"reason", cancelSent ? "cancelled" : "deadline"}});
                failed = true;
                break;
            }
            if (got && !idle && idleClock.elapsed() > idleConfirmLimit) {
                error = recoveryError(policy.unknownCode, policy.stalledMessage, policy.nextStep, {{"reason", "idle_timeout"}});
                failed = true;
                break;
            }
            if (!worker->process.outputOpen() || !worker->process.running()) {
                // Drain any final complete line written just before EOF.
                const auto tail = worker->process.read(1024 * 1024);
                if (!tail.isEmpty()) pending += tail;
                while (pending.contains('\n') && !idle && !failed) {
                    const auto line = pending.left(pending.indexOf('\n'));
                    pending.remove(0, line.size() + 1);
                    QJsonParseError parse;
                    const auto document = QJsonDocument::fromJson(line, &parse);
                    if (parse.error != QJsonParseError::NoError || !document.isObject() || !handle(document.object())) {
                        if (!error) error = {policy.prefix + "_protocol", putgd::strings::storage::exchange::unreadable_reply(policy.name), {}};
                        failed = true;
                        break;
                    }
                }
                break;
            }
        }

        const bool valid = !failed && !error && activated && got && idle && pending.isEmpty() &&
                           worker->process.running() && worker->process.outputOpen();
        if (!valid) {
            killAndReap(worker);
            const bool canRetry = reused && attempt == 0 && !activated && !cancelSent &&
                                  !stopping.load() && !(kill && kill->load()) &&
                                  !(cancellation && cancellation->load());
            if (canRetry) continue;
            params = {};
            if (!error) {
                error = recoveryError(policy.unknownCode, policy.missingMessage, policy.nextStep, got ? QJsonObject{{"reason", "no_idle"}} : QJsonObject{});
            }
            if (policy.reclassifyOnError && uncertain) *uncertain = policy.mutation;
            return {};
        }

        params = {};
        const bool uncertainFailure = !final["ok"].toBool() && final["uncertain"].toBool();
        const bool canKeep = !cancelSent && !stopping.load() && !uncertainFailure && !worker->process.waitForReadable(0);
        std::unique_ptr<KeptWorker> overflow;
        if (canKeep) {
            std::lock_guard lock(state_->mutex);
            if (!state_->closed &&
                state_->activeSessions.value(scopeKey, 0) > 0 &&
                state_->epochLocked(evictionKey) == startEpoch) {
                auto& list = state_->idleWorkers[scopeKey];
                list.push_back(std::move(worker));
                if (int(list.size()) > state_->maxIdlePerScope) {
                    overflow = std::move(list.front());
                    list.pop_front();
                }
            }
        }
        if (worker) retireWorker(std::move(worker), limits);
        if (overflow) retireWorker(std::move(overflow), limits);
        return final;
    }

    params = {};
    if (!error) error = recoveryError(policy.unknownCode, policy.missingMessage, policy.nextStep, {});
    if (policy.reclassifyOnError && uncertain) *uncertain = policy.mutation;
    return {};
}
}
