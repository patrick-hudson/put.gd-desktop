#include "WorkerStdio.h"
#include <QCoreApplication>
#include <QEvent>
#include <QJsonDocument>
#include <QUuid>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <thread>
#include "putgd/strings/storage.h"
namespace putgd::worker {
namespace {
bool parseSeq(const QJsonValue& value, quint64& out) {
    if (!value.isDouble()) return false;
    const double d = value.toDouble(-1);
    if (d < 1.0 || d > 9007199254740991.0) return false;
    const auto n = quint64(d);
    if (double(n) != d) return false;
    out = n;
    return true;
}
}
// One bounded, newline-terminated line from stdin.
QByteArray Stdio::readLine(bool& eof, bool& tooLong) {
    QByteArray line;
    tooLong = false;
    while (true) {
        const int c = std::fgetc(stdin);
        if (c == EOF) { eof = true; return line; }
        if (c == '\n') return line;
        if (line.size() >= maximumLine) {
            line.fill('\0');
            tooLong = true;
            eof = true;
            return {};
        }
        line.append(char(c));
    }
}
bool Stdio::writeRawLine(const QJsonObject& value) {
    auto bytes = QJsonDocument(value).toJson(QJsonDocument::Compact);
    bytes.append('\n');
    std::lock_guard lock(outputMutex);
    const auto written = std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stdout);
    const bool ok = written == size_t(bytes.size()) && std::fflush(stdout) == 0 && !std::ferror(stdout);
    bytes.fill('\0');
    return ok;
}
void Stdio::emitLine(const QJsonObject& value) {
    if (!sessionMode_) {
        writeRawLine(value);
        return;
    }
    auto tagged = value;
    tagged["nonce"] = nonce_;
    tagged["seq"] = double(activeSeq_.load());
    writeRawLine(tagged);
}
// Control lines after the request in one-shot --stdio mode: acknowledgements and cancellation.
void Stdio::readControl() {
    while (true) {
        bool eof = false, tooLong = false;
        auto line = readLine(eof, tooLong);
        if (!line.isEmpty()) {
            const auto value = QJsonDocument::fromJson(line).object();
            line.fill('\0');
            if (value["cancel"].toBool()) cancelled = true;
            else if (value["lanes"].isDouble()) {
                const auto n = value["lanes"].toDouble(-1);
                if (n >= 0 && n < maximumLanes && n == int(n)) lanes = int(n);
            }
            else if (value.contains("ack")) {
                std::lock_guard lock(controlMutex);
                acks.push_back(value);
                controlChanged.notify_all();
            }
        }
        if (eof) {
            cancelled = true;
            std::lock_guard lock(controlMutex);
            parentGone = true;
            controlChanged.notify_all();
            return;
        }
    }
}
// Stdin reader for kept --session mode: validates bootstrap, nonce, sequence numbers,
// control messages and graceful shutdown.
void Stdio::readSessionInput(const QJsonObject& expectedBuild) {
    struct ReaderExit {
        Stdio& self;
        ~ReaderExit() {
            {
                std::lock_guard lock(self.controlMutex);
                self.readerExited_ = true;
            }
            self.controlChanged.notify_all();
        }
    } readerExit{*this};
    const auto fail = [this] {
        cancelled = true;
        {
            std::lock_guard lock(controlMutex);
            phase_ = Phase::Failed;
            parentGone = true;
        }
        controlChanged.notify_all();
    };
    while (true) {
        bool eof = false, tooLong = false;
        auto line = readLine(eof, tooLong);
        if (tooLong) { fail(); return; }
        if (line.isEmpty()) {
            if (eof) {
                std::lock_guard lock(controlMutex);
                parentGone = true;
                if (phase_ == Phase::Idle || phase_ == Phase::ShuttingDown) {
                    phase_ = Phase::ShuttingDown;
                } else {
                    cancelled = true;
                    phase_ = Phase::Failed;
                }
                controlChanged.notify_all();
                return;
            }
            fail();
            return;
        }
        QJsonParseError parse;
        const auto doc = QJsonDocument::fromJson(line, &parse);
        line.fill('\0');
        if (parse.error != QJsonParseError::NoError || !doc.isObject()) { fail(); return; }
        auto obj = doc.object();

        bool exitLoop = false;
        {
            std::lock_guard lock(controlMutex);
            if (phase_ == Phase::Failed || phase_ == Phase::ShuttingDown) return;

            if (phase_ == Phase::WaitingBootstrap) {
                const auto nonce = obj["nonce"].toString();
                const QUuid id(nonce);
                const bool valid = obj.size() == 4 &&
                                   obj["event"].toString() == QLatin1String("bootstrap") &&
                                   obj["schemaVersion"].toInt() == 1 &&
                                   !id.isNull() && id.toString(QUuid::WithoutBraces) == nonce &&
                                   obj["build"].isObject() && obj["build"].toObject() == expectedBuild;
                if (!valid) {
                    cancelled = true;
                    phase_ = Phase::Failed;
                    controlChanged.notify_all();
                    return;
                }
                nonce_ = nonce;
                phase_ = Phase::Idle;
                controlChanged.notify_all();
            } else {
                if (obj["nonce"].toString() != nonce_) {
                    cancelled = true;
                    phase_ = Phase::Failed;
                    controlChanged.notify_all();
                    return;
                }
                const auto event = obj["event"].toString();
                if (event == QLatin1String("shutdown")) {
                    if (obj.size() != 2) {
                        cancelled = true;
                        phase_ = Phase::Failed;
                        controlChanged.notify_all();
                        return;
                    }
                    shutdownRequested_ = true;
                    if (phase_ == Phase::Idle) {
                        phase_ = Phase::ShuttingDown;
                        exitLoop = true;
                    } else {
                        cancelled = true;
                    }
                    controlChanged.notify_all();
                } else if (event == QLatin1String("resultAck")) {
                    quint64 seq = 0;
                    if (phase_ != Phase::WaitingResultAck || obj.size() != 3 ||
                        !parseSeq(obj["seq"], seq) || seq != activeSeq_.load()) {
                        cancelled = true;
                        phase_ = Phase::Failed;
                        controlChanged.notify_all();
                        return;
                    }
                    resultAcked_ = true;
                    controlChanged.notify_all();
                } else if (obj.contains("cancel")) {
                    quint64 seq = 0;
                    if (obj.size() != 3 || obj["cancel"] != true ||
                        !parseSeq(obj["seq"], seq) || seq != activeSeq_.load() ||
                        (phase_ != Phase::Running && phase_ != Phase::WaitingResultAck)) {
                        cancelled = true;
                        phase_ = Phase::Failed;
                        controlChanged.notify_all();
                        return;
                    }
                    if (phase_ == Phase::Running) {
                        cancelled = true;
                        controlChanged.notify_all();
                    }
                } else if (obj.contains("lanes")) {
                    quint64 seq = 0;
                    const double n = obj["lanes"].toDouble(-1);
                    if (obj.size() != 3 || !obj["lanes"].isDouble() ||
                        n < 0 || n >= maximumLanes || n != int(n) ||
                        !parseSeq(obj["seq"], seq) || seq != activeSeq_.load() ||
                        (phase_ != Phase::Running && phase_ != Phase::WaitingResultAck)) {
                        cancelled = true;
                        phase_ = Phase::Failed;
                        controlChanged.notify_all();
                        return;
                    }
                    if (phase_ == Phase::Running) lanes = int(n);
                } else if (obj.contains("ack")) {
                    quint64 seq = 0;
                    if (phase_ != Phase::Running || !obj["ack"].isBool() ||
                        !parseSeq(obj["seq"], seq) || seq != activeSeq_.load()) {
                        cancelled = true;
                        phase_ = Phase::Failed;
                        controlChanged.notify_all();
                        return;
                    }
                    acks.push_back(std::move(obj));
                    controlChanged.notify_all();
                } else if (obj["schemaVersion"].toInt() == 1 && obj["method"].isString()) {
                    quint64 seq = 0;
                    if (phase_ != Phase::Idle || shutdownRequested_ ||
                        !parseSeq(obj["seq"], seq) || seq != activeSeq_.load() + 1) {
                        cancelled = true;
                        phase_ = Phase::Failed;
                        controlChanged.notify_all();
                        return;
                    }
                    cancelled = false;
                    lanes = 0;
                    activeSeq_.store(seq);
                    pendingRequest_ = std::move(obj);
                    resultAcked_ = false;
                    phase_ = Phase::Running;
                    controlChanged.notify_all();
                } else {
                    cancelled = true;
                    phase_ = Phase::Failed;
                    controlChanged.notify_all();
                    return;
                }
            }
            if (eof && !exitLoop) {
                parentGone = true;
                if (phase_ == Phase::Idle || phase_ == Phase::ShuttingDown) {
                    phase_ = Phase::ShuttingDown;
                } else {
                    cancelled = true;
                    phase_ = Phase::Failed;
                }
                controlChanged.notify_all();
                return;
            }
        }
        if (exitLoop) return;
    }
}
// Durable acknowledgement from the resident, bounded like the S3 worker's five minutes.
Error Stdio::checkpoint(const QJsonObject& journal) {
    emitLine({{"event", "checkpoint"}, {"journal", journal}});
    std::unique_lock lock(controlMutex);
    if (!controlChanged.wait_for(lock, std::chrono::minutes(5), [this] { return !acks.empty() || parentGone || phase_ == Phase::Failed; }))
        return {prefix_ + "_checkpoint_timeout", putgd::strings::storage::common::couldnt_save_progress_request_in(), {}};
    if (acks.empty()) return {"cancelled", putgd::strings::storage::common::request_was_cancelled(), {}};
    const auto ack = acks.front();
    acks.pop_front();
    if (ack["ack"].toBool()) return {};
    const auto e = ack["error"].toObject();
    return {e["code"].toString("checkpoint_failed"), e["message"].toString(putgd::strings::storage::common::couldnt_save_progress_request()), {}};
}

