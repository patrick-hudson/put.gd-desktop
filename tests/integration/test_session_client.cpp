#include "client/SessionClient.h"
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPointer>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUuid>
#include <iterator>
#include <memory>
#include "fixtures/Waits.h"

using namespace putgd;
namespace {
QJsonObject envelope(const QJsonObject& request, const QJsonObject& result = {}) {
    return {{"schemaVersion", 1}, {"requestId", request["requestId"]}, {"ok", true},
            {"result", result}, {"error", Error{}.toJson()}};
}
QByteArray frame(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}
void respond(QLocalSocket* peer, const QJsonObject& request, const QJsonObject& result = {}) {
    peer->write(frame(envelope(request, result)));
    peer->disconnectFromServer();
}
class PeerServer : public QObject {
public:
    PeerServer() {
        server.setMaxPendingConnections(64);
        server.setListenBacklogSize(128);
        connect(&server, &QLocalServer::newConnection, this, [this] {
            while (auto* peer = server.nextPendingConnection()) {
                peers.append(peer);
                connect(peer, &QLocalSocket::readyRead, this, [this, peer] {
                    if (peer->property("handled").toBool()) return;
                    auto bytes = peer->property("request").toByteArray() + peer->readAll();
                    if (!bytes.contains('\n')) {
                        peer->setProperty("request", bytes);
                        return;
                    }
                    peer->setProperty("handled", true);
                    peer->setProperty("request", QByteArray{});
                    const auto request = QJsonDocument::fromJson(bytes).object();
                    requests.append(request);
                    if (onRequest) onRequest(peer, request);
                });
            }
        });
    }
    QString path() const { return directory.filePath("session.sock"); }
    bool listen() { return directory.isValid() && server.listen(path()); }

    QTemporaryDir directory;
    QLocalServer server;
    QList<QPointer<QLocalSocket>> peers;
    QList<QJsonObject> requests;
    std::function<void(QLocalSocket*, QJsonObject)> onRequest;
};
}
class SessionClientContract : public QObject {
    Q_OBJECT
private slots:


    void invalidReply_data() {
        QTest::addColumn<int>("variant");
        const char* names[] = {"malformed-json", "array", "wrong-schema", "string-schema",
            "wrong-id", "numeric-id", "missing-ok", "numeric-ok", "array-result", "missing-result",
            "missing-error", "string-error", "numeric-error-code", "missing-error-message",
            "array-error-details", "success-with-error", "failure-without-error", "duplicate-frame",
            "trailing-bytes"};
        for (int index = 0; index < int(std::size(names)); ++index)
            QTest::newRow(names[index]) << index;
    }
    void invalidReply() {
        QFETCH(int, variant);
        PeerServer server;
        QVERIFY(server.listen());
        server.onRequest = [variant](QLocalSocket* peer, const QJsonObject& request) {
            auto reply = envelope(request);
            auto error = Error{}.toJson();
            QByteArray raw;
            switch (variant) {
            case 0: raw = "{malformed-DO_NOT_ECHO_RAW\n"; break;
            case 1: raw = "[]\n"; break;
            case 2: reply["schemaVersion"] = 2; break;
            case 3: reply["schemaVersion"] = "1"; break;
            case 4: reply["requestId"] = "DO_NOT_ECHO_RAW"; break;
            case 5: reply["requestId"] = 42; break;
            case 6: reply.remove("ok"); break;
            case 7: reply["ok"] = 1; break;
            case 8: reply["result"] = QJsonArray{}; break;
            case 9: reply.remove("result"); break;
            case 10: reply.remove("error"); break;
            case 11: reply["error"] = "DO_NOT_ECHO_RAW"; break;
            case 12: error["code"] = 42; reply["error"] = error; break;
            case 13: error.remove("message"); reply["error"] = error; break;
            case 14: error["details"] = QJsonArray{}; reply["error"] = error; break;
            case 15: error["code"] = "unexpected"; reply["error"] = error; break;
            case 16: reply["ok"] = false; break;
            case 17: raw = frame(reply) + frame(reply); break;
            case 18: raw = frame(reply) + "DO_NOT_ECHO_RAW"; break;
            }
            peer->write(raw.isEmpty() ? frame(reply) : raw);
            peer->disconnectFromServer();
        };
        SessionClient client(server.path());
        int callbacks = 0;
        Error error;
        client.request("settings.save", {{"marker", "DO_NOT_ECHO_RAW"}}, this,
            [&](Error e, QJsonObject result) {
                ++callbacks; error = e; QVERIFY(result.isEmpty());
            });
        QCOMPARE(callbacks, 0);
        PUTGD_TRY_COMPARE(callbacks, 1);
        QCOMPARE(error.code, QString("invalid_response"));
        QVERIFY(error.details["outcomeUnknown"].toBool());
        QVERIFY(!frame(error.toJson()).contains("DO_NOT_ECHO_RAW"));
        putgd::test::settle(20);
        PUTGD_TRY_COMPARE(callbacks, 1);
        PUTGD_TRY_COMPARE(server.requests.size(), 1);
    }

