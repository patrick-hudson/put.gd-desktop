// The resident's scroll.inspect view against a fake backend (#2708): what it
// says about the bar's Auto-scroll from the start of a capture to its stop.
// Also the notification a finished capture's warning becomes (ui/ScrollNotice.h).
#include "app/ScrollCaptureService.h"
#include "ui/ScrollNotice.h"
#include "fixtures/Waits.h"
#include <QJsonArray>
#include <QTemporaryDir>
#include <QtTest>

using namespace putgd;

namespace {
class FakeBackend final : public ScrollBackend {
public:
    QJsonObject capabilities() const override { return {{"available", true}, {"selection", "helper"}, {"maxHeight", 60000}}; }
    void setEventSink(Event sink) override { sink_ = std::move(sink); }
    void prepare(const QString&, const QJsonObject&, const QString&, Reply reply) override { reply({}, {{"state", "ready"}}); }
    void control(const QString&, const QString& command, const QJsonObject&, Reply reply) override {
        // Stop is held: the helper is still writing the image when a progress
        // it sent before reading the stop arrives.
        if (command == "stop") { stopReply = std::move(reply); return; }
        if (command == "cancel") { reply({}, {{"state", "cancelled"}}); return; }
        reply({}, {{"state", "capturing"}, {"driver", "user"}, {"paused", false}});
    }
    void discard(const QString&) override {}
    void send(const QJsonObject& e) { sink_(e); }
    Reply stopReply;
private:
    Event sink_;
};
}

class ScrollCaptureServiceTest : public QObject {
    Q_OBJECT
private slots:
    void progressAfterStopLeavesTheViewFinishing() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Settings settings;
        settings.archive.keepUploads = true;
        ScrollCaptureService::Host host;
        host.settings = [&] { return settings; };
        host.accept = [&](Operation& op) { op.id = QStringLiteral("scroll-2708"); op.settings = settings; return Error{}; };
        host.persist = [](const Operation&, std::function<void(Error)> done) { done({}); };
        host.observe = [](const Operation&) {};
        host.finish = [](Operation) {};
        ScrollCaptureService service(dir.path(), host);
        auto backend = std::make_unique<FakeBackend>();
        FakeBackend* fake = backend.get();
        service.setBackend(std::move(backend));
        const auto call = [&](const QString& cmd, const QJsonObject& p) {
            bool done = false;
            Error error;
            QJsonObject result;
            service.command(cmd, p, [&](Error e, QJsonObject r) { error = e; result = r; done = true; });
            [&] { QVERIFY2(putgd::test::waitFor([&] { return done; }), qPrintable(cmd)); }();
            return std::pair{error, result};
        };
        const auto [prepared, view] = call("prepare", {{"rect", QJsonArray{0, 0, 400, 400}}, {"driver", "user"}});
        QVERIFY2(!prepared, qPrintable(prepared.code));
        const QJsonObject id{{"id", view["id"]}};
        QVERIFY(!call("start", id).first);
        // From the start, before any progress: Auto-scroll is on offer and nothing is lost.
        auto inspect = call("inspect", id).second;
        QCOMPARE(inspect["state"].toString(), QStringLiteral("capturing"));
        QCOMPARE(inspect["autoScrollAvailable"].toBool(false), true);
        QCOMPARE(inspect["lostForGood"].toBool(true), false);
        const QJsonObject progress{{"id", view["id"]}, {"event", "progress"}, {"state", "following"}, {"driver", "user"}, {"paused", false},
                                   {"height", 1200}, {"placed", 3}, {"skipped", 0}, {"steps", 0}, {"pixelsPerNotch", 0},
                                   {"autoScrollAvailable", true}, {"lostForGood", false}};
        fake->send(progress);
        QVERIFY(putgd::test::waitFor([&] { return call("inspect", id).second["height"].toInt() == 1200; }));
        // Stop: the view is finishing and Auto-scroll is no longer on offer.
        service.command("stop", id, [](Error, QJsonObject) {});
        QVERIFY(putgd::test::waitFor([&] { return bool(fake->stopReply); }));
        inspect = call("inspect", id).second;
        QCOMPARE(inspect["state"].toString(), QStringLiteral("finishing"));
        QCOMPARE(inspect["autoScrollAvailable"].toBool(true), false);
        // A progress sent before the helper read the stop changes none of that.
        QJsonObject late = progress;
        late["height"] = 1300;
        fake->send(late);
        // The event reaches the service as a queued call: deliver it now.
        QCoreApplication::sendPostedEvents(&service, QEvent::MetaCall);
        inspect = call("inspect", id).second;
        QCOMPARE(inspect["state"].toString(), QStringLiteral("finishing"));
        QCOMPARE(inspect["autoScrollAvailable"].toBool(true), false);
        QCOMPARE(inspect["height"].toInt(), 1200);
        fake->stopReply({}, {{"state", "cancelled"}});
    }
    // A capture's warning is a notification only while notifications are on in
    // Settings (#2708): with them off it showed anyway, and on Plasma it stood
    // still inside the next captures' region.
    void warningsFollowTheNotificationsSetting() {
        for (const auto* reason : {"height_cap", "top_not_reached", "lost_track", "done", "found_again"}) {
            QVERIFY2(!scrollnotice::forWarning(QString::fromLatin1(reason), false), reason);
            QVERIFY2(scrollnotice::forWarning(QString::fromLatin1(reason), true), reason);
        }
        QCOMPARE(scrollnotice::forWarning(QStringLiteral("lost_track"), true)->code, QStringLiteral("scroll_lost_track"));
        QCOMPARE(scrollnotice::forWarning(QStringLiteral("lost_track"), true)->title, QStringLiteral("Scrolling capture incomplete"));
        QCOMPARE(scrollnotice::forWarning(QStringLiteral("height_cap"), true)->code, QStringLiteral("scroll_height_cap"));
    }
};

QTEST_GUILESS_MAIN(ScrollCaptureServiceTest)
#include "test_scroll_capture_service.moc"
