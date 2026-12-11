#pragma once
#include "core/StorageProvider.h"
#include <QElapsedTimer>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
namespace putgd::worker {
// Storage helper stdio transport:
// - `--stdio`: one request per process (used by one-shot calls and providers without kept sessions).
// - `--session`: kept per-operation process (#2397). Bootstraps with build manifest + nonce,
//   then serves sequential requests over the caller's long-lived HTTP/TLS client, confirming
//   activation before execution and reporting `idle` after result acknowledgement.
class Stdio {
public:
    Stdio(qint64 lineLimit, QString prefix) : maximumLine(lineLimit), prefix_(std::move(prefix)) {}
    std::atomic_bool cancelled{false};
    // Extra parallel requests the resident lends to this upload right now (a {"lanes":n}
    // control line, #1792); zero until it sends one. Values outside [0, maximumLanes) are ignored.
    std::atomic_int lanes{0};
    int maximumLanes = 1;
    void emitLine(const QJsonObject& value);
    Error checkpoint(const QJsonObject& journal);
    void progress(const QString& phase, qint64 sent, qint64 total);
    using Run = std::function<QJsonObject(QJsonObject&, Error&, bool&)>;
    using Serve = std::function<void(const Run&)>;
    using SessionHost = std::function<void(const Serve&)>;
    int run(int argc, char** argv, const char* name, const char* manifest, bool (*initialize)(), const Run& run);
    // Supports both `--stdio` (one request) and `--session` (kept across an operation's calls).
    // `host` runs after QCoreApplication and `initialize()` so it can own a long-lived HTTP/TLS
    // client on the stack and pass its request handler to `serve(...)`.
    int runSession(int argc, char** argv, const char* name, const char* manifest, bool (*initialize)(), const SessionHost& host);
private:
    enum class Phase { WaitingBootstrap, Idle, Running, WaitingResultAck, ShuttingDown, Failed };
    QByteArray readLine(bool& eof, bool& tooLong);
    bool writeRawLine(const QJsonObject& value);
    void readControl();
    void readSessionInput(const QJsonObject& expectedBuild);
    qint64 maximumLine;
    QString prefix_;
    std::mutex controlMutex, outputMutex;
    std::condition_variable controlChanged;
    std::deque<QJsonObject> acks;
    bool parentGone = false;
    QElapsedTimer last_;
    // Session mode state (written during bootstrap or guarded by controlMutex).
    bool sessionMode_ = false;
    QString nonce_;
    std::atomic<quint64> activeSeq_{0};
    Phase phase_ = Phase::WaitingBootstrap;
    QJsonObject pendingRequest_;
    bool resultAcked_ = false;
    bool shutdownRequested_ = false;
    bool readerExited_ = false;
};
}
