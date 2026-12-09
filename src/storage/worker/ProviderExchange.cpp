#include "ProviderExchange.h"
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <cerrno>
#include <cstring>
#include <future>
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
            error = {policy.unknownCode, policy.stalledMessage, {{"reason", cancelSent ? "cancelled" : "deadline"}}};
            break;
        }
        if (process.state() == QProcess::NotRunning && !process.bytesAvailable()) break;
    }
    process.closeWriteChannel();
    if (!process.waitForFinished(got ? 5000 : 100)) { process.kill(); process.waitForFinished(5000); }
    if (error) { if (policy.reclassifyOnError && uncertain && !got) *uncertain = policy.mutation; return {}; }
    if (!got) { error = {policy.unknownCode, policy.missingMessage, {}}; return {}; }
    return final;
}
}
