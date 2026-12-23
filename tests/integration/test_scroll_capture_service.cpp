// The resident's scroll.inspect view against a fake backend (#2708): what it
// says about the bar's Auto-scroll from the start of a capture to its stop.
// Also the notification a finished capture's warning becomes (ui/ScrollNotice.h).
#include "app/ScrollCaptureService.h"
#include "ui/ScrollNotice.h"
#include "fixtures/Waits.h"
#include <QCryptographicHash>
#include <QImage>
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
        // From the start, before any progress: Auto-scroll is on offer.
        auto inspect = call("inspect", id).second;
        QCOMPARE(inspect["state"].toString(), QStringLiteral("capturing"));
        QCOMPARE(inspect["autoScrollAvailable"].toBool(false), true);
        const QJsonObject progress{{"id", view["id"]}, {"event", "progress"}, {"state", "following"}, {"driver", "user"}, {"paused", false},
                                   {"height", 1200}, {"placed", 3}, {"skipped", 0}, {"steps", 0}, {"pixelsPerNotch", 0},
                                   {"autoScrollAvailable", true}};
        fake->send(progress);
        QVERIFY(putgd::test::waitFor([&] { return call("inspect", id).second["height"].toInt() == 1200; }));
        // Why the page is lost, where it is known (#3674): only while it is.
        QJsonObject lost = progress;
        lost["state"] = "lost";
        lost["lostBy"] = "video";
        fake->send(lost);
        QVERIFY(putgd::test::waitFor([&] { return call("inspect", id).second["activity"] == "lost"; }));
        QCOMPARE(call("inspect", id).second["lostBy"].toString(), QStringLiteral("video"));
        fake->send(progress);
        QVERIFY(putgd::test::waitFor([&] { return call("inspect", id).second["activity"] == "following"; }));
        QVERIFY(!call("inspect", id).second.contains("lostBy"));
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
        for (const auto* reason : {"height_cap", "top_not_reached", "lost_track", "done", "found_again", "mismatch", "wrong_order"}) {
            QVERIFY2(!scrollnotice::forWarning(QString::fromLatin1(reason), false), reason);
            QVERIFY2(scrollnotice::forWarning(QString::fromLatin1(reason), true), reason);
        }
        QCOMPARE(scrollnotice::forWarning(QStringLiteral("lost_track"), true)->code, QStringLiteral("scroll_lost_track"));
        QCOMPARE(scrollnotice::forWarning(QStringLiteral("lost_track"), true)->title, QStringLiteral("Scrolling capture incomplete"));
        QCOMPARE(scrollnotice::forWarning(QStringLiteral("height_cap"), true)->code, QStringLiteral("scroll_height_cap"));
        QCOMPARE(scrollnotice::forWarning(QStringLiteral("mismatch"), true)->code, QStringLiteral("scroll_mismatch"));
        QCOMPARE(scrollnotice::forWarning(QStringLiteral("mismatch"), true)->title, QStringLiteral("Scrolling capture may have gaps"));
        QCOMPARE(scrollnotice::forWarning(QStringLiteral("wrong_order"), true)->code, QStringLiteral("scroll_wrong_order"));
        QCOMPARE(scrollnotice::forWarning(QStringLiteral("wrong_order"), true)->title, QStringLiteral("Scrolling capture may be out of order"));
    }
    // An image that did not show what the page showed at the same place
    // (#2828, #2819) is kept as it is, and the person is asked to check it.
    void anImageThatDoesNotFitThePageSaysSo_data() {
        QTest::addColumn<QJsonObject>("extra");
        QTest::addColumn<QString>("note");  // "" for none, "refused" for no image
        QTest::addColumn<QString>("reason");
        const QString check = QStringLiteral("Parts of this image may be missing or repeated, so check it against the page.");
        const QString lost = QStringLiteral("Lost track of the page before finishing. The image ends where it last matched.");
        const QString again = QStringLiteral("Lost track of the page once while scrolling. Check the image for missing sections.");
        const QString cap = QStringLiteral("Stopped at 30,000 px. The page continues below.");
        const QString idle = QStringLiteral("Finished by itself after 10 minutes without scrolling.");
        QTest::newRow("missing") << QJsonObject{} << QString() << QString();
        QTest::newRow("none") << QJsonObject{{"mismatched", 0}} << QString() << QString();
        QTest::newRow("one") << QJsonObject{{"mismatched", 1}} << check << QStringLiteral("mismatch");
        QTest::newRow("at the idle bound") << QJsonObject{{"mismatched", 1}, {"noteCode", "idle"}} << idle + ' ' + check << QStringLiteral("mismatch");
        QTest::newRow("lost at the end") << QJsonObject{{"mismatched", 2}, {"endReason", "lost_track"}, {"endedLost", true}, {"truncated", true}}
                                         << lost + ' ' + check << QStringLiteral("lost_track");
        // A video that fills the first screen (#3674): what to do instead, and nothing else is taken for a reason.
        const QString video = QStringLiteral("put.gd can't follow a page while a video fills the screen. Scroll below the video and start a new capture.");
        const QJsonObject ended{{"endReason", "lost_track"}, {"endedLost", true}, {"truncated", true}};
        const auto lostBy = [](QJsonObject to, const QJsonValue& what) { to["lostBy"] = what; return to; };
        QTest::newRow("lost to a video") << lostBy(ended, "video") << video << QStringLiteral("lost_track");
        QTest::newRow("refused lostBy") << lostBy(ended, "wind") << QStringLiteral("refused") << QString();
        QTest::newRow("refused lostBy, not lost") << lostBy({}, "video") << QStringLiteral("refused") << QString();
        QTest::newRow("height cap") << QJsonObject{{"mismatched", 1}, {"endReason", "height_cap"}, {"truncated", true}} << cap + ' ' + check << QStringLiteral("height_cap");
        QTest::newRow("found again") << QJsonObject{{"mismatched", 1}, {"foundAgain", 1}} << again << QStringLiteral("found_again");
        // Screens that may be in the wrong order (#2804): the note says that, and not that rows are missing.
        const QString order = QStringLiteral("Parts of this image may be in the wrong order, so check it against the page.");
        QTest::newRow("no order") << QJsonObject{{"orderUnsure", 0}} << QString() << QString();
        QTest::newRow("order") << QJsonObject{{"orderUnsure", 1}} << order << QStringLiteral("wrong_order");
        QTest::newRow("order and mismatch") << QJsonObject{{"orderUnsure", 1}, {"mismatched", 1}} << order << QStringLiteral("wrong_order");
        QTest::newRow("order, found again") << QJsonObject{{"orderUnsure", 2}, {"foundAgain", 1}} << again + ' ' + order << QStringLiteral("found_again");
        QTest::newRow("order, height cap") << QJsonObject{{"orderUnsure", 1}, {"endReason", "height_cap"}, {"truncated", true}} << cap + ' ' + order << QStringLiteral("height_cap");
        for (const char* key : {"mismatched", "orderUnsure"})
            for (const QJsonValue bad : {QJsonValue(-1), QJsonValue(1.5), QJsonValue("1"), QJsonValue(true), QJsonValue(1e12)})
                QTest::newRow(qPrintable(QStringLiteral("refused %1 %2").arg(QLatin1String(key), bad.toVariant().toString()))) << QJsonObject{{key, bad}} << QStringLiteral("refused") << QString();
    }
    void anImageThatDoesNotFitThePageSaysSo() {
        QFETCH(QJsonObject, extra);
        QFETCH(QString, note);
        QFETCH(QString, reason);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Settings settings;
        settings.archive.keepUploads = true;
        ScrollCaptureService::Host host;
        std::optional<Operation> admitted, finished;
        host.settings = [&] { return settings; };
        host.accept = [&](Operation& op) { op.id = QStringLiteral("scroll-2828"); op.settings = settings; return Error{}; };
        host.persist = [](const Operation&, std::function<void(Error)> done) { done({}); };
        host.observe = [](const Operation&) {};
        host.finish = [&](Operation op) { finished = op; };
        host.admit = [&](Operation op, ClipboardPayload, std::function<void()> done) { admitted = op; done(); };
        ScrollCaptureService service(dir.path(), host);
        auto backend = std::make_unique<FakeBackend>();
        FakeBackend* fake = backend.get();
        service.setBackend(std::move(backend));
        QStringList warnings;
        connect(&service, &ScrollCaptureService::warning, &service, [&](const QString&, const QString& message, const QString& why) { warnings = {message, why}; });
        QJsonObject view;
        bool started = false;
        service.command("prepare", {{"rect", QJsonArray{0, 0, 64, 64}}, {"driver", "user"}, {"maxHeight", 30000}}, [&](Error, QJsonObject r) {
            view = r;
            service.command("start", {{"id", r["id"]}}, [&](Error e, QJsonObject) { started = !e; });
        });
        QVERIFY(putgd::test::waitFor([&] { return started; }));
        QImage image(64, 128, QImage::Format_RGB32);
        image.fill(Qt::white);
        const QString path = dir.path() + '/' + view["id"].toString() + "/scroll.png";
        QVERIFY(image.save(path));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray bytes = file.readAll();
        QJsonObject result{{"id", view["id"]}, {"event", "finished"}, {"path", path}, {"bytes", double(bytes.size())},
                           {"sha256", QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())},
                           {"width", 64}, {"height", 128}, {"endReason", "done"}, {"truncated", false}, {"appliedMaxHeight", 30000},
                           {"scrolledBy", "user"}, {"framesPlaced", 3}, {"framesSkipped", 0}, {"endedLost", false}, {"reachedEnd", false}, {"foundAgain", 0}};
        for (auto i = extra.begin(); i != extra.end(); ++i) result[i.key()] = i.value();
        fake->send(result);
        QVERIFY(putgd::test::waitFor([&] { return admitted || finished; }));
        QJsonObject after;
        service.command("inspect", {{"id", view["id"]}}, [&](Error, QJsonObject r) { after = r; });
        QVERIFY(putgd::test::waitFor([&] { return !after.isEmpty(); }));
        if (note == QLatin1String("refused")) {
            QVERIFY(!admitted);
            QCOMPARE(finished->error.code, QStringLiteral("scroll_output_invalid"));
            return;
        }
        QVERIFY2(admitted, qPrintable(finished ? finished->error.code : QString()));
        QCOMPARE(admitted->note, note);
        QCOMPARE(after["note"].toString(), note);
        QCOMPARE(after["mismatched"].toInt(-1), extra["mismatched"].toInt());
        QCOMPARE(after["orderUnsure"].toInt(-1), extra["orderUnsure"].toInt());
        QCOMPARE(after["endReason"], result["endReason"]);
        QCOMPARE(after["truncated"], result["truncated"]);
        QCOMPARE(after["lostBy"], result["lostBy"]);
        QCOMPARE(warnings, note.isEmpty() ? QStringList{} : (QStringList{note, reason}));
    }
};

QTEST_GUILESS_MAIN(ScrollCaptureServiceTest)
#include "test_scroll_capture_service.moc"