    void responseLimit_data() {
        QTest::addColumn<bool>("oversized");
        QTest::newRow("exactly-16-MiB") << false;
        QTest::newRow("over-16-MiB") << true;
    }
    void responseLimit() {
        QFETCH(bool, oversized);
        PeerServer server;
        QVERIFY(server.listen());
        server.onRequest = [oversized](QLocalSocket* peer, const QJsonObject& request) {
            auto reply = envelope(request, {{"text", ""}});
            constexpr qsizetype limit = 16 * 1024 * 1024;
            const auto length = limit - frame(reply).size() + (oversized ? 1 : 0);
            reply["result"] = QJsonObject{{"text", QString(length, QChar('x'))}};
            const auto bytes = frame(reply);
            QCOMPARE(bytes.size(), limit + (oversized ? 1 : 0));
            peer->write(bytes);
            peer->disconnectFromServer();
        };
        SessionClient client(server.path());
        Error error;
        int callbacks = 0;
        qsizetype resultLength = 0;
        client.request("history.detail", {}, this, [&](Error e, QJsonObject result) {
            ++callbacks; error = e; resultLength = result["text"].toString().size();
        });
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(callbacks, 1, 5000);
        if (oversized) {
            QCOMPARE(error.code, QString("invalid_response"));
            QVERIFY(error.details["outcomeUnknown"].toBool());
            QCOMPARE(resultLength, 0);
        } else {
            QVERIFY(!error);
            QVERIFY(resultLength > 15 * 1024 * 1024);
        }
        putgd::test::settle(20);
        PUTGD_TRY_COMPARE(callbacks, 1);
    }


    void oversizeRequestFailsAsynchronouslyWithoutConnecting() {
        PeerServer server;
        QVERIFY(server.listen());
        SessionClient client(server.path());
        int callbacks = 0;
        Error error;
        client.request("settings.save", {{"data", QString(1024 * 1024, QChar('x'))}}, this,
            [&](Error e, QJsonObject result) { ++callbacks; error = e; QVERIFY(result.isEmpty()); });
        QCOMPARE(callbacks, 0);
        PUTGD_TRY_COMPARE(callbacks, 1);
        QCOMPARE(error.code, QString("request_too_large"));
        QVERIFY(!error.details.contains("outcomeUnknown"));
        QVERIFY(server.peers.isEmpty());
    }


    void lostReplyMakesMutationUnknownWithoutRetry_data() {
        QTest::addColumn<bool>("partialReply");
        QTest::newRow("no-reply") << false;
        QTest::newRow("incomplete-reply") << true;
    }
    void lostReplyMakesMutationUnknownWithoutRetry() {
        QFETCH(bool, partialReply);
        PeerServer server;
        QVERIFY(server.listen());
        server.onRequest = [partialReply](QLocalSocket* peer, const QJsonObject&) {
            if (partialReply) peer->write("{\"schemaVersion\":1");
            peer->disconnectFromServer();
        };
        SessionClient client(server.path());
        Error error;
        int callbacks = 0;
        client.request("action.invoke", {{"action", "clipboard"}}, this,
            [&](Error e, QJsonObject result) { ++callbacks; error = e; QVERIFY(result.isEmpty()); });
        PUTGD_TRY_COMPARE(callbacks, 1);
        QCOMPARE(error.code, QString("client_unavailable"));
        QVERIFY(error.details["outcomeUnknown"].toBool());
        putgd::test::settle(100);
        PUTGD_TRY_COMPARE(callbacks, 1);
        PUTGD_TRY_COMPARE(server.requests.size(), 1);
        PUTGD_TRY_COMPARE(server.peers.size(), 1);
    }

    void receiverDeathAndAbandonSuppressDelivery_data() {
        QTest::addColumn<bool>("destroyReceiver");
        QTest::newRow("receiver-destruction") << true;
        QTest::newRow("explicit-abandon") << false;
    }
    void receiverDeathAndAbandonSuppressDelivery() {
        QFETCH(bool, destroyReceiver);
        PeerServer server;
        QVERIFY(server.listen());
        SessionClient client(server.path());
        auto receiver = std::make_unique<QObject>();
        int callbacks = 0;
        const auto id = client.request("action.invoke", {{"action", "clipboard"}}, receiver.get(),
            [&](Error, QJsonObject) { ++callbacks; });
        PUTGD_TRY_COMPARE(server.requests.size(), 1);
        if (destroyReceiver) receiver.reset();
        else client.abandon(id);
        PUTGD_TRY_COMPARE(server.peers.front()->state(), QLocalSocket::UnconnectedState);
        putgd::test::settle(30);
        PUTGD_TRY_COMPARE(callbacks, 0);
        PUTGD_TRY_COMPARE(server.requests.size(), 1); // No operation.cancel or other follow-up was sent.
        server.onRequest = [](QLocalSocket* peer, const QJsonObject& request) { respond(peer, request); };
        client.request("capabilities", {}, this, [&](Error error, QJsonObject) {
            QVERIFY(!error); ++callbacks;
        });
        PUTGD_TRY_COMPARE(callbacks, 1);
    }