void Stdio::progress(const QString& phase, qint64 sent, qint64 total) {
    {
        std::lock_guard lock(outputMutex);
        if (phase == "uploading" && last_.isValid() && last_.elapsed() < 250 && sent < total) return;
        last_.start();
    }
    UploadProgress value;
    value.phase = phase;
    value.bytesTransferred = qBound<qint64>(0, sent, total);
    value.bytesTotal = total;
    auto line = value.toJson();
    line["event"] = "progress";
    emitLine(line);
}
int Stdio::run(int argc, char** argv, const char* name, const char* manifest, bool (*initialize)(), const Run& run) {
    if (argc == 2 && std::strcmp(argv[1], "--version-json") == 0) { std::printf("%s\n", manifest); return 0; }
    if (argc != 2 || std::strcmp(argv[1], "--stdio") != 0) return 2;
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(name);
    initialize();
    bool eof = false, tooLong = false;
    auto line = readLine(eof, tooLong);
    auto request = QJsonDocument::fromJson(line).object();
    line.fill('\0');
    if (tooLong || request["schemaVersion"].toInt() != 1 || !request["method"].isString()) {
        emitLine({{"ok", false}, {"error", QJsonObject{{"code", prefix_ + "_protocol"}, {"message", putgd::strings::storage::common::invalid_worker_request()}}}, {"uncertain", false}});
        return 0;
    }
    std::thread control([this] { readControl(); });
    control.detach();
    putgd::Error error;
    bool uncertain = false;
    QJsonObject result;
    result = run(request, error, uncertain);
    if (error)
        emitLine({{"ok", false}, {"error", QJsonObject{{"code", error.code}, {"message", error.message}, {"details", error.details}}},
                             {"uncertain", uncertain}, {"result", result}});
    else emitLine({{"ok", true}, {"result", result}});
    std::_Exit(0);
}
int Stdio::runSession(int argc, char** argv, const char* name, const char* manifest, bool (*initialize)(), const SessionHost& host) {
    if (argc == 2 && std::strcmp(argv[1], "--version-json") == 0) { std::printf("%s\n", manifest); return 0; }
    if (argc != 2) return 2;
    if (std::strcmp(argv[1], "--stdio") == 0) {
        QCoreApplication app(argc, argv);
        QCoreApplication::setApplicationName(name);
        initialize();
        bool eof = false, tooLong = false;
        auto line = readLine(eof, tooLong);
        auto request = QJsonDocument::fromJson(line).object();
        line.fill('\0');
        if (tooLong || request["schemaVersion"].toInt() != 1 || !request["method"].isString()) {
            emitLine({{"ok", false}, {"error", QJsonObject{{"code", prefix_ + "_protocol"}, {"message", putgd::strings::storage::common::invalid_worker_request()}}}, {"uncertain", false}});
            return 0;
        }
        std::thread control([this] { readControl(); });
        control.detach();
        host([&](const Run& run) {
            putgd::Error error;
            bool uncertain = false;
            QJsonObject result = run(request, error, uncertain);
            request = {};
            if (error)
                emitLine({{"ok", false}, {"error", QJsonObject{{"code", error.code}, {"message", error.message}, {"details", error.details}}},
                                     {"uncertain", uncertain}, {"result", result}});
            else emitLine({{"ok", true}, {"result", result}});
        });
        std::_Exit(0);
    }
    if (std::strcmp(argv[1], "--session") != 0) return 2;

    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(name);
    initialize();
    sessionMode_ = true;
    phase_ = Phase::WaitingBootstrap;
    const auto manifestObj = QJsonDocument::fromJson(QByteArray(manifest)).object();
    std::thread reader([this, manifestObj] { readSessionInput(manifestObj); });

    {
        std::unique_lock lock(controlMutex);
        const bool ok = controlChanged.wait_for(lock, std::chrono::seconds(10), [this] { return phase_ != Phase::WaitingBootstrap; });
        if (!ok || phase_ != Phase::Idle) std::_Exit(3);
    }
    if (!writeRawLine({{"event", "ready"}, {"schemaVersion", 1}, {"nonce", nonce_}, {"build", manifestObj}})) std::_Exit(3);

    host([&](const Run& run) {
        while (true) {
            QJsonObject request;
            quint64 seq = 0;
            {
                std::unique_lock lock(controlMutex);
                controlChanged.wait(lock, [this] {
                    return phase_ == Phase::Running || phase_ == Phase::ShuttingDown || phase_ == Phase::Failed;
                });
                if (phase_ == Phase::ShuttingDown) break;
                if (phase_ == Phase::Failed || !acks.empty()) std::_Exit(3);
                request = std::move(pendingRequest_);
                pendingRequest_ = {};
                seq = activeSeq_.load();
            }
            {
                std::lock_guard lock(outputMutex);
                last_.invalidate();
            }
            request.remove("nonce");
            request.remove("seq");
            const auto method = request["method"].toString();
            if (!writeRawLine({{"event", "activated"}, {"nonce", nonce_}, {"seq", double(seq)}, {"method", method}}))
                std::_Exit(3);

            putgd::Error error;
            bool uncertain = false;
            QJsonObject result = run(request, error, uncertain);
            request = {};
            // Flush reply->deleteLater() objects so keep-alive sockets return to QNAM immediately.
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

            {
                std::lock_guard lock(controlMutex);
                if (phase_ == Phase::Failed) std::_Exit(3);
                phase_ = Phase::WaitingResultAck;
            }
            QJsonObject reply;
            reply["nonce"] = nonce_;
            reply["seq"] = double(seq);
            if (error) {
                reply["ok"] = false;
                reply["error"] = QJsonObject{{"code", error.code}, {"message", error.message}, {"details", error.details}};
                reply["uncertain"] = uncertain;
                reply["result"] = result;
            } else {
                reply["ok"] = true;
                reply["result"] = result;
            }
            if (!writeRawLine(reply)) std::_Exit(3);

            {
                std::unique_lock lock(controlMutex);
                const bool acked = controlChanged.wait_for(lock, std::chrono::seconds(10), [this] {
                    return resultAcked_ || phase_ == Phase::Failed || phase_ == Phase::ShuttingDown || parentGone;
                });
                if (!acked || !resultAcked_ || phase_ != Phase::WaitingResultAck) std::_Exit(3);
                if (shutdownRequested_ || parentGone) {
                    phase_ = Phase::ShuttingDown;
                    break;
                }
                resultAcked_ = false;
                phase_ = Phase::Idle;
            }
            // Emit idle only after phase_ is Idle so the next request is never rejected as premature.
            if (!writeRawLine({{"event", "idle"}, {"nonce", nonce_}, {"seq", double(seq)}})) std::_Exit(3);
        }
    });

    // Cleanly join reader on graceful shutdown (stdin closed or shutdown line already broke its loop).
    if (reader.joinable()) {
        bool done = false;
        {
            std::unique_lock lock(controlMutex);
            done = controlChanged.wait_for(lock, std::chrono::milliseconds(500), [this] { return readerExited_; });
        }
        if (done) reader.join();
        else std::_Exit(0);
    }
    return 0;
}

}