    void queuedFailuresCanBeAbandonedAndReceiverDestroyed() {
        PeerServer server;
        QVERIFY(server.listen());
        SessionClient client(server.path());
        int callbacks = 0;
        const auto beforeConnection = client.request("capabilities", {}, this,
            [&](Error, QJsonObject) { ++callbacks; });
        client.abandon(beforeConnection);
        const QJsonObject large{{"data", QString(1024 * 1024, QChar('x'))}};
        const auto id = client.request("settings.save", large, this,
            [&](Error, QJsonObject) { ++callbacks; });
        client.abandon(id);
        auto receiver = std::make_unique<QObject>();
        client.request("settings.save", large, receiver.get(),
            [&](Error, QJsonObject) { ++callbacks; });
        receiver.reset();
        putgd::test::settle(30);
        PUTGD_TRY_COMPARE(callbacks, 0);
        PUTGD_TRY_VERIFY(server.peers.isEmpty());
    }

    void clientDestructionStopsPendingDelivery() {
        PeerServer server;
        QVERIFY(server.listen());
        auto client = std::make_unique<SessionClient>(server.path());
        int callbacks = 0;
        client->request("operation.inspect", {}, this, [&](Error, QJsonObject) { ++callbacks; });
        PUTGD_TRY_COMPARE(server.requests.size(), 1);
        client.reset();
        PUTGD_TRY_COMPARE(server.peers.front()->state(), QLocalSocket::UnconnectedState);
        putgd::test::settle(30);
        PUTGD_TRY_COMPARE(callbacks, 0);
    }

    void clientDestructionWithOwnedReceiver_data() {
        QTest::addColumn<bool>("useChild");
        QTest::newRow("client-is-receiver") << false;
        QTest::newRow("child-is-receiver") << true;
    }
    void clientDestructionWithOwnedReceiver() {
        QFETCH(bool, useChild);
        PeerServer server;
        QVERIFY(server.listen());
        auto client = std::make_unique<SessionClient>(server.path());
        QObject* receiver = useChild ? new QObject(client.get()) : client.get();
        int callbacks = 0;
        client->request("operation.inspect", {}, receiver, [&](Error, QJsonObject) { ++callbacks; });
        PUTGD_TRY_COMPARE(server.requests.size(), 1);
        client.reset();
        PUTGD_TRY_COMPARE(server.peers.front()->state(), QLocalSocket::UnconnectedState);
        putgd::test::settle(30);
        PUTGD_TRY_COMPARE(callbacks, 0);
    }

    void callbackMayDeleteClient() {
        PeerServer server;
        QVERIFY(server.listen());
        server.onRequest = [](QLocalSocket* peer, const QJsonObject& request) { respond(peer, request); };
        auto client = std::make_unique<SessionClient>(server.path());
        int callbacks = 0;
        client->request("capabilities", {}, client.get(), [&](Error error, QJsonObject) {
            QVERIFY(!error); ++callbacks; client.reset();
        });
        PUTGD_TRY_COMPARE(callbacks, 1);
        QVERIFY(!client);
        putgd::test::settle(30);
        PUTGD_TRY_COMPARE(callbacks, 1);
    }

    void recordingAndScrollDeadlinesOutlastCapabilityProbe() {
        QVERIFY(SessionClient::deadlineMs("action.invoke") >= scrollPrepareReplyMs + 15000);
        QVERIFY(SessionClient::deadlineMs("scroll.prepare") >= scrollPrepareReplyMs + 15000);
        QVERIFY(SessionClient::deadlineMs("recording.prepare") >= recordingProbeReplyMs + 15000);
        QVERIFY(SessionClient::deadlineMs("recording.capabilities") >= recordingProbeReplyMs + 15000);
        QVERIFY(SessionClient::deadlineMs("recording.microphones") >= recordingProbeReplyMs + 15000);
        QVERIFY(SessionClient::deadlineMs("recording.stop") >= recordingStopReplyMs + 15000);
        QVERIFY(SessionClient::deadlineMs("scroll.capabilities") >= recordingStopReplyMs + 15000);
    }
};
QTEST_GUILESS_MAIN(SessionClientContract)
#include "test_session_client.moc"
