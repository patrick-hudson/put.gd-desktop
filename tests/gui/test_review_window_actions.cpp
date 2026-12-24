#include "fixtures/GopClip.h"
#include "record/ClipExporter.h"
#include "record/Annotation.h"
#include "record/ReviewPanel.h"
#include "ui/ScreenFit.h"
#include "ui/Ui.h"
#include "ui/FileDialog.h"
#include "record/Filmstrip.h"
#include "record/FilmstripTimeline.h"
#include "record/Overlays.h"
#include "record/ReviewWindow.h"
#include "record/ScrollBar.h"
#include "ui/Fonts.h"
#include "ui/Theme.h"
#include "fixtures/Waits.h"
#include <QAccessible>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QFileDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QSet>
#include <QShortcut>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTimer>
#include <QScopeGuard>
#include <QScreen>
#include <QSignalSpy>
#include <QToolButton>
#include <QToolTip>
#include <QWheelEvent>
#include <QWindow>
#include <optional>

using namespace putgd;
using namespace putgd::record;

namespace {
constexpr qint64 duration = 12000000;
ReviewWindow::Options options() {
    ReviewWindow::Options o;
    o.workingClip = QStringLiteral("/nonexistent/putgd-review-test.mkv");
    o.durationUs = duration;
    o.destination = "Project archive";
    o.sharingMode = "share";
    o.links = true;
    o.uploadSummary = "Upload to Project archive · Shared link";
    o.canvas = QSize(1280, 720);
    o.formats = QStringList{"mp4", "webm", "gif"};
    o.codecs = QJsonObject{{"mp4", QJsonArray{"h264", "h265"}}, {"webm", QJsonArray{"vp9"}}};
    return o;
}
RecordingConfig config() { RecordingConfig c; c.format = "mp4"; c.codec = "h264"; c.fps = 30; return c; }
RecordingMask mask(const QString& id, const QString& kind, qint64 start, qint64 end) {
    RecordingMask m;
    m.id = id;
    m.kind = kind;
    m.rect = QRect(100, 80, 320, 120);
    m.start = start;
    m.end = end;
    return m;
}
RecordingEdit twoMasks(quint64 revision = 3) {
    RecordingEdit e;
    e.revision = revision;
    e.masks = {mask("m-blur", "blur", 1000000, 6000000), mask("m-solid", "solid", 4000000, 10000000)};
    return e;
}
// The last proposal's single command.
QJsonObject proposed(const QSignalSpy& spy) { return spy.last().at(1).toJsonArray().first().toObject(); }
void drag(QWidget* w, QPoint from, QPoint to) {
    QTest::mousePress(w, Qt::LeftButton, {}, from);
    QMouseEvent move(QEvent::MouseMove, QPointF(to), w->mapToGlobal(QPointF(to)), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(w, &move);
    QTest::mouseRelease(w, Qt::LeftButton, {}, to);
}
// Ctrl+Enter, as its window shortcut fires it.
void ctrlEnter(ReviewWindow& window) {
    for (auto* shortcut : window.findChildren<QShortcut*>())
        if (shortcut->key() == QKeySequence(Qt::CTRL | Qt::Key_Return)) { emit shortcut->activated(); return; }
    QFAIL("no Ctrl+Enter shortcut");
}
// A left release delivered at once (no event-loop turn), inside the button or at `at`.
void releaseNow(QWidget* button, std::optional<QPoint> at = std::nullopt) {
    const QPointF p = at ? QPointF(*at) : button->rect().center();
    QMouseEvent release(QEvent::MouseButtonRelease, p, button->mapToGlobal(p), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(button, &release);
}
// A right press and release on the button while the left button is held (U4).
void rightClickWhileHeld(QWidget* button) {
    const QPointF at = button->rect().center();
    QMouseEvent press(QEvent::MouseButtonPress, at, button->mapToGlobal(at), Qt::RightButton, Qt::LeftButton | Qt::RightButton, Qt::NoModifier);
    QApplication::sendEvent(button, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, at, button->mapToGlobal(at), Qt::RightButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(button, &release);
}
// The wheel as Qt 6.12.1 sends it on Wayland (QWaylandInputDevice::Pointer::flushScrollEvent). Since qtbase 4637e1a53a5a a mouse
// wheel carries pixels too: labwc passes on libinput's 15 for one notch of 120. Only the source still tells it from a trackpad.
void wheel(QWidget* w, QPoint at, QPoint pixels, QPoint angle, Qt::KeyboardModifiers mods, Qt::ScrollPhase phase, Qt::MouseEventSource source) {
    QWheelEvent event(QPointF(at), w->mapToGlobal(QPointF(at)), pixels, angle, Qt::NoButton, mods, phase, false, source);
    QApplication::sendEvent(w, &event);
}
void mouseWheel(QWidget* w, QPoint at, int angle, int pixels, Qt::KeyboardModifiers mods = {}) {
    wheel(w, at, {0, pixels}, {0, angle}, mods, Qt::NoScrollPhase, Qt::MouseEventNotSynthesized);
}
// Two fingers: a begin and an end without a distance, and 12 of angle for each pixel in between.
void trackpad(QWidget* w, QPoint at, const QList<int>& pixels, Qt::KeyboardModifiers mods = {}, bool lift = true) {
    wheel(w, at, {}, {}, mods, Qt::ScrollBegin, Qt::MouseEventNotSynthesized);
    for (const int y : pixels) wheel(w, at, {0, y}, {0, y * 12}, mods, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem);
    if (lift) wheel(w, at, {}, {}, mods, Qt::ScrollEnd, Qt::MouseEventSynthesizedBySystem);
}
void doubleClickTail(QWidget* button) {
    const QPointF at = button->rect().center();
    QMouseEvent second(QEvent::MouseButtonDblClick, at, button->mapToGlobal(at), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(button, &second);
    // Whatever the first release queued runs before the second release.
    QCoreApplication::processEvents();
    releaseNow(button);
}
QJsonObject answer(quint64 proposal, const QString& refusedCode = {}) {
    QJsonObject a{{"proposal", double(proposal)}};
    if (!refusedCode.isEmpty()) a["refused"] = QJsonObject{{"code", refusedCode}, {"message", "You can add at most 64 covers"}, {"revision", 2}};
    return a;
}
}

class ReviewWindowTest : public QObject {
    Q_OBJECT
    QFont baselineFont_;
    Theme::Scheme baselineScheme_;
    static FilmstripTimeline* timeline(ReviewWindow& w) { return w.findChild<FilmstripTimeline*>("timeline"); }
private slots:
    // #3042: made while the small screen is the main one and opened on a large one, the review has its full size;
    // on the small one it fits.
    void opensWholeOnTheLargerScreen() {
        const auto anyScreen = qScopeGuard([] { Ui::setScreenRoomOverride({}); });
        Ui::setScreenRoomOverride({1000, 640});
        ReviewWindow review(options(), config());
        review.show();
        QCOMPARE(review.size(), QSize(1000, 640));
        Ui::setScreenRoomOverride({1896, 1032});
        emit review.windowHandle()->screenChanged(review.screen());
        QCOMPARE(review.size(), ReviewWindow::defaultSize());
    }
    // #3045: Fit shows the whole picture above the playback bar on 1280x720 and 1366x768 at 150% and in the
    // smallest window on a large screen, also with the rows that sound or a selected blur adds.
    void fitShowsTheWholePictureInASmallWindow_data() {
        QTest::addColumn<QSize>("room");
        QTest::addColumn<bool>("sound");
        for (const bool sound : {false, true}) {
            const QByteArray with = sound ? ", with sound" : "";
            QTest::newRow(("1280x720 at 150%" + with).constData()) << QSize(829, 432) << sound;
            QTest::newRow(("1366x768 at 150%" + with).constData()) << QSize(886, 464) << sound;
            QTest::newRow(("smallest window" + with).constData()) << QSize(1896, 1032) << sound;
        }
    }
    void fitShowsTheWholePictureInASmallWindow() {
        QFETCH(QSize, room);
        QFETCH(bool, sound);
        const auto anyScreen = qScopeGuard([] { Ui::setScreenRoomOverride({}); });
        Ui::setScreenRoomOverride(room);
        QTemporaryDir dir;
        auto o = options();
        o.workingClip = dir.filePath("small.mkv");  // without a clip, the preview's error adds a row at any moment
        o.durationUs = 1000000;
        o.audioRecorded = sound;
        QVERIFY(test::gopclip::write(o.workingClip, 1, o.canvas.width(), o.canvas.height()));
        ReviewWindow review(o, config());
        review.show();
        QVERIFY(putgd::test::waitForWindowExposed(&review));
        review.resize(1, 1);
        auto* view = review.findChild<FrameView*>("frame");
        QVERIFY(view);
        const auto covered = [&] {
            QCoreApplication::processEvents();
            const QRect picture(view->mapTo(&review, view->imageRect().topLeft()), view->imageRect().size());
            for (auto* other : review.findChildren<QWidget*>(Qt::FindDirectChildrenOnly))
                if (other != view && !other->isAncestorOf(view) && other->isVisible() && !other->isWindow() && other->geometry().intersects(picture)) return other->objectName() + " covers the picture";
            return QString();
        };
        QCOMPARE(covered(), QString());
        QVERIFY2(view->imageRect().height() >= 10, qPrintable(QString::number(view->imageRect().height())));
        // The blur's row can take the last of the room on the smallest screens. What is left is still never covered.
        RecordingEdit edit;
        edit.revision = 2;
        edit.masks = {mask("cover", sound ? "solid" : "blur", 0, 1000000)};
        review.setEdit(edit);
        QVERIFY(review.drive({{"action", "selectMask"}, {"maskId", "cover"}}).code.isEmpty());
        QCOMPARE(covered(), QString());
    }
    // #3336: on a small screen the picture keeps nearly a third of the window while a cover is drawn and adjusted.
    // The timeline gives up the room: it shows the lane being worked on, and scrolling reaches the others.
    void thePictureComesFirstInASmallWindow_data() { fitShowsTheWholePictureInASmallWindow_data(); }
    void thePictureComesFirstInASmallWindow() {
        QFETCH(QSize, room);
        QFETCH(bool, sound);
        const auto anyScreen = qScopeGuard([] { Ui::setScreenRoomOverride({}); });
        Ui::setScreenRoomOverride(room);
        QTemporaryDir dir;
        auto o = options();
        o.workingClip = dir.filePath("small.mkv");
        o.durationUs = 1000000;
        o.audioRecorded = sound;
        QVERIFY(test::gopclip::write(o.workingClip, 1, o.canvas.width(), o.canvas.height()));
        ReviewWindow review(o, config());
        review.show();
        QVERIFY(putgd::test::waitForWindowExposed(&review));
        review.resize(1, 1);
        QCoreApplication::processEvents();
        auto* view = review.findChild<FrameView*>("frame");
        auto* strip = timeline(review);
        auto* prompt = review.findChild<QWidget*>("placementBanner");
        auto* title = review.findChild<QLabel*>("reviewPanelTitle");
        QVERIFY(view && strip && prompt);
        QStringList wrong;
        const auto check = [&](const char* when, double share) {
            QCoreApplication::processEvents();
            const int got = view->imageRect().height(), least = int(share * std::min(review.height(), 540));
            if (got < least) wrong << QStringLiteral("%1: %2 px of %3, not %4").arg(QString::fromLatin1(when)).arg(got).arg(review.height()).arg(least);
        };
        check("open", 0.28);
        // On Wayland the desktop's panel can lie over the window's last pixels, so the buttons keep clear of them.
        for (const char* name : {"saveCopy", "upload"}) {
            auto* button = review.findChild<QWidget*>(name);
            QVERIFY(button && button->isVisible());
            const int below = review.height() - button->mapTo(&review, QPoint(0, button->height())).y();
            QVERIFY2(below >= 10, qPrintable(QStringLiteral("%1 px below %2").arg(below).arg(QString::fromLatin1(name))));
        }
        RecordingEdit edit;
        edit.revision = 2;
        for (const char* kind : {"armRedact", "armBlur"}) {
            QVERIFY(review.drive({{"action", kind}}).code.isEmpty());
            check(kind, 0.28);
            QVERIFY(prompt->isVisible());
            // Placed, the cover is selected with its controls in reach, and the tool stays armed for the next one.
            const QString id = QStringLiteral("c%1").arg(edit.revision);
            edit.masks.append(mask(id, kind == QByteArray("armBlur") ? "blur" : "solid", 0, 1000000));
            ++edit.revision;
            review.setEdit(edit);
            QVERIFY(review.drive({{"action", "selectMask"}, {"maskId", id}}).code.isEmpty());
            check("placed", 0.28);
            title = review.findChild<QLabel*>("reviewPanelTitle");
            QVERIFY(title && title->isVisible());
            QVERIFY(!strip->coverBarRect(id).isEmpty());
        }
        // The warning about the selected blur has a row of its own once no tool is armed.
        QVERIFY(review.drive({{"action", "cancelPlacement"}}).code.isEmpty());
        QVERIFY(review.findChild<QWidget*>("blurWarning")->isVisible());
        check("selected blur", 0.19);
        // A cover on every lane: the one selected shows, and the lanes scroll to the others.
        for (int i = 0; i < 4; ++i) edit.masks.append(mask(QStringLiteral("more%1").arg(i), "solid", 0, 1000000));
        ++edit.revision;
        review.setEdit(edit);
        for (const auto& cover : std::as_const(edit.masks)) {
            QVERIFY(review.drive({{"action", "selectMask"}, {"maskId", cover.id}}).code.isEmpty());
            QCoreApplication::processEvents();
            const QRect bar = strip->coverBarRect(cover.id);
            QVERIFY2(!bar.isEmpty() && strip->rect().contains(bar) && !bar.intersects(strip->stripRect()), qPrintable(cover.id));
        }
        QVERIFY(strip->maxLaneScroll() > 0);
        QVERIFY(review.drive({{"action", "scrollLanes"}, {"offset", 0}}).code.isEmpty());
        QVERIFY(!strip->coverBarRect(edit.masks.first().id).isEmpty());
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join("; ")));
    }
    // Whatever the height, arming a tool never resizes the timeline under the pointer, and the divider shows only where it can move something.
    void armingNeverMovesTheTimeline() {
        for (const bool sound : {false, true}) {
            auto o = options();
            o.audioRecorded = sound;
            ReviewWindow review(o, config());
            review.setMinimumSize(640, 400);
            review.show();
            QVERIFY(putgd::test::waitForWindowExposed(&review));
            auto* view = review.findChild<FrameView*>("frame");
            auto* divider = review.findChild<QWidget*>("timelineDivider");
            for (int height = 440; height <= 760; height += 8) {
                review.resize(829, height);
                QCoreApplication::processEvents();
                const QRect line = timeline(review)->geometry(), stage = view->geometry();
                const auto where = QStringLiteral("height %1, sound %2").arg(review.height()).arg(sound);
                QVERIFY2(divider->isVisible() ? line.height() == timeline(review)->defaultHeight() : line.height() <= timeline(review)->defaultHeight(), qPrintable(where));
                QVERIFY(review.drive({{"action", "armRedact"}}).code.isEmpty());
                QCoreApplication::processEvents();
                QCOMPARE(timeline(review)->geometry(), line);
                if (!divider->isVisible()) QCOMPARE(view->geometry(), stage);
                QVERIFY(review.drive({{"action", "cancelPlacement"}}).code.isEmpty());
                QCoreApplication::processEvents();
            }
        }
    }
    // A timeline made higher in a large window is low in a small one, where the divider can't make it low again, and high afterwards.
    void aHighTimelineGivesWayInASmallWindow() {
        ReviewWindow review(options(), config());
        review.setMinimumSize(640, 400);
        review.show();
        QVERIFY(putgd::test::waitForWindowExposed(&review));
        review.resize(1440, 900);
        QVERIFY(review.drive({{"action", "timelineHeight"}, {"lanes", 6}}).code.isEmpty());
        const int high = timeline(review)->height();
        QVERIFY(high > timeline(review)->defaultHeight());
        for (int height = 440; height <= 700; height += 10) {
            review.resize(1440, height);
            QCoreApplication::processEvents();
            if (!review.findChild<QWidget*>("timelineDivider")->isVisible()) QVERIFY2(timeline(review)->height() <= timeline(review)->defaultHeight(), qPrintable(QString::number(height)));
        }
        review.resize(1440, 900);
        QCoreApplication::processEvents();
        QCOMPARE(timeline(review)->height(), high);
    }
    // At the clip's end the playhead's cap lies over the short timeline's "+n" chip: it is what a press there takes.
    void theShortTimelineKeepsThePlayheadInReach() {
        FilmstripTimeline strip(std::make_shared<MaskNames>());
        strip.setDuration(duration, 30);
        RecordingEdit edit;
        edit.revision = 1;
        for (int i = 0; i < 3; ++i) edit.masks.append(mask(QStringLiteral("c%1").arg(i), "solid", 0, duration));
        strip.setEdit(edit);
        strip.setTimelineHeight(strip.smallestHeight());
        strip.resize(829, strip.smallestHeight());
        strip.setPlayhead(duration);
        strip.show();
        QVERIFY(putgd::test::waitForWindowExposed(&strip));
        QSignalSpy more(&strip, &FilmstripTimeline::moreCoversRequested);
        const auto parts = strip.parts();
        const auto chip = std::find_if(parts.cbegin(), parts.cend(), [](const auto& part) { return part.kind == "more"; });
        QVERIFY(chip != parts.cend());
        QTest::mouseClick(&strip, Qt::LeftButton, {}, chip->rect.center() + QPoint(chip->rect.width() / 2 - 2, 0));
        QCOMPARE(more.size(), 0);
        QTest::mouseClick(&strip, Qt::LeftButton, {}, chip->rect.topLeft() + QPoint(3, 3));
        QCOMPARE(more.size(), 1);
    }
    // #3626: a notch of a mouse wheel is a whole step, with the pixels Qt 6.12 adds on Wayland and without them.
    void aNotchOfTheMouseWheelIsAWholeStep_data() {
        QTest::addColumn<int>("pixels");
        QTest::newRow("Qt before 6.12") << 0;
        QTest::newRow("Qt 6.12") << 15;
    }
    void aNotchOfTheMouseWheelIsAWholeStep() {
        QFETCH(int, pixels);
        FilmstripTimeline strip(std::make_shared<MaskNames>());
        strip.setDuration(duration, 30);
        RecordingEdit edit;
        edit.revision = 1;
        for (int i = 0; i < 6; ++i) edit.masks.append(mask(QStringLiteral("c%1").arg(i), "solid", 0, duration));
        strip.setEdit(edit);
        strip.resize(829, strip.defaultHeight());
        QVERIFY(strip.zoomLevels().size() >= 4);
        const QPoint film = strip.stripRect().center(), lanes = strip.coversRect().center();
        // Ctrl zooms a level a notch, in and out.
        for (const int level : {2, 3}) {
            mouseWheel(&strip, film, 120, pixels, Qt::ControlModifier);
            QCOMPARE(strip.zoom(), level);
        }
        for (const int level : {2, 1}) {
            mouseWheel(&strip, film, -120, -pixels, Qt::ControlModifier);
            QCOMPARE(strip.zoom(), level);
        }
        // A finer wheel sends parts of a notch.
        mouseWheel(&strip, film, 60, pixels / 2, Qt::ControlModifier);
        QCOMPARE(strip.zoom(), 1);
        mouseWheel(&strip, film, 60, pixels / 2, Qt::ControlModifier);
        QCOMPARE(strip.zoom(), 2);
        // Without Ctrl a notch moves on by a tenth of what is visible.
        strip.scrollTo(0);
        const auto before = strip.visibleSpan();
        QCOMPARE(before.start, qint64(0));
        mouseWheel(&strip, film, -120, -pixels);
        QCOMPARE(strip.visibleSpan().start, (before.end - before.start) / 10);
        // Over the covers it is one lane.
        QVERIFY(strip.maxLaneScroll() > strip.laneHeight());
        mouseWheel(&strip, lanes, -120, -pixels);
        QCOMPARE(strip.laneScroll(), strip.laneHeight());
    }
    // A trackpad goes by its pixels: it zooms smoothly and takes the nearest level when the fingers lift.
    void aTrackpadStaysSmooth() {
        FilmstripTimeline strip(std::make_shared<MaskNames>());
        strip.setDuration(duration, 30);
        strip.resize(829, strip.defaultHeight());
        const QPoint film = strip.stripRect().center();
        trackpad(&strip, film, {15, 15, 15, 15}, Qt::ControlModifier, false);
        QCOMPARE(strip.zoom(), 1);
        wheel(&strip, film, {}, {}, Qt::ControlModifier, Qt::ScrollEnd, Qt::MouseEventSynthesizedBySystem);
        QCOMPARE(strip.zoom(), 2);
        strip.scrollTo(0);
        const auto seen = strip.visibleSpan();
        trackpad(&strip, film, {-20, -20});
        const double wanted = 40.0 * double(seen.end - seen.start) / strip.stripRect().width();
        QVERIFY2(std::abs(double(strip.visibleSpan().start) - wanted) < wanted * .02, qPrintable(QStringLiteral("%1, not %2").arg(strip.visibleSpan().start).arg(wanted)));
    }
    // The short timeline keeps every part inside itself, zoomed or not, and the parts don't cover each other.
    void theShortTimelineKeepsItsParts() {
        FilmstripTimeline strip(std::make_shared<MaskNames>());
        strip.setDuration(duration, 30);
        RecordingEdit edit;
        edit.revision = 1;
        for (int i = 0; i < 3; ++i) edit.masks.append(mask(QStringLiteral("c%1").arg(i), "solid", 0, duration));
        edit.cuts = {{"cut", 2000000, 4000000}};
        strip.setEdit(edit);
        QVERIFY(strip.smallestHeight() < strip.defaultHeight());
        for (int height = strip.smallestHeight(); height <= strip.defaultHeight() + 60; ++height) {
            for (const int zoom : {1, 4}) {
                strip.setTimelineHeight(height);
                strip.resize(829, height);
                strip.setZoom(zoom);
                const QRect ruler = strip.rulerRect(), film = strip.stripRect(), lanes = strip.coversRect(), overview = strip.overviewRect();
                const auto where = QStringLiteral("height %1, zoom %2").arg(height).arg(zoom);
                QVERIFY2(film.top() > ruler.bottom() && lanes.top() > film.bottom() && lanes.bottom() < height, qPrintable(where));
                QVERIFY2(film.height() >= 20 && film.height() <= 72, qPrintable(where));
                QVERIFY2(lanes.height() >= strip.laneHeight() + 4 && strip.visibleLaneCount() >= 1, qPrintable(where));
                QCOMPARE(overview.isEmpty(), zoom == 1);
                QVERIFY2(overview.isEmpty() || (overview.top() > lanes.bottom() && overview.bottom() < height), qPrintable(where));
                bool more = false;
                for (const auto& part : strip.parts())
                    if (part.kind == "more") { more = true; QVERIFY2(strip.rect().contains(part.rect) && !part.rect.intersects(film) && !part.rect.intersects(lanes), qPrintable(where)); }
                QCOMPARE(more, strip.inspect()["hiddenCovers"].toInt() > 0);
            }
        }
    }
    // With enough room nothing gives way: the timeline has its full height, two lanes and its divider, also with a message.
    void aLargeWindowKeepsTheWholeTimeline() {
        for (const QSize size : {QSize(1440, 900), QSize(1000, 640)}) {
            ReviewWindow review(options(), config());
            review.show();
            QVERIFY(putgd::test::waitForWindowExposed(&review));
            review.resize(size);
            QCOMPARE(review.size(), size);
            for (const char* action : {"clearSelection", "armRedact", "armBlur"}) {
                QVERIFY(review.drive({{"action", action}}).code.isEmpty());
                QCoreApplication::processEvents();
                QCOMPARE(timeline(review)->height(), timeline(review)->defaultHeight());
                QCOMPARE(timeline(review)->stripRect().height(), 72);
                QCOMPARE(timeline(review)->visibleLaneCount(), 2);
                QVERIFY(review.findChild<QWidget*>("timelineDivider")->isVisible());
                QVERIFY(!review.findChild<QWidget*>("reviewMessageRow")->isVisible());
            }
        }
    }
    // #3444: the display scaling goes up while the review is open, so the same screen has less room.
    void theOpenWindowFitsItsScreenAfterAChangeOfScaling() {
        const auto anyScreen = qScopeGuard([] { Ui::setScreenRoomOverride({}); });
        const QSize whole(1896, 1032), small(829, 432), full = ReviewWindow::defaultSize();
        Ui::setScreenRoomOverride(whole);
        ReviewWindow review(options(), config());
        review.show();
        QVERIFY(putgd::test::waitForWindowExposed(&review));
        const auto screenIsNow = [&](QSize room) { emit review.screen()->geometryChanged(QRect(QPoint(), room + QSize(24, 48))); };
        const auto scaled = [&](QSize room) { Ui::setScreenRoomOverride(room); screenIsNow(room); };
        screenIsNow(whole);
        PUTGD_COMPARE_STEADY(review.size(), full, 700);
        const QSize smallest = review.minimumSize();
        QVERIFY(smallest.width() > small.width());
        scaled(small);
        QCOMPARE(review.size(), small);
        QCOMPARE(review.minimumSize(), small);
        // KWin answers the new scaling with a size of its own, from the smallest size it knew. The person didn't choose that.
        review.resize(smallest);
        PUTGD_TRY_COMPARE(review.size(), small);
        PUTGD_COMPARE_STEADY(review.size(), small, 700);
        // Set back, the window has its size again. On X11 the room without the panels follows a moment later.
        screenIsNow(whole);
        QCOMPARE(review.size(), small);
        Ui::setScreenRoomOverride(whole);
        PUTGD_TRY_COMPARE(review.size(), full);
        QCOMPARE(review.minimumSize(), smallest);
        PUTGD_COMPARE_STEADY(review.size(), full, 700);
        // A size the person chose stays when it fits, and so does any size when only the screen's place changes.
        review.resize(1000, 700);
        scaled({1256, 720});
        PUTGD_COMPARE_STEADY(review.size(), QSize(1000, 700), 700);
        review.resize(1270, 740);
        emit review.screen()->geometryChanged(QRect(QPoint(1920, 0), QSize(1280, 768)));
        PUTGD_COMPARE_STEADY(review.size(), QSize(1270, 740), 700);
    }
    // #3332: the row for the selected edit shows its labels whole on a small screen.
    void theSelectedEditsLabelsAreWholeInASmallWindow_data() {
        QTest::addColumn<QSize>("room");
        QTest::addColumn<QString>("kind");
        for (const QString kind : {"solid", "blur", "text", "step", "arrow", "highlighter", "cut", "trim"}) {
            const QByteArray with = ", " + kind.toUtf8();
            QTest::newRow(("1280x720 at 150%" + with).constData()) << QSize(829, 432) << kind;
            QTest::newRow(("1366x768 at 150%" + with).constData()) << QSize(886, 464) << kind;
            QTest::newRow(("every width" + with).constData()) << QSize(1896, 1032) << kind;
        }
    }
    void theSelectedEditsLabelsAreWholeInASmallWindow() {
        QFETCH(QSize, room);
        QFETCH(QString, kind);
        const auto anyScreen = qScopeGuard([] { Ui::setScreenRoomOverride({}); });
        Ui::setScreenRoomOverride(room);
        ReviewWindow review(options(), config());
        review.show();
        QVERIFY(putgd::test::waitForWindowExposed(&review));
        RecordingEdit edit;
        edit.revision = 2;
        if (kind == "cut") edit.cuts = {{"cover", 2000000, 4000000}};
        else if (kind == "trim") edit.trimStart = 2000000;
        else edit.masks = {mask("cover", kind, 0, 1000000)};
        if (kind == "arrow") edit.masks[0].mark.points = {{100, 80}, {420, 200}};
        if (kind == "text") edit.masks[0].mark.text = "Caption";
        review.setEdit(edit);
        if (kind == "cut" || kind == "trim") emit review.findChild<ReviewPanel*>()->editActivated(kind, "cover");
        else QVERIFY(review.drive({{"action", "selectMask"}, {"maskId", "cover"}}).code.isEmpty());
        QStringList cut;
        const auto check = [&] {
            QCoreApplication::processEvents();
            auto* title = review.findChild<QLabel*>("reviewPanelTitle");
            if (!title) { cut << "no row"; return; }
            const auto* row = title->parentWidget();
            for (auto* control : row->findChildren<QWidget*>()) {
                const auto* button = qobject_cast<QAbstractButton*>(control);
                const auto* label = qobject_cast<QLabel*>(control);
                if (!control->isVisible() || (!button && !label)) continue;
                const bool text = !(button ? button->text() : label->text()).isEmpty();
                const int right = control->mapTo(row, QPoint(control->width(), 0)).x();
                if ((text && control->width() < control->sizeHint().width()) || right > row->width())
                    cut << QStringLiteral("%1 %2<%3, ends at %4 of %5").arg(control->objectName()).arg(control->width()).arg(control->sizeHint().width()).arg(right).arg(row->width());
            }
        };
        check();
        if (room.width() > 1300)
            for (int width = 1300; width > review.minimumWidth(); width -= 10) {
                review.resize(width, 640);
                check();
            }
        QVERIFY2(cut.isEmpty(), qPrintable(cut.mid(0, 12).join("; ")));
    }
    void initTestCase() {
        // A case must never restore Qt's pre-install font after the app style's lazy
        // install: later data rows would then measure smaller text.
        Fonts::load();
        Ui::install(*qApp);
        baselineFont_ = QApplication::font();
        baselineScheme_ = Theme::scheme();
    }
    void init() {
        QApplication::setFont(baselineFont_);
        Theme::setScheme(baselineScheme_);
        Ui::WindowHeader::setCustomFrameOverride(1);
    }
    void cleanup() {
        QApplication::setFont(baselineFont_);
        Theme::setScheme(baselineScheme_);
        Ui::WindowHeader::setCustomFrameOverride(1);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    void cleanupTestCase() { Ui::WindowHeader::setCustomFrameOverride(0); }

    // #3499: the keyboard stayed on the header's Minimize, and the next Enter hid the window.
    void aSavedCopyGivesTheKeyboardBack() {
        ReviewWindow window(options(), config());
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        window.activateWindow();
        QVERIFY(putgd::test::waitForWindowActive(&window));
        auto* timeline = window.findChild<QWidget*>("timeline");
        auto* format = window.findChild<QWidget*>("format");
        auto* close = window.findChild<QWidget*>("windowClose");
        QVERIFY(timeline && format && close);
        const auto enterKeepsTheWindow = [&] {
            QTest::keyClick(&window, Qt::Key_Return);
            return !window.isMinimized() && window.isVisible();
        };
        for (auto* had : {timeline, format}) {
            had->setFocus();
            QCOMPARE(window.focusWidget(), had);
            window.setExporting(true, "MP4");
            QVERIFY(!had->isEnabled());
            QVERIFY(enterKeepsTheWindow());
            window.setExporting(true, "MP4");
            window.setExporting(false, {});
            QCOMPARE(window.focusWidget(), had);
            QVERIFY(enterKeepsTheWindow());
        }
        // Try again goes away with its message.
        window.showError("It failed", true);
        QPushButton* again = nullptr;
        for (auto* button : window.findChildren<QPushButton*>("statusAction")) if (button->property("driveAction").toJsonObject()["action"] == "retryExport") again = button;
        QVERIFY(again);
        again->setFocus();
        QCOMPARE(window.focusWidget(), again);
        window.setExporting(true, "MP4");
        window.setExporting(false, {});
        QCOMPARE(window.focusWidget(), timeline);
        // A person who moved the keyboard while the copy was saved keeps it there.
        window.setExporting(true, "MP4");
        QVERIFY(window.focusWidget() != close);
        close->setFocus(Qt::TabFocusReason);
        window.setExporting(false, {});
        QCOMPARE(window.focusWidget(), close);
        // Cancel export goes away with the bar it is in.
        auto* cancel = window.findChild<QWidget*>("reviewExportCancel");
        QVERIFY(cancel);
        format->setFocus();
        window.setExporting(true, "MP4");
        cancel->setFocus(Qt::MouseFocusReason);
        QCOMPARE(window.focusWidget(), cancel);
        window.setExporting(false, {});
        QCOMPARE(window.focusWidget(), format);
        QVERIFY(enterKeepsTheWindow());
        // Another window is active when the saving begins, and this one again before it ends or only after it.
        QWidget other;
        other.setFocusPolicy(Qt::StrongFocus);
        other.show();
        for (const bool before : {true, false}) {
            timeline->setFocus();
            other.activateWindow();
            QVERIFY(putgd::test::waitForWindowActive(&other));
            window.setExporting(true, "MP4");
            if (before) { window.activateWindow(); QVERIFY(putgd::test::waitForWindowActive(&window)); }
            window.setExporting(false, {});
            if (!before) QVERIFY(other.isActiveWindow());
            if (!before) { window.activateWindow(); QVERIFY(putgd::test::waitForWindowActive(&window)); }
            QCOMPARE(window.focusWidget(), timeline);
            QVERIFY(enterKeepsTheWindow());
        }
    }
    // #3499: a button of the status line that was just used goes away with the line, and the keyboard went on to Minimize.
    void aStatusLineThatGoesAwayLeavesTheKeyboardInTheWindow() {
        ReviewWindow window(options(), config());
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        window.activateWindow();
        QVERIFY(putgd::test::waitForWindowActive(&window));
        auto* timeline = window.findChild<QWidget*>("timeline");
        QVERIFY(timeline);
        const auto button = [&](const char* action) -> QAbstractButton* {
            for (auto* candidate : window.findChildren<QAbstractButton*>())
                if (candidate->isVisible() && candidate->property("driveAction").toJsonObject()["action"] == QLatin1String(action)) return candidate;
            return nullptr;
        };
        // As a click with the mouse does on every desktop.
        const auto press = [&](const char* action) {
            auto* pressed = button(action);
            if (!pressed) return false;
            pressed->setFocus(Qt::MouseFocusReason);
            QTest::mouseClick(pressed, Qt::LeftButton);
            return true;
        };
        const auto enterKeepsTheWindow = [&] {
            QTest::keyClick(&window, Qt::Key_Return);
            return !window.isMinimized() && window.isVisible();
        };
        // The line of a saved copy: dismissed, and said in other words once another format was picked.
        for (const bool dismissed : {true, false}) {
            window.setConfig(config());
            window.setSavedCopy(dismissed ? "/tmp/first.mp4" : "/tmp/second.mp4", 1, config());
            QVERIFY(press("copyPath"));
            QCOMPARE(window.focusWidget(), button("copyPath"));
            if (dismissed) {
                QVERIFY(press("dismissSavedCopy"));
                QVERIFY(!button("copyPath"));
            } else QVERIFY(window.drive({{"action", "format"}, {"format", "gif"}}).code.isEmpty());
            QCOMPARE(window.focusWidget(), timeline);
            QVERIFY(enterKeepsTheWindow());
        }
        // An error, dismissed; and its Details, left behind by the next message.
        window.showError("It failed", true);
        QVERIFY(press("dismissStatus"));
        QCOMPARE(window.focusWidget(), timeline);
        QVERIFY(enterKeepsTheWindow());
        window.showError("It failed", true);
        QVERIFY(button("showAdvice"));
        button("showAdvice")->setFocus();
        QCOMPARE(window.focusWidget(), button("showAdvice"));
        window.showError({});
        QCOMPARE(window.focusWidget(), timeline);
        QVERIFY(enterKeepsTheWindow());
        // Try again: its line is gone while the copy is saved, and Enter leaves the window alone then too.
        window.showError("It failed", true);
        QVERIFY(press("retryExport"));
        window.setExporting(true, "MP4");
        QVERIFY(enterKeepsTheWindow());
        window.setExporting(false, {});
        QCOMPARE(window.focusWidget(), timeline);
        QVERIFY(enterKeepsTheWindow());
        // A line that comes while the keyboard is elsewhere leaves it there.
        auto* format = window.findChild<QWidget*>("format");
        QVERIFY(format);
        format->setFocus();
        window.showError("It failed", true);
        window.showError({});
        QCOMPARE(window.focusWidget(), format);
    }
    void videoStylesSeedDrawingAndAllowExplicitOverrides() {
        auto start = options();
        start.annotationDefaults = {{"step", QJsonObject{{"size", 48}, {"color", "#009933"}}},
                                    {"arrow", QJsonObject{{"size", 7}, {"color", "#0066cc"}}}};
        ReviewWindow window(start, config());
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        auto* view = window.findChild<FrameView*>();
        QVERIFY(view);
        const auto step = view->drawing("step", {50, 50}, {50, 50});
        QCOMPARE(step.rect.width(), 48);
        QCOMPARE(step.mark.color, QString("#009933"));
        QCOMPARE(step.mark.number, 1);
        const auto arrow = view->drawing("arrow", {10, 10}, {80, 60});
        QCOMPARE(arrow.mark.color, QString("#0066cc"));
        QCOMPARE(arrow.mark.size, 7);
        QSignalSpy edits(&window, &ReviewWindow::editProposed);
        QVERIFY(window.drive({{"action", "armAnnotation"}, {"kind", "arrow"}}).code.isEmpty());
        const QJsonObject fields{{"points", QJsonArray{QJsonArray{10, 10}, QJsonArray{80, 60}}}, {"color", "#ffffff"}};
        QVERIFY(window.drive({{"action", "placeAnnotation"}, {"annotation", fields}}).code.isEmpty());
        QCOMPARE(edits.size(), 1);
        const auto mask = proposed(edits)["mask"].toObject();
        QCOMPARE(mask["color"].toString(), QString("#ffffff"));
        QCOMPARE(mask["size"].toInt(), 7);
    }
    void directVideoEditsUseDefaultsOnlyForOmittedFields() {
        const QJsonObject defaults{{"arrow", QJsonObject{{"color", "#0066cc"}, {"size", 7}}},
                                   {"blur", QJsonObject{{"size", 22}}}};
        RecordingEdit edit;
        auto add = [&](QJsonObject mark) {
            mark["start"] = 0;
            mark["end"] = duration;
            const QJsonObject command{{"op", "addMask"}, {"mask", mark}};
            return recording::applyEditCommands(edit, {command}, duration, options().canvas, 30, nullptr, defaults);
        };
        QVERIFY(!add({{"kind", "arrow"}, {"points", QJsonArray{QJsonArray{10, 10}, QJsonArray{80, 60}}}, {"size", 5}}));
        QCOMPARE(edit.masks.last().mark.color, QString("#0066cc"));
        QCOMPARE(edit.masks.last().mark.size, 5);
        QVERIFY(!add({{"kind", "blur"}, {"rect", QJsonArray{10, 10, 50, 50}}}));
        QCOMPARE(edit.masks.last().strength, 22);
        const QJsonObject malformed{{"op", "addMask"}, {"mask", false}};
        const auto error = recording::applyEditCommands(edit, {malformed}, duration, options().canvas, 30, nullptr, defaults);
        QCOMPARE(error.code, QString("invalid_request"));
        QCOMPARE(error.details["field"].toString(), QString("mask"));
    }
    void annotationHistoryAndValidation() {
        RecordingEdit edit;
        RecordingEditHistory history;
        auto apply = [&](const QJsonObject& command) {
            return recording::applyEditCommands(edit, {command}, duration, options().canvas, 30, &history);
        };
        const QJsonObject step{{"kind", "step"}, {"rect", QJsonArray{90, 45, 40, 40}}, {"start", 0}, {"end", duration}};
        const QJsonObject add{{"op", "addMask"}, {"mask", step}};
        QVERIFY(!apply(add));
        QVERIFY(!apply(add));
        QCOMPARE(edit.masks.last().mark.number, 2);
        QVERIFY(!apply({{"op", "undo"}}));
        QCOMPARE(edit.masks.last().mark.number, 1);
        QVERIFY(!apply({{"op", "redo"}}));
        QCOMPARE(edit.masks.last().mark.number, 2);
        QVERIFY(!apply({{"op", "undo"}}));
        QVERIFY(!apply(add));
        QCOMPARE(edit.masks.last().mark.number, 2);
        QVERIFY(!edit.canRedo);
        auto bad = step;
        bad["rect"] = QJsonArray{0, 0, 40, 60};
        QVERIFY(apply({{"op", "addMask"}, {"mask", bad}}));
        bad["kind"] = "text";
        bad["text"] = "line\nbreak";
        QVERIFY(apply({{"op", "addMask"}, {"mask", bad}}));
        bad["kind"] = "solid";
        bad.remove("text");
        QVERIFY(!apply({{"op", "addMask"}, {"mask", bad}}));
        const auto before = edit.toJson();
        QVERIFY(apply({{"op", "updateMask"}, {"maskId", edit.masks.last().id}, {"mask", step}}));
        QCOMPARE(edit.toJson(), before);
        QCOMPARE(history.undo.size(), 3);
    }
    void liveBlurUnderDrawing() {
        FrameView view;
        view.resize(640, 360);
        QImage image(320, 180, QImage::Format_RGB32);
        image.fill(Qt::black);
        QPainter painter(&image);
        painter.fillRect(160, 0, 160, 180, Qt::white);
        painter.end();
        view.setCanvas(image.size());
        view.setFrame(image, 0);
        RecordingMask blur{"blur", "blur", QRect(50, 30, 220, 120), 0, duration};
        RecordingMask highlight{"wash", "highlighter", blur.rect, 0, duration};
        highlight.mark.color = "#ff0000";
        view.setMasks({highlight, blur}, blur.id);
        view.previewStrength(blur.id, 2);
        view.setUncovered(blur.id, image, 0);
        const auto weak = view.grab().toImage();
        view.previewStrength(blur.id, 48);
        const auto strong = view.grab().toImage();
        QVERIFY(weak != strong);
        QCOMPARE(view.grab().toImage(), strong);
        const auto center = view.imageRect().center();
        const auto color = strong.pixelColor(center);
        QVERIFY(color.red() > color.green());
    }
    void annotationGeometryAndVisibility() {
        const QSize canvas(180, 80);
        for (const auto& kind : recording::annotationKinds()) {
            RecordingMask mark{"drawing", kind, QRect(25, 15, 40, 40), 100, 200};
            mark.mark.color = "#ff0000";
            mark.mark.size = kind == "text" ? 24 : 4;
            mark.mark.text = "Label";
            mark.mark.number = 1;
            if (mark.twoPoint() || kind == "pen") mark.mark.points = {mark.rect.bottomLeft(), mark.rect.topRight()};
            QImage blank(canvas, QImage::Format_RGB32);
            blank.fill(Qt::black);
            auto frame = blank;
            paintAnnotations(frame, {mark}, canvas, 99);
            QCOMPARE(frame, blank);
            paintAnnotations(frame, {mark}, canvas, 200);
            QCOMPARE(frame, blank);
            paintAnnotations(frame, {mark}, canvas, 100);
            QVERIFY2(frame != blank, qPrintable(kind));
            if (kind == "ellipse" || kind == "rectangle") {
                mark.rect = QRect(10, 10, 4, 4);
                frame = blank;
                paintAnnotations(frame, {mark}, canvas, 100);
                QCOMPARE(frame.pixelColor(12, 12), QColor(Qt::red));
            }
            fitAnnotation(mark, QRect(0, 0, 160, 60), canvas);
            QVERIFY(blank.rect().contains(mark.rect));
            if (kind == "step") QCOMPARE(mark.rect.size(), QSize(80, 80));
            if (mark.twoPoint()) QCOMPARE(mark.mark.points.last(), QPoint(159, 0));
        }
    }
    void annotationInspectorAndTextEntry() {
        ReviewWindow window(options(), config());
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        auto* view = window.findChild<FrameView*>();
        QSignalSpy edits(&window, &ReviewWindow::editProposed);
        QVERIFY(window.drive({{"action", "armAnnotation"}, {"kind", "text"}}).code.isEmpty());
        view->setPlaceWaiting(false);
        QTest::mouseClick(view, Qt::LeftButton, {}, view->imageRect().center());
        auto* field = view->findChild<QLineEdit*>("annotationText");
        QVERIFY(field && !field->placeholderText().isEmpty());
        field->setText("Two\twords");
        QTest::keyClick(field, Qt::Key_Escape);
        QVERIFY(window.inspect()["armed"].isNull());
        QCOMPARE(edits.size(), 1);
        QCOMPARE(proposed(edits)["mask"].toObject()["text"].toString(), QString("Two words"));
        RecordingEdit edit;
        QVERIFY(!recording::applyEditCommands(edit, {proposed(edits)}, duration, options().canvas, 30));
        window.setEdit(edit, answer(1));
        const auto id = edit.masks[0].id;
        QVERIFY(window.drive({{"action", "selectMask"}, {"maskId", id}}).code.isEmpty());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        auto* button = window.findChild<QPushButton*>("editAnnotationText");
        QVERIFY(button);
        button->click();
        field = view->findChild<QLineEdit*>("annotationText");
        QVERIFY(field && field->isVisible());
        field->setText("unwanted");
        QTest::keyClick(field, Qt::Key_Escape);
        QCOMPARE(edits.size(), 1);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        button->click();
        field = view->findChild<QLineEdit*>("annotationText");
        QVERIFY(field && field->isVisible());
        QTest::mouseClick(field, Qt::LeftButton);
        QVERIFY(field->isVisible());
        QTest::mouseClick(view, Qt::LeftButton, {}, view->imageRect().topLeft() + QPoint(12, 12));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!view->findChild<QLineEdit*>("annotationText"));
        QCOMPARE(edits.size(), 1);
        QPointer<QSpinBox> size = window.findChild<QSpinBox*>("annotationSize");
        QVERIFY(size);
        size->stepUp();
        QCOMPARE(edits.size(), 2);
        QVERIFY(!recording::applyEditCommands(edit, {proposed(edits)}, duration, options().canvas, 30));
        window.setEdit(edit, answer(2));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(size);
        QCOMPARE(size->value(), edit.masks.first().mark.size);
        QCOMPARE(window.findChild<QToolButton*>("annotationColor")->focusPolicy(), Qt::TabFocus);
        QVERIFY(window.drive({{"action", "armAnnotation"}, {"kind", "pen"}}).code.isEmpty());
        view->setPlaceWaiting(false);
        QTest::mouseClick(view, Qt::LeftButton, {}, view->imageRect().topLeft() + QPoint(15, 15));
        QCOMPARE(edits.size(), 2);
    }
    void annotationStepsWaitForRevisionAndUpload() {
        ReviewWindow window(options(), config());
        QSignalSpy edits(&window, &ReviewWindow::editProposed), uploads(&window, &ReviewWindow::uploadRequested);
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        RecordingEdit edit;
        auto label = mask("label", "text", 0, duration);
        label.mark.text = "Caption";
        label.mark.size = 28;
        label.mark.color = "#ff0000";
        edit.masks = {label};
        window.setEdit(edit);
        auto* size = window.findChild<QSpinBox*>("annotationSize");
        QVERIFY(size);
        size->stepUp();
        size->stepUp();
        size->stepUp();
        QCOMPARE(edits.size(), 1);
        ctrlEnter(window);
        QVERIFY(!recording::applyEditCommands(edit, {proposed(edits)}, duration, options().canvas, 30));
        QCOMPARE(edit.masks[0].mark.size, 29);
        window.setEdit(edit, answer(1));
        QCOMPARE(uploads.size(), 0);
        QCOMPARE(edits.size(), 2);
        QCOMPARE(edits.last()[0].toULongLong(), edit.revision);
        QCOMPARE(size->value(), 31);
        QVERIFY(!recording::applyEditCommands(edit, {proposed(edits)}, duration, options().canvas, 30));
        QCOMPARE(edit.masks[0].mark.size, 31);
        window.setEdit(edit, answer(2));
        QCOMPARE(uploads.size(), 1);
    }
    void concurrentAnnotationChanges() {
        ReviewWindow window(options(), config());
        QSignalSpy edits(&window, &ReviewWindow::editProposed);
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        RecordingEdit edit;
        auto label = mask("label", "text", 0, duration);
        label.mark.text = "Original";
        label.mark.size = 28;
        label.mark.color = "#ff0000";
        edit.masks = {label};
        window.setEdit(edit);
        auto* view = window.findChild<FrameView*>();
        view->setFocus(Qt::TabFocusReason);
        QTest::keyClick(view, Qt::Key_Right);
        QVERIFY(view->nudging());
        ++edit.revision;
        window.setEdit(edit);
        QVERIFY(view->nudging());
        edit.masks[0].end = 8000000;
        ++edit.revision;
        window.setEdit(edit);
        QVERIFY(!view->nudging());
        view->commitNudge();
        QCOMPARE(edits.size(), 0);

        auto* button = window.findChild<QPushButton*>("editAnnotationText");
        QVERIFY(button);
        button->click();
        auto* field = view->findChild<QLineEdit*>("annotationText");
        QVERIFY(field);
        field->setText("Revised");
        edit.masks[0].mark.color = "#ffcc00";
        edit.masks[0].end = 7000000;
        ++edit.revision;
        window.setEdit(edit);
        QTest::keyClick(field, Qt::Key_Return);
        QCOMPARE(edits.size(), 1);
        const auto updated = proposed(edits)["mask"].toObject();
        QCOMPARE(updated["text"].toString(), QString("Revised"));
        QCOMPARE(updated["color"].toString(), QString("#ffcc00"));
        QCOMPARE(updated["end"].toInteger(), 7000000);
    }
    void stickyDrawingTools() {
        ReviewWindow window(options(), config());
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        auto* view = window.findChild<FrameView*>();
        QVERIFY(view);
        QSignalSpy edits(&window, &ReviewWindow::editProposed);
        RecordingEdit edit;
        RecordingEditHistory history;
        for (const auto& kind : recording::annotationKinds()) {
            QVERIFY(window.drive({{"action", "selectRange"}, {"start", 1000000}, {"end", 3000000}}).code.isEmpty());
            QVERIFY(window.drive({{"action", "armAnnotation"}, {"kind", kind}}).code.isEmpty());
            view->setPlaceWaiting(false);
            const auto from = view->imageRect().center();
            const auto to = from + QPoint(115, -70);
            const auto count = edits.size();
            if (kind == "text") {
                QTest::mouseClick(view, Qt::LeftButton, {}, from);
                auto* label = view->findChild<QLineEdit*>("annotationText");
                QVERIFY(label);
                QTest::keyClicks(label, "Check here");
                QTest::keyClick(label, Qt::Key_Return);
            } else if (kind == "step") QTest::mouseClick(view, Qt::LeftButton, {}, from);
            else drag(view, from, to);
            QCOMPARE(edits.size(), count + 1);
            const auto command = proposed(edits);
            const auto object = command["mask"].toObject();
            QCOMPARE(object["kind"].toString(), kind);
            QCOMPARE(object["start"].toInteger(), 1000000);
            QCOMPARE(object["end"].toInteger(), 3000000);
            QCOMPARE(window.inspect()["armed"].toString(), kind);
            QVERIFY(!recording::applyEditCommands(edit, {command}, duration, options().canvas, 30, &history));
            window.setEdit(edit);
            QVERIFY(!timeline(window)->coverBarRect(edit.masks.last().id).isEmpty());
            QVERIFY(window.drive({{"action", "updateAnnotation"}, {"annotation", QJsonObject{{"color", "#ffffff"}}}}).code.isEmpty());
            QCOMPARE(proposed(edits)["mask"].toObject()["color"].toString(), QString("#ffffff"));
            QVERIFY(window.drive({{"action", "retimeCover"}, {"start", 0}, {"end", 2000000}}).code.isEmpty());
            QCOMPARE(proposed(edits)["mask"].toObject()["end"].toInteger(), 2000000);
            QTest::keyClick(&window, Qt::Key_Escape);
            QVERIFY(window.inspect()["armed"].isNull());
            edit.masks.clear();
            window.setEdit(edit);
        }
    }

    // Discarding a recording is irreversible: it happens only after the explicit
    // confirmation, never from the first click, Escape or the window's close button.
    void discardAsksBeforeTheRecordingGoes() {
        ReviewWindow window(options(), config());
        QSignalSpy cancelled(&window, &ReviewWindow::cancelRequested);
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        auto* discard = window.findChild<QPushButton*>("discard");
        QVERIFY(discard);
        discard->click();
        QMessageBox* box = nullptr;
        PUTGD_TRY_VERIFY((box = window.findChild<QMessageBox*>("confirmAction")) && box->isVisible());
        QCOMPARE(cancelled.size(), 0);
        QTest::keyClick(box, Qt::Key_Escape);
        PUTGD_TRY_VERIFY(!window.inspect()["discardConfirmation"].toObject()["open"].toBool());
        QCOMPARE(cancelled.size(), 0);
        QVERIFY(window.isVisible());
        window.close();
        QVERIFY(window.isVisible());
        QVERIFY(window.drive({{"action", "keepReviewing"}}).code.isEmpty());
        QCOMPARE(cancelled.size(), 0);
        QCOMPARE(window.drive({{"action", "confirmDiscard"}}).code, QString("recording_state"));
        QVERIFY(window.drive({{"action", "discard"}}).state["discardConfirmation"].toObject()["open"].toBool());
        QVERIFY(window.drive({{"action", "confirmDiscard"}}).code.isEmpty());
        QCOMPARE(cancelled.size(), 1);
    }
    // #1613: C cuts exactly the selected time, and once the resident accepts
    // it the playhead lands 1 s of output time before the seam.
    // #1613: X/B cover the selected time snapped outward to whole frames (or the
    // whole recording), Upload waits while placing, and the drawn box is one addMask.
    // #1613: Undo proposes the resident's own history step, and only when it has one.
    // #1613: the GIF/WebP limit counts kept time, so Keep the first n s trims
    // the end where the output (after cuts) reaches the limit.
    // #1613: every control an agent can reach calls the code its gesture calls, so
    // the proposals match the gesture's, and inspect reports the state it leaves.
    // #1613: the cover edges and the view controls change the state their widgets do.
    // The Edits rail starts collapsed at all window sizes and toggles via
    // editsToggle or `panel` without shifting the timeline.
    // U1: Ctrl+Enter uploads only once the resident accepted the change just
    // made. A refusal or no answer within 2 s cancels the upload with a status
    // line, so a refused cover or cut is never uploaded without the user knowing.
    void uploadWaitsForTheChangeToBeAccepted() {
        ReviewWindow window(options(), config());
        QSignalSpy proposals(&window, &ReviewWindow::editProposed), uploads(&window, &ReviewWindow::uploadRequested);
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        RecordingEdit edit;
        edit.revision = 2;
        window.setEdit(edit);
        window.drive({{"action", "selectRange"}, {"start", 4000000}, {"end", 6000000}});
        QVERIFY(window.drive({{"action", "cut"}}).state["proposals"].toArray() == QJsonArray{1});
        QCOMPARE(proposals.last().at(2).toULongLong(), 1ull);
        ctrlEnter(window);
        QCOMPARE(uploads.size(), 0);
        QVERIFY(window.inspect()["uploadWaiting"].toBool());
        window.setEdit(edit, answer(1, "invalid_request"));
        QCOMPARE(uploads.size(), 0);
        QVERIFY(window.isVisible());
        auto state = window.inspect();
        QVERIFY2(state["status"].toString().contains("wasn't applied"), qPrintable(state["status"].toString()));
        QCOMPARE(state["lastRefusal"].toObject()["proposal"].toDouble(), 1.0);
        QCOMPARE(state["lastRefusal"].toObject()["code"].toString(), QString("invalid_request"));
        QVERIFY(!state["uploadWaiting"].toBool());
        PUTGD_COMPARE_STEADY(uploads.size(), 0, 2300);
        // No answer at all: after 2 s the upload is called off and says so.
        window.drive({{"action", "selectRange"}, {"start", 4000000}, {"end", 6000000}});
        window.drive({{"action", "cut"}});
        window.findChild<QPushButton*>("upload")->click();
        QCOMPARE(uploads.size(), 0);
        PUTGD_TRY_VERIFY_WITH_TIMEOUT(window.inspect()["status"].toString().contains("wasn't confirmed"), 4000);
        QCOMPARE(uploads.size(), 0);
        // Accepted: the upload goes ahead at the revision that holds the change.
        window.drive({{"action", "selectRange"}, {"start", 4000000}, {"end", 6000000}});
        window.drive({{"action", "cut"}});
        ctrlEnter(window);
        auto cut = edit;
        cut.revision = 3;
        cut.cuts = {RecordingCut{"c1", 4000000, 6000000}};
        window.setEdit(cut, answer(2));
        QCOMPARE(uploads.size(), 0);  // proposal 3 is still unanswered
        window.setEdit(cut, answer(3));
        QCOMPARE(uploads.size(), 1);
        QCOMPARE(uploads[0][0].toULongLong(), 3ull);
    }
    // U2: Ctrl+Enter during a pointer drag does nothing: the drag's edit is not
    // proposed until release.
    // U3: Try again waits while a cover is being placed, as Save and Upload do.
    // U7, D6: the first Ctrl+Z during a nudge not yet proposed takes back only
    // the nudge (never sent); the next one undoes at the current revision.
    // U8: Shows from finds a one-frame cover whose start is a rounded frame time
    // (30 fps: frame 2 is 66,667 µs).
    // U11: setCoverEdge types a time into Shows from / Until: frame-snapped,
    // proposed as the field's commit proposes it.
    // U13, E3, R19: Enter by focus and state: placing, it waits for the frame (W6); a
    // selected cut is restored only by its Restore button (a row only selects); a focused
    // time field keeps it; it uploads only when Upload has focus.
    // E3 (safety): a plain Enter with the timeline, the viewer or the panel
    // focused never uploads, whatever is selected.
    void plainEnterNeverUploads() {
        ReviewWindow window(options(), config());
        QSignalSpy uploads(&window, &ReviewWindow::uploadRequested);
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        window.activateWindow();
        RecordingEdit edit = twoMasks(2);
        edit.cuts = {RecordingCut{"c1", 11000000, 11500000}};
        window.setEdit(edit);
        auto* panel = window.findChild<ReviewPanel*>();
        const QList<QJsonObject> selections{{{"action", "clearSelection"}}, {{"action", "selectMask"}, {"maskId", "m-blur"}}, {{"action", "selectRange"}, {"start", 1000000}, {"end", 2000000}}};
        for (const auto& select : selections) {
            window.drive(select);
            for (QWidget* focus : {static_cast<QWidget*>(timeline(window)), static_cast<QWidget*>(window.findChild<FrameView*>("frame"))}) {
                focus->setFocus();
                QTest::keyClick(focus, Qt::Key_Return);
                QTest::keyClick(focus, Qt::Key_Enter);
            }
            // A row of Edits: Enter selects it (the panel then rebuilds).
            auto* row = panel->rowFor("cover", "m-solid");
            QVERIFY(row);
            row->setFocus();
            QTest::keyClick(row, Qt::Key_Return);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
        QCOMPARE(uploads.size(), 0);
        QVERIFY(window.isVisible());
    }
    // U9, U10 on a real clip: an exact skim frame stays exact only for the
    // revision it was decoded at, and 100 % decodes source pixels.
    // U21, U22 on a real clip: playback at 100 % decodes source pixels, and an
    // edit that leaves nothing kept ahead of the playhead pauses it there
    // rather than starting over.
    // The cancel rule (#1635): a waiting Upload is cancelled only when what it
    // would export changes (the revision moves for anything but the awaited
    // answer, or the output choice changes), or by a refusal or the timeout.
    // Each row starts an Upload waiting on proposal 1 and fires one thing. A
    // cancelling row then finds no upload or export requested and the cancel on
    // the status line; any other row finds the upload sent once proposal 1's
    // answer arrives.
    void aWaitingUploadIsCancelledOnlyByAChange_data() {
        QTest::addColumn<QString>("trigger");
        QTest::addColumn<bool>("cancels");
        for (const char* row : {"accepted edit", "undo", "redo", "agent edit", "format change", "audio change", "agent config change", "local refusal", "agent refusal", "refusal", "timeout"})
            QTest::newRow(row) << QString::fromLatin1(row) << true;
        for (const char* row : {"hover", "save a copy dialog", "discard dialog", "menu", "inspect", "dismissStatus", "raise", "saved copy", "unchanged push", "key press", "review action", "second upload"})
            QTest::newRow(row) << QString::fromLatin1(row) << false;
    }
    void aWaitingUploadIsCancelledOnlyByAChange() {
        QFETCH(QString, trigger);
        QFETCH(bool, cancels);
        qputenv("PUTGD_FILE_DIALOG", "fallback");
        const auto restore = qScopeGuard([] { qunsetenv("PUTGD_FILE_DIALOG"); });
        // System audio was recorded, so the audio row changes what would export.
        auto o = options();
        o.audioRecorded = o.systemRecorded = true;
        auto c = config();
        c.audio.system = true;
        ReviewWindow window(o, c);
        QSignalSpy uploads(&window, &ReviewWindow::uploadRequested), saves(&window, &ReviewWindow::saveCopyRequested), retries(&window, &ReviewWindow::retryExportRequested), proposals(&window, &ReviewWindow::editProposed), configs(&window, &ReviewWindow::configChanged);
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        RecordingEdit edit;
        edit.revision = 2;
        edit.canUndo = edit.canRedo = true;
        window.setEdit(edit);
        if (trigger == "dismissStatus") window.showError("Export failed: synthetic", false);
        window.drive({{"action", "resetTrim"}});
        ctrlEnter(window);
        QVERIFY(window.inspect()["uploadWaiting"].toBool());
        const auto status = [&] { return window.inspect()["status"].toString(); };
        // The thing that happens.
        if (trigger == "accepted edit") { window.drive({{"action", "selectRange"}, {"start", 4000000}, {"end", 6000000}}); QTest::keyClick(&window, Qt::Key_C); }
        else if (trigger == "undo") window.findChild<QToolButton*>("toolUndo")->click();
        else if (trigger == "redo") window.findChild<QToolButton*>("toolRedo")->click();
        else if (trigger == "agent edit") { auto other = edit; other.revision = 3; window.setEdit(other); }
        else if (trigger == "format change") { for (auto* action : window.findChild<QMenu*>("formatMenu")->actions()) if (action->data().toStringList().value(0) == "webm") action->trigger(); }
        else if (trigger == "audio change") {
            QVERIFY(window.inspect()["audioEffective"].toBool());
            window.findChild<QAction*>("includeAudio")->toggle();
            QCOMPARE(configs.size(), 1);
            QVERIFY(!configs.last().at(0).value<RecordingConfig>().audio.system);
        }
        else if (trigger == "local refusal") QTest::keyClick(&window, Qt::Key_O, Qt::ShiftModifier);  // no cover selected: refused here, never proposed
        else if (trigger == "agent refusal") QCOMPARE(window.drive({{"action", "setCoverEdgeToPlayhead"}, {"edge", "end"}}).code, QString("recording_state"));  // no cover selected
        else if (trigger == "agent config change") { auto webm = config(); webm.format = "webm"; webm.codec = "vp9"; QVERIFY(window.setConfig(webm)); }
        else if (trigger == "refusal") window.setEdit(edit, answer(1, "invalid_request"));
        else if (trigger == "timeout") putgd::test::settle(2300);
        else if (trigger == "hover") {
            // The pointer moves over Upload and rests: Qt asks it for its tooltip.
            auto* button = window.findChild<QPushButton*>("upload");
            const QPoint at = button->rect().center();
            QTest::mouseMove(button, at);
            QHelpEvent rest(QEvent::ToolTip, at, button->mapToGlobal(at));
            QApplication::sendEvent(button, &rest);
            PUTGD_TRY_VERIFY(QToolTip::isVisible());
            QCOMPARE(QToolTip::text(), putgd::Ui::tooltipText(button->toolTip()));
        }
        else if (trigger == "save a copy dialog") { window.findChild<QPushButton*>("saveCopy")->click(); QVERIFY(window.inspect()["fileDialog"].toObject()["open"].toBool()); }
        else if (trigger == "discard dialog") { window.drive({{"action", "discard"}}); QVERIFY(window.inspect()["discardConfirmation"].toObject()["open"].toBool()); }
        else if (trigger == "menu") { auto* menu = window.findChild<QToolButton*>("uploadDestinationMenu")->menu(); menu->popup(window.mapToGlobal(QPoint(20, 20))); PUTGD_TRY_VERIFY(menu->isVisible()); }
        else if (trigger == "inspect") QVERIFY(window.drive({{"action", "inspect"}}).code.isEmpty());
        else if (trigger == "dismissStatus") {
            QVERIFY(status().contains("synthetic"));
            QVERIFY(window.drive({{"action", "dismissStatus"}}).code.isEmpty());
            QVERIFY2(!status().contains("synthetic"), qPrintable(status()));
        }
        else if (trigger == "raise") { window.hide(); QVERIFY(!window.isVisible()); window.reopen({}); QVERIFY(window.isVisible()); }
        else if (trigger == "saved copy") { window.setSavedCopy("/tmp/putgd-review-copy.mp4", 2, c); QCOMPARE(window.inspect()["savedCopy"].toObject()["path"].toString(), QString("/tmp/putgd-review-copy.mp4")); }
        else if (trigger == "unchanged push") window.setEdit(edit);
        else if (trigger == "key press") { QTest::keyClick(&window, Qt::Key_Period); QCOMPARE(window.inspect()["playheadUs"].toDouble(), 33333.0); }
        else if (trigger == "review action") { const auto result = window.drive({{"action", "frameStep"}, {"delta", 1}}); QVERIFY(result.code.isEmpty()); QCOMPARE(result.state["playheadUs"].toDouble(), 33333.0); }
        else if (trigger == "second upload") {
            // The second press keeps the first one's deadline.
            putgd::test::settle(1000);
            ctrlEnter(window);
            QVERIFY2(status().contains("already waiting"), qPrintable(status()));
            const auto left = window.inspect()["uploadDeadlineMs"].toInt();
            QVERIFY2(left > 0 && left < 1100, qPrintable(QString::number(left)));
        }
        else QFAIL("unknown trigger");
        // The accepted-edit, undo and redo rows each made a second proposal, of their own op.
        static const QHash<QString, QString> op{{"accepted edit", "addCut"}, {"undo", "undo"}, {"redo", "redo"}};
        if (op.contains(trigger)) {
            QCOMPARE(proposals.size(), 2);
            QCOMPARE(proposed(proposals)["op"].toString(), op[trigger]);
        }
        // Proposal 1's answer, then the answer to a proposal the trigger made.
        auto accepted = edit;
        accepted.revision = 3;
        window.setEdit(accepted, answer(1));
        if (proposals.size() > 1) { auto later = accepted; later.revision = 4; window.setEdit(later, answer(proposals.last().at(2).toULongLong())); }
        if (cancels) {
            QCOMPARE(uploads.size(), 0);
            QCOMPARE(saves.size(), 0);
            QCOMPARE(retries.size(), 0);
            QVERIFY2(status().contains("The upload didn't start"), qPrintable(status()));
            if (trigger == "timeout") QVERIFY2(status().contains("wasn't confirmed in time"), qPrintable(status()));
            if (trigger == "refusal" || trigger == "local refusal" || trigger == "agent refusal") QVERIFY2(status().contains("wasn't applied"), qPrintable(status()));
        } else {
            QCOMPARE(uploads.size(), 1);
            QCOMPARE(uploads[0][0].toULongLong(), 3ull);
            QCOMPARE(saves.size() + retries.size(), 0);
            QVERIFY2(!status().contains("already waiting"), qPrintable(status()));  // V4: gone once sent
        }
        if (auto* menu = window.findChild<QToolButton*>("uploadDestinationMenu")->menu()) menu->close();
        QToolTip::hideText();
    }
    // #3086: the status row says one thing at a time. The copy just saved is said; once GIF is chosen for a clip over
    // its length limit, the row warns and offers to shorten it, and the earlier copy waits until that is settled.
    void theLengthLimitComesBeforeAnEarlierCopy() {
        ReviewWindow window(options(), config());
        window.setLimits(4000000, 1280);
        window.show();
        const auto row = [&] {
            const auto lines = window.inspect()["statusRow"].toArray();
            return lines.size() == 1 ? lines[0].toObject() : QJsonObject{};
        };
        const auto firstAction = [&] { return row()["actions"].toArray()[0].toObject()["drive"].toObject()["action"].toString(); };
        window.setSavedCopy("/tmp/holiday.mp4", 1, config());
        QCOMPARE(row()["tone"].toString(), QString("success"));
        QCOMPARE(firstAction(), QString("copyPath"));

        QVERIFY(window.drive({{"action", "format"}, {"format", "gif"}}).code.isEmpty());
        QCOMPARE(row()["tone"].toString(), QString("warning"));
        QCOMPARE(firstAction(), QString("trimToLimit"));
        QCOMPARE(window.inspect()["statusFacts"].toArray().size(), 2);

        RecordingEdit shorter;
        shorter.revision = 2;
        shorter.trimEnd = 4000000;
        window.setEdit(shorter);
        QCOMPARE(row()["tone"].toString(), QString("info"));
        QVERIFY(row()["text"].toString().contains("holiday.mp4"));
        QCOMPARE(firstAction(), QString("copyPath"));
    }

    void theTimeIsReadAloud() {
        ReviewWindow window(options(), config());
        auto* time = window.findChild<QLabel*>("time");
        QVERIFY(time && time->text().contains(" / "));
        QCOMPARE(QAccessible::queryAccessibleInterface(time)->text(QAccessible::Name), time->text());
    }
    // U46: dismissing the status leaves the cancel notice; it stays until Upload is pressed again.
    // U44 on a real clip: the decoded frame's own time decides, so the cover set
    // to the playhead covers the frame on screen.
    void aCoverSetToThePlayheadCoversTheFrameOnScreen() {
        QTemporaryDir dir;
        const QString clip = dir.filePath("gops.mkv");
        QVERIFY(test::gopclip::write(clip, 1, 320, 180));
        auto o = options();
        o.workingClip = clip;
        o.durationUs = 1000000;
        o.canvas = QSize(320, 180);
        ReviewWindow window(o, config());
        QSignalSpy proposals(&window, &ReviewWindow::editProposed);
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        RecordingEdit edit;
        edit.revision = 2;
        edit.masks = {mask("m1", "solid", 0, 1000000)};
        edit.masks[0].rect = QRect(10, 10, 100, 60);
        window.setEdit(edit);
        window.drive({{"action", "selectMask"}, {"maskId", "m1"}});
        window.drive({{"action", "seek"}, {"time", 40000}});
        PUTGD_TRY_VERIFY(!window.inspect()["preview"].toObject()["shownUs"].isNull());
        const double shown = window.inspect()["preview"].toObject()["shownUs"].toDouble();
        QVERIFY2(shown >= 40000, qPrintable(QString::number(shown)));
        QVERIFY(window.drive({{"action", "setCoverEdgeToPlayhead"}, {"edge", "end"}}).code.isEmpty());
        const double end = proposed(proposals)["mask"].toObject()["end"].toDouble();
        QVERIFY2(end > shown, qPrintable(QStringLiteral("cover ends at %1, the frame shown is at %2").arg(end).arg(shown)));
    }
    // #3502: a click leaves the playhead between two frames, where the frame at
    // or after it is on screen. Each press shows the frame the clip has beside
    // that one, whether it is shown yet or not, also where the adaptive rate or
    // a still screen left frames out.
    void aStepGoesToTheFrameBesideTheOneOnScreen_data() {
        QTest::addColumn<QList<int>>("times");  // each frame's stored time in ms
        QTest::addColumn<QList<int>>("clicks"); // in us
        const auto onGrid = [](const std::function<bool(int)>& has) {
            QList<int> times;
            for (int i = 0; times.size() < 2 * test::gopclip::gop; ++i) if (has(i)) times.append(int(std::lround(i * 1000.0 / test::gopclip::fps)));
            return times;
        };
        // Both halves of a frame, just after a frame, on one, on its stored time, over the second keyframe and at both ends.
        const QList<int> clicks{0, 33500, 170000, 180000, 190000, 200000, 233000, 985000, 1000000, -1};
        QTest::newRow("every frame") << onGrid([](int) { return true; }) << clicks;
        QTest::newRow("one missing") << onGrid([](int i) { return i != 5; }) << clicks;
        QTest::newRow("three missing") << onGrid([](int i) { return i < 5 || i > 7; }) << clicks;
        QTest::newRow("30 to 15 to 10 a second") << onGrid([](int i) { return i < 4 || (i < 20 ? i % 2 == 0 : i % 3 == 0); }) << clicks;
        QTest::newRow("a still screen") << onGrid([](int i) { return i < 4 || i % 30 == 0; }) << clicks;
        QList<int> between;
        for (int i = 0; i < 2 * test::gopclip::gop; ++i) between.append(i * 37);
        QTest::newRow("between the grid's times") << between << clicks;
    }
    void aStepGoesToTheFrameBesideTheOneOnScreen() {
        QFETCH(QList<int>, times);
        QFETCH(QList<int>, clicks);
        QTemporaryDir dir;
        const QString clip = dir.filePath("gops.mkv");
        QVERIFY(test::gopclip::write(clip, 2, 320, 180, test::gopclip::fps, [&](int i) { return qint64(times[i]); }));
        auto o = options();
        o.workingClip = clip;
        o.durationUs = times.last() * qint64(1000) + 33333;
        o.canvas = QSize(320, 180);
        ReviewWindow window(o, config());
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        // The frame on screen for the playhead, by its place in the clip.
        const auto onScreen = [&] {
            const QJsonValue time = window.inspect()["preview"].toObject()["shownUs"];
            return time.isNull() ? -1 : int(times.indexOf(int(std::lround(time.toDouble() / 1000))));
        };
        const auto playhead = [&] { return qint64(window.inspect()["playheadUs"].toDouble()); };
        const auto goTo = [&](qint64 at) { return window.drive({{"action", "seek"}, {"time", double(at)}}).code.isEmpty(); };
        const int last = int(times.size()) - 1;
        for (const int click : std::as_const(clicks)) {
            const qint64 at = click < 0 ? o.durationUs - 1 : click;
            const auto shown = [&] {
                for (int i = 0; i <= last; ++i) if (times[i] >= std::lround(at / 1000.0)) return i;
                return last;
            }();
            for (const bool wait : {true, false}) for (const int step : {1, -1}) {
                // Another frame first, or the one asked for is there already.
                QVERIFY(goTo(shown > 10 ? 0 : o.durationUs - 1));
                PUTGD_TRY_COMPARE(onScreen(), shown > 10 ? 0 : last);
                QVERIFY(goTo(at));
                if (wait) PUTGD_TRY_COMPARE(onScreen(), shown);
                QTest::keyClick(&window, step > 0 ? Qt::Key_Period : Qt::Key_Comma);
                if (step > 0) QVERIFY2(playhead() >= at, qPrintable(QStringLiteral("Next went back from %1 to %2").arg(at).arg(playhead())));
                else QVERIFY2(playhead() < at || at == 0, qPrintable(QStringLiteral("Previous stayed at %1 or went on: %2").arg(at).arg(playhead())));
                PUTGD_TRY_COMPARE(onScreen(), std::clamp(shown + step, 0, last));
            }
        }
        // From end to end, waiting for each picture, and back with the key held.
        QVERIFY(goTo(0));
        for (int i = 1; i <= last; ++i) {
            QTest::keyClick(&window, Qt::Key_Right);
            PUTGD_TRY_COMPARE(onScreen(), i);
        }
        for (int i = 0; i < last - 2; ++i) QTest::keyClick(&window, Qt::Key_Left);
        PUTGD_TRY_COMPARE(onScreen(), 2);
        for (int i = 0; i < 5; ++i) QTest::keyClick(&window, Qt::Key_Left);
        PUTGD_TRY_COMPARE(onScreen(), 0);
        QCOMPARE(playhead(), qint64(0));
    }
    // r5-neon H6: at 100 % with no cover selected, a click on empty picture or
    // Esc gives held arrows back to frame stepping (no arrow trap).
    // U25 with the rule: Upload sends a pending nudge first and waits for its answer too.
    // U32/U35: the window's output choice is never replaced by a config the
    // resident sent before it saw the choice; the upload carries what the window
    // shows; a stale or busy refusal comes back without Try again.
    // E24, U44, V1 (privacy): Set Out and Set to playhead end after the frame on
    // screen, from that frame's stored time rounded to its grid frame, also for
    // a seek not yet shown; checked through the exporter: the frame on screen is
    // the trim's last kept frame and is covered.
    // U18: a held Enter (auto-repeat) never reaches Upload; Ctrl+Enter does not repeat.
    void aHeldEnterNeverUploads() {
        ReviewWindow window(options(), config());
        QSignalSpy proposals(&window, &ReviewWindow::editProposed), uploads(&window, &ReviewWindow::uploadRequested);
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        RecordingEdit edit;
        edit.revision = 2;
        edit.cuts = {RecordingCut{"c1", 1000000, 2000000}};
        window.setEdit(edit);
        int found = 0;
        for (auto* shortcut : window.findChildren<QShortcut*>())
            if (shortcut->key() == QKeySequence(Qt::CTRL | Qt::Key_Return) || shortcut->key() == QKeySequence(Qt::CTRL | Qt::Key_Enter)) { ++found; QVERIFY(!shortcut->autoRepeat()); }
        QCOMPARE(found, 2);
        timeline(window)->setFocus();
        const auto repeat = [&] { QKeyEvent held(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, QString(), true); QApplication::sendEvent(&window, &held); };
        window.drive({{"action", "selectCut"}, {"cutId", "c1"}});
        repeat();
        QCOMPARE(proposals.size(), 0);
        window.drive({{"action", "clearSelection"}});
        repeat();
        QCOMPARE(uploads.size(), 0);
        QVERIFY(window.isVisible());
    }
    // U23: only the cut's own accepted answer moves the playhead to its seam;
    // an earlier refusal or an unrelated push leaves it alone.
    // D1, W1: every handle resizes from the opposite side, and past it the box
    // flips; corners win with 16 × 16 px targets, a band along each side (6 px
    // outside, 4 px inside) takes that side anywhere along it, and a tiny box
    // keeps a 6 px body at its centre.
    // D1, D3, D5, D7, D8 through the pointer: a press on an unselected cover
    // selects it and nothing moves inside 3 px; the top-left handle keeps the
    // bottom-right corner; Esc or a right press mid-gesture puts the box back
    // and keeps it selected; a placing drag under 6 px or beside the picture
    // creates nothing; at 100 % a click beside the cover deselects it.
    // Q11: skimming past the clip's last frame settles on it as exact (its
    // stored time is earlier than the skim time); no decode loop, no stuck ≈.
    // Q23, Q24 (live m74 run, maximized 1920×1040, 784×434 clip): hover,
    // press and paint agree on every side of a selected box: its west band's
    // centre resizes (the cursor said so), and presses 2 px outside the right
    // and bottom edges resize too. A late press on empty picture takes the grip
    // the pointer just left; one that lands on the cover's body moves it
    // (r5-neon #6), and the drag counts from the real press point.
    // r5-neon #11: the speed button always names its speed and keeps one
    // width, so Play and the frame steps never shift when the speed changes.
    // P9 (real bug): a Shows from time typed but not committed is committed
    // before Upload acts; the upload waits for that edit and sends its answer.
    void typedTimesAreCommittedBeforeUpload() {
        ReviewWindow window(options(), config());
        QSignalSpy proposals(&window, &ReviewWindow::editProposed), uploads(&window, &ReviewWindow::uploadRequested);
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        window.activateWindow();
        RecordingEdit edit;
        edit.revision = 2;
        edit.masks = {mask("m1", "solid", 6000000, 8000000)};
        window.setEdit(edit);
        window.drive({{"action", "selectMask"}, {"maskId", "m1"}});
        auto* field = window.findChild<QLineEdit*>("reviewPanelShowsFromTime");
        QVERIFY(field);
        field->setFocus();
        field->selectAll();
        QTest::keyClicks(field, "0:05.0");
        QCOMPARE(proposals.size(), 0);
        QTest::mouseClick(window.findChild<QPushButton*>("upload"), Qt::LeftButton);
        QCOMPARE(proposals.size(), 1);
        QCOMPARE(proposed(proposals)["mask"].toObject()["start"].toDouble(), 5000000.0);
        QCOMPARE(uploads.size(), 0);  // waits for the edit's answer
        auto typed = edit;
        typed.revision = 3;
        typed.masks[0].start = 5000000;
        window.setEdit(typed, answer(1));
        QCOMPARE(uploads.size(), 1);
        QCOMPARE(uploads[0][0].toULongLong(), 3ull);
    }
    // T6, T8 wiring: a cancelled bar press's trimSelected selects the trim as
    // its Edits row does; zoom actions during a timeline drag say they were
    // ignored instead of claiming success.
    // Sol r2 W3: the live cover's base is asked for again when another cover
    // changes; an answer to the first request arriving late is dropped and the
    // newer one still awaited (request tags count down from the top).
    // Sol r2 W4: a cover edge preview's answer is shown while it lasts; once
    // the preview ends, one still on its way is dropped.
    // Sol r3 W4: a second edge drag that takes over while the first one's
    // frame is held for its answer has a tag of its own: the first drag's
    // late frame never paints during it.
    // Sol r2 W8: a typed cut time the resident snaps back to the edge it had
    // is accepted with no change; the field shows the cut's time again.
    // Sol r2 R1: leaving the viewer straight from a grip starts the late-press
    // clock, so a press on re-entry long after is not taken as late.
    // A7: placeMask takes exactly one of rect and at, both in whole canvas pixels.
    // W5 (real bug): Save a copy after a typed change waits for its answer;
    // refused, no copy is saved (never the earlier edit); accepted, the copy
    // is saved at the new revision.
    void saveACopyWaitsForTypedChanges() {
        qputenv("PUTGD_FILE_DIALOG", "fallback");
        const auto restore = qScopeGuard([] { qunsetenv("PUTGD_FILE_DIALOG"); });
        QTemporaryDir dir;
        ReviewWindow window(options(), config());
        QSignalSpy proposals(&window, &ReviewWindow::editProposed), saves(&window, &ReviewWindow::saveCopyRequested);
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        window.activateWindow();
        RecordingEdit edit;
        edit.revision = 2;
        edit.masks = {mask("m1", "solid", 6000000, 8000000)};
        window.setEdit(edit);
        window.drive({{"action", "selectMask"}, {"maskId", "m1"}});
        auto* field = window.findChild<QLineEdit*>("reviewPanelShowsFromTime");
        const auto chooseFile = [&](const QString& name) {
            QFileDialog* chooser = nullptr;
            PUTGD_TRY_VERIFY((chooser = window.findChild<FileDialog*>()->fallbackDialog()) && chooser->isVisible());
            chooser->selectFile(dir.filePath(name));
            QMetaObject::invokeMethod(chooser, "accept");
        };
        for (const bool refused : {true, false}) {
            field->setFocus();
            field->selectAll();
            QTest::keyClicks(field, refused ? "0:05.0" : "0:04.0");
            const auto before = proposals.size();
            QVERIFY(window.drive({{"action", "saveCopyDialog"}}).code.isEmpty());
            QCOMPARE(proposals.size(), before + 1);
            chooseFile(refused ? "refused" : "accepted");
            QCOMPARE(saves.size(), 0);  // waits for the typed change's answer
            const auto seq = proposals.last().at(2).toULongLong();
            if (refused) {
                // Sol r2 R2: while the chosen copy waits, Save a copy can't open again.
                QCOMPARE(window.drive({{"action", "saveCopyDialog"}}).code, QString("recording_state"));
                window.setEdit(edit, answer(seq, "invalid_request"));
                QCOMPARE(saves.size(), 0);
                QVERIFY(window.inspect()["status"].toString().contains("No copy was saved"));
            } else {
                auto typed = edit;
                typed.revision = 3;
                typed.masks[0].start = 4000000;
                window.setEdit(typed, answer(seq));
                QCOMPARE(saves.size(), 1);
                QCOMPARE(saves[0][1].toULongLong(), 3ull);
                edit = typed;
            }
        }
        // The acceptance run (Plasma, recording_cut_empty): a typed cut Ends
        // is committed by the press on Save, and its refusal comes back before
        // the release clicks Save. No dialog opens and no copy is saved.
        edit.revision = 4;
        edit.cuts = {RecordingCut{"c1", 3000000, 4000000}};
        window.setEdit(edit);
        window.drive({{"action", "selectCut"}, {"cutId", "c1"}});
        auto* ends = window.findChild<QLineEdit*>("reviewPanelCutEndsTime");
        QVERIFY(ends);
        ends->setFocus();
        ends->selectAll();
        QTest::keyClicks(ends, "0:32.0");
        auto* save = window.findChild<QPushButton*>("saveCopy");
        const auto before = proposals.size();
        QTest::mousePress(save, Qt::LeftButton);
        QCOMPARE(proposals.size(), before + 1);
        window.setEdit(edit, answer(proposals.last().at(2).toULongLong(), "recording_cut_empty"));
        rightClickWhileHeld(save);  // U4
        releaseNow(save);
        QVERIFY(!window.inspect()["fileDialog"].toObject()["open"].toBool());
        QVERIFY(window.inspect()["status"].toString().contains("o copy was saved"));
        // U1: a double-click's second press and release open nothing either.
        doubleClickTail(save);
        QVERIFY(!window.inspect()["fileDialog"].toObject()["open"].toBool());
        QCOMPARE(saves.size(), 1);
    }
    // W5 for Upload (docs review of #1791): a press on Upload commits a typed
    // cover Until; the resident refuses it before the release clicks Upload.
    // Nothing is uploaded (never the earlier edit with pixels left uncovered)
    // and the status says so.
    // U2: a press on Upload whose release lands outside it clicks nothing; the
    // refusal it saw is gone, so Enter on the focused Upload later uploads.
    // P18: with trims or cuts the transport shows the recording time too.
    // F1, F2 on a real clip: an edge drag drops the skim picture at once; a
    // skim that ends without a press gives way to the playhead frame after
    // 250 ms, and one that comes back within 250 ms carries on.
    // F6: a selected cut's Starts / Ends fields adjust it as dragging its edges does.
    // R28, P13: a placement follows a new time selection; a click that clears
    // the selection leaves its time as it was.
    // E1, E4, E5: the window's keys work from the timeline's or the viewer's
    // focus; a text field keeps its own.
    // C3, A14, A5: a click on the timeline while playing seeks and keeps
    // playing; a scrub pauses and keeps the time selection; a click on a cover
    // bar selects it without moving the playhead.
    // D4 (privacy): while a cover moves, its effect follows the box. The frame
    // without it is asked for (pending, the old place still covered, until it
    // arrives), and the live state ends only once the frame for the committed
    // edit is shown.
    // W4: a released edge drag keeps its frame until the proposal is answered,
    // then switches once; a cut edge shows the kept side. W9: a refused cut
    // gives its range back.
    // T15 (window side), W3: a click on the timeline while playing seeks and
    // plays on, a drag there stays paused; a click on the picture while
    // playing pauses and selects nothing.
    // W17: Enter in a panel time field commits and hands the keys back to the
    // timeline; Esc on changed text reverts it first.
    // U27: the resident's retry asks only for the window's guard; the window
    // then doesn't ask for a second retry itself.
    // U29: a paused playback's queued frames and end are dropped: its end never
    // seeks after the user paused.
    // #3103: the frame left on screen can come from before or after the time that couldn't be read. The message
    // names its time and never calls it earlier.
    void thePreviewErrorNamesTheFrameStillShown() {
        ReviewWindow window(options(), config());
        auto* view = window.findChild<FrameView*>("frame");
        QVERIFY(view);
        const QString error = QStringLiteral("Couldn't read the recording at 0:03.0.");
        view->setPreviewError(error);
        QCOMPARE(view->previewErrorText(), error);
        QImage frame(64, 36, QImage::Format_RGB32);
        frame.fill(Qt::gray);
        for (const auto& [at, text] : {std::pair<qint64, QString>{1000000, "0:01.0"}, {6000000, "0:06.0"}}) {
            view->setFrame(frame, at);
            view->setPreviewError(error);
            QCOMPARE(view->previewErrorText(), error + QStringLiteral(" Still showing the frame from %1.").arg(text));
        }
    }

    // #3343: GNOME tiles a window dropped at the screen's edge only if it could be resized.
    void theBarCannotBeResizedByTheDesktop() {
        ControlBar::Options o;
        o.targetLabel = "Region"; o.formats = {"mp4"}; o.codecs = {{"mp4", QJsonArray{"h264"}}};
        ControlBar bar(o, config());
        qint64 recorded = 5000000;
        bar.setTimeSource([&recorded] { return recorded; });
        bar.show();
        QSet<int> widths;
        for (const char* state : {"ready", "recording", "paused"}) {
            bar.setState(state);
            QVERIFY(bar.minimumSize() == bar.size() && bar.maximumSize() == bar.size());
            widths.insert(bar.width());
        }
        QVERIFY(widths.size() > 1);
        // The dot and Stop that stay when the whole screen is recorded.
        bar.setHandleWhileRecording(true);
        bar.setState("recording");
        QVERIFY(bar.width() < *std::min_element(widths.cbegin(), widths.cend()));
        QVERIFY(bar.minimumSize() == bar.size() && bar.maximumSize() == bar.size());
        bar.setHandleWhileRecording(false);
        // After 100 minutes the time is longer, and the bar grows with it.
        bar.setState("recording");
        const int before = bar.width();
        recorded = 6005000000;
        PUTGD_TRY_VERIFY(bar.width() > before);
        QVERIFY(bar.minimumSize() == bar.size() && bar.maximumSize() == bar.size());
    }
    // While recording, Stop keeps the clip and Discard only asks.
    void stoppingKeepsTheClipAndDiscardStillAsks() {
        ControlBar::Options o;
        o.targetLabel = "Region"; o.formats = {"mp4"}; o.codecs = {{"mp4", QJsonArray{"h264"}}};
        ControlBar bar(o, config());
        bar.setState("recording"); bar.show();
        auto* stop = bar.findChild<QPushButton*>("stop");
        auto* discard = bar.findChild<QPushButton*>("cancel");
        QVERIFY(stop && discard);
        QSignalSpy stopped(&bar, &ControlBar::stopRequested), cancelled(&bar, &ControlBar::cancelRequested);
        stop->click(); QCOMPARE(stopped.size(), 1); QCOMPARE(cancelled.size(), 0);
        discard->click(); QVERIFY(bar.confirming()); QCOMPARE(cancelled.size(), 0);
        bar.findChild<QPushButton*>("keepRecording")->click(); QVERIFY(!bar.confirming()); QCOMPARE(cancelled.size(), 0);
    }

    // #3340: a folder chooser with no folder to start in opens in the home folder, never where the desktop likes.
    void aFolderChooserAlwaysStartsInAFolder() {
        const auto before = qgetenv("PUTGD_FILE_DIALOG");
        const auto restore = qScopeGuard([&before] { before.isEmpty() ? qunsetenv("PUTGD_FILE_DIALOG") : qputenv("PUTGD_FILE_DIALOG", before); });
        qputenv("PUTGD_FILE_DIALOG", "fallback");
        QTemporaryDir set;
        // Not home, where Qt's own window would start by itself.
        const auto back = qScopeGuard([was = QDir::currentPath()] { QDir::setCurrent(was); });
        QVERIFY(QDir::setCurrent(set.path()));
        QWidget owner;
        owner.show();
        for (const auto& [folder, opens] : {std::pair<QString, QString>{{}, QDir::homePath()}, {".", QDir::homePath()}, {set.filePath("gone"), QDir::homePath()}, {set.path(), set.path()}}) {
            FileDialog chooser(&owner);
            QVERIFY(chooser.open({FileDialog::Mode::Folder, "Choose the output folder", folder, {}, {}}, [](const FileDialog::Result&) {}));
            PUTGD_TRY_VERIFY(chooser.fallbackDialog());
            QCOMPARE(chooser.fallbackDialog()->directory().canonicalPath(), QDir(opens).canonicalPath());
            chooser.cancel();
        }
    }
    // #2405: encrypted, what goes out is a page: a refused export is said by the page's size (a 10 MB clip fits a
    // 12 MB limit, its page doesn't), and the switcher offers only destinations that take the encrypted page; choosing
    // one turns Upload back on, so the kept export goes there without exporting again.
    // A clip over its destination's limit is said above Upload before anything exports, with
    // its size and the limit; the switcher offers only destinations that would take it, and
    // Upload goes to the one chosen. An estimate warns; an exact size (a refused export) also
    // keeps Upload to that destination off.
    // "Other uploads go to": an image host takes the GIF itself, and an MP4 goes to the destination it links,
    // said in the destination menu as the format changes; Upload names no destination, so the resident follows the link.
    void imageHostSendsVideoToItsLinkedDestination() {
        auto o = options();
        o.destination = "Pics";
        o.uploadSummary = "Upload to Pics · Shared link";
        o.upload = QJsonObject{{"profileId", "pics"}, {"label", "Pics"}, {"fileRules", QJsonObject{{"acceptedTypes", QJsonArray{"png", "gif", "webp"}}}}, {"otherUploads", "r2"},
            {"alternatives", QJsonArray{QJsonObject{{"profileId", "r2"}, {"label", "R2"}, {"fileRules", QJsonObject{}}, {"summary", "Upload to R2 · Shared link"}, {"sharingMode", "share"}, {"links", true}}}}};
        ReviewWindow window(o, config());
        QSignalSpy uploads(&window, &ReviewWindow::uploadRequested);
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        RecordingEdit edit;
        edit.revision = 1;
        window.setEdit(edit);
        auto state = window.inspect()["upload"].toObject();
        QCOMPARE(state["profileId"].toString(), QString("r2"));
        QVERIFY(state["followed"].toBool());
        QVERIFY(!state["chosen"].toBool());
        QVERIFY(state["warning"].isNull());
        QVERIFY(!state["blocked"].toBool());
        QVERIFY(!state["switcherShown"].toBool());
        auto* menu = window.findChild<QToolButton*>("uploadDestinationMenu");
        QVERIFY(menu && menu->isVisible());
        QVERIFY2(menu->text().startsWith("R2"), qPrintable(menu->text()));
        QVERIFY2(menu->toolTip().contains("Pics doesn't accept MP4, so this clip goes to R2"), qPrintable(menu->toolTip()));
        // A GIF is the image host's own.
        for (auto* action : window.findChild<QMenu*>("formatMenu")->actions()) if (action->data().toStringList().value(0) == "gif") action->trigger();
        state = window.inspect()["upload"].toObject();
        QCOMPARE(state["profileId"].toString(), QString("pics"));
        QVERIFY(!state["followed"].toBool());
        QVERIFY2(menu->text().startsWith("Pics"), qPrintable(menu->text()));
        // Back to MP4: Upload sends no destination of its own, and the resident sends it where the link says.
        for (auto* action : window.findChild<QMenu*>("formatMenu")->actions()) if (action->data().toStringList().value(0) == "mp4") action->trigger();
        QVERIFY(window.findChild<QPushButton*>("upload")->isEnabled());
        window.findChild<QPushButton*>("upload")->click();
        QCOMPARE(uploads.size(), 1);
        QVERIFY(uploads[0][2].toString().isEmpty());
        // #2962: the format's description says its title. Orca skips the whole of it when it repeats the chosen format.
        const auto* format = window.findChild<QComboBox*>("format");
        QVERIFY(format->accessibleDescription().startsWith(format->accessibleName() + "\n"));
        QVERIFY(!format->accessibleDescription().contains(format->currentText()));
    }
    // Sol R1 S1/S3/S4: exporting disables FormatBox and System audio, exposes
    // cancelExport via drive() while exporting, and opening EditsRail with a
    // cut selected keeps focus inside the rail so Esc closes the rail.

    // #2536: sticky Redact / Blur stays armed across consecutive placements,
    // rejects accidental micro-drags, lets handle drags resize without leaving
    // the tool, supports Escape / Select / active-button exit, and keeps
    // Delete / Undo / Upload predictable and safe.
    void stickyRedactAndBlurPlacementAndMicroDragRefusal() {
        QTemporaryDir dir;
        const QString clip = dir.filePath("sticky.mkv");
        QVERIFY(test::gopclip::write(clip, 1, 640, 360));
        auto o = options();
        o.workingClip = clip;
        o.durationUs = 1000000;
        o.canvas = QSize(640, 360);
        ReviewWindow window(o, config());
        QSignalSpy proposals(&window, &ReviewWindow::editProposed), uploads(&window, &ReviewWindow::uploadRequested);
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        window.activateWindow();
        RecordingEdit edit;
        edit.revision = 2;
        edit.canUndo = true;
        window.setEdit(edit);
        PUTGD_TRY_VERIFY(!window.inspect()["preview"].toObject()["shownUs"].isNull());

        auto* view = window.findChild<FrameView*>("frame");
        auto* redactBtn = window.findChild<QToolButton*>("toolRedact");
        auto* blurBtn = window.findChild<QToolButton*>("toolBlur");
        auto* selectBtn = window.findChild<QToolButton*>("toolSelect");
        auto* uploadBtn = window.findChild<QPushButton*>("upload");
        QVERIFY(view && redactBtn && blurBtn && selectBtn && uploadBtn);

        // Arm Redact via toolbar click; consecutive drags stay armed without re-clicking.
        redactBtn->click();
        QCOMPARE(window.inspect()["armed"].toString(), QString("solid"));
        QVERIFY(redactBtn->isChecked());
        QVERIFY(uploadBtn->isEnabled());
        PUTGD_TRY_VERIFY(!window.inspect()["viewer"].toObject()["placeWaiting"].toBool());
        const QRect img = view->imageRect();
        QVERIFY(img.width() > 200 && img.height() > 120);

        // Drag 1: places redaction 1 and stays armed in Redact.
        drag(view, img.topLeft() + QPoint(20, 20), img.topLeft() + QPoint(110, 70));
        QCOMPARE(proposals.size(), 1);
        QCOMPARE(proposed(proposals)["op"].toString(), QString("addMask"));
        QCOMPARE(window.inspect()["armed"].toString(), QString("solid"));
        QVERIFY(redactBtn->isChecked());

        // Simulate resident accepting cover 1 -> becomes selected while Redact stays armed.
        edit.revision = 3;
        auto m1 = mask("m1", "solid", 0, o.durationUs);
        m1.rect = QRect(40, 40, 200, 120);
        edit.masks = {m1};
        window.setEdit(edit, answer(1));
        QCOMPARE(window.inspect()["selectedMaskId"].toString(), QString("m1"));
        QCOMPARE(window.inspect()["armed"].toString(), QString("solid"));

        // Drag 2 on open area immediately places redaction 2 without re-clicking Redact.
        drag(view, img.bottomRight() - QPoint(140, 80), img.bottomRight() - QPoint(30, 20));
        QCOMPARE(proposals.size(), 2);
        QCOMPARE(proposed(proposals)["op"].toString(), QString("addMask"));
        QCOMPARE(window.inspect()["armed"].toString(), QString("solid"));

        // Micro-drags (< 4 px or < 6x6 px) on open area create NO stray micro-cover.
        const QPoint openPt = img.bottomLeft() + QPoint(20, -20);
        drag(view, openPt, openPt + QPoint(2, 2));
        drag(view, openPt, openPt + QPoint(4, 3));
        QCOMPARE(proposals.size(), 2);
        QCOMPARE(window.inspect()["armed"].toString(), QString("solid"));

        // Re-select m1 and resize it by its bottom-right handle while Redact is STILL armed!
        window.drive({{"action", "selectMask"}, {"maskId", "m1"}});
        QCOMPARE(window.inspect()["armed"].toString(), QString("solid"));
        const auto grips = view->selectedGeometry()["grips"].toArray();
        QCOMPARE(grips.size(), 8);
        const QPoint br(qRound(grips[4].toArray()[0].toDouble()), qRound(grips[4].toArray()[1].toDouble()));
        drag(view, br, br + QPoint(25, 15));
        QCOMPARE(proposals.size(), 3);
        QCOMPARE(proposed(proposals)["op"].toString(), QString("updateMask"));
        QCOMPARE(window.inspect()["armed"].toString(), QString("solid"));

        // Mid-drag Escape cancels ONLY the in-progress drag and keeps Redact armed.
        QTest::mousePress(view, Qt::LeftButton, {}, openPt);
        QMouseEvent move(QEvent::MouseMove, QPointF(openPt + QPoint(40, 30)), view->mapToGlobal(QPointF(openPt + QPoint(40, 30))), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view, &move);
        QVERIFY(view->dragging());
        QTest::keyClick(view, Qt::Key_Escape);
        QVERIFY(!view->dragging());
        QCOMPARE(proposals.size(), 3);
        QCOMPARE(window.inspect()["armed"].toString(), QString("solid"));

        // Delete removes the selected cover while keeping Redact armed.
        QTest::keyClick(view, Qt::Key_Delete);
        QCOMPARE(proposals.size(), 4);
        QCOMPARE(proposed(proposals)["op"].toString(), QString("removeMask"));
        QCOMPARE(window.inspect()["armed"].toString(), QString("solid"));

        // Undo works directly while Redact is armed; Redo cancels a pending
        // keyboard nudge so the 350 ms timer cannot overwrite the redone box.
        QVERIFY(window.drive({{"action", "undo"}}).code.isEmpty());
        QCOMPARE(proposals.size(), 5);
        QCOMPARE(proposed(proposals)["op"].toString(), QString("undo"));
        QCOMPARE(window.inspect()["armed"].toString(), QString("solid"));
        edit.revision = 4;
        edit.canRedo = true;
        window.setEdit(edit, answer(5));
        window.drive({{"action", "selectMask"}, {"maskId", "m1"}});
        view->setFocus(Qt::TabFocusReason);
        QTest::keyClick(view, Qt::Key_Right);  // starts pending 350 ms keyboard nudge
        QVERIFY(window.drive({{"action", "redo"}}).code.isEmpty());
        QCOMPARE(proposals.size(), 6);
        QCOMPARE(proposed(proposals)["op"].toString(), QString("redo"));
        PUTGD_COMPARE_STEADY(proposals.size(), 6, 450);  // no delayed updateMask from cancelled nudge

        // Escape when not dragging exits placement mode back to Select.
        QTest::keyClick(&window, Qt::Key_Escape);
        QVERIFY(window.inspect()["armed"].isNull());
        QVERIFY(selectBtn->isChecked());

        // Arm Blur, toggle off by clicking active Blur button again, then arm & exit via Select.
        blurBtn->click();
        QCOMPARE(window.inspect()["armed"].toString(), QString("blur"));
        blurBtn->click();
        QVERIFY(window.inspect()["armed"].isNull());
        blurBtn->click();
        QCOMPARE(window.inspect()["armed"].toString(), QString("blur"));
        selectBtn->click();
        QVERIFY(window.inspect()["armed"].isNull());
        QVERIFY(selectBtn->isChecked());
        QCOMPARE(uploads.size(), 0);
    }

    // #2538: 3+ full-clip redactions never evict lane 1 for the +n chip,
    // dragging the timeline divider expands upward to stack N lanes with full
    // hit-testing/edge-drag across lanes 0..N-1, and vertical lane scrolling
    // plus window-resize clamping keep the video stage usable.
    void multiLaneTimelineNeverEvictsLaneOneAndExpandsUpward() {
        ReviewWindow window(options(), config());
        QSignalSpy proposals(&window, &ReviewWindow::editProposed);
        window.resize(1280, 860);
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        window.activateWindow();

        auto* tl = timeline(window);
        auto* view = window.findChild<FrameView*>("frame");
        auto* divider = window.findChild<QWidget*>("timelineDivider");
        QVERIFY(tl && view && divider);

        // Regression test for #2538: 3 full-clip redactions at compact default height
        // must keep BOTH visible lanes populated (never evicting lane 1 for +n).
        RecordingEdit edit;
        edit.revision = 2;
        edit.masks = {
            mask("m1", "solid", 0, duration),
            mask("m2", "solid", 0, duration),
            mask("m3", "blur", 0, duration),
        };
        window.setEdit(edit);
        auto tlState = window.inspect()["timeline"].toObject();
        QCOMPARE(tlState["totalLanes"].toInt(), 3);
        QCOMPARE(tlState["lanes"].toInt(), 2);
        QCOMPARE(tlState["hiddenCovers"].toInt(), 1);
        int visibleBars = 0;
        QSet<int> ys;
        for (const char* id : {"m1", "m2", "m3"}) {
            if (const QRect r = tl->coverBarRect(QString::fromLatin1(id)); !r.isEmpty()) {
                ++visibleBars;
                ys.insert(r.top());
            }
        }
        QCOMPARE(visibleBars, 2);
        QCOMPARE(ys.size(), 2);

        // Add 2 more full-clip redactions (total 5) -> compact still shows 2 full lanes + 3 hidden.
        edit.revision = 3;
        edit.masks.append(mask("m4", "solid", 0, duration));
        edit.masks.append(mask("m5", "blur", 0, duration));
        window.setEdit(edit);
        tlState = window.inspect()["timeline"].toObject();
        QCOMPARE(tlState["totalLanes"].toInt(), 5);
        QCOMPARE(tlState["lanes"].toInt(), 2);
        QCOMPARE(tlState["hiddenCovers"].toInt(), 3);
        QVERIFY(tlState["maxLaneScroll"].toInt() > 0);

        // Vertical lane scrolling works via scrollLanes when overflowing.
        QVERIFY(window.drive({{"action", "scrollLanes"}, {"offset", 0}}).code.isEmpty());
        QVERIFY(!tl->coverBarRect("m1").isEmpty());
        QVERIFY(!tl->coverBarRect("m2").isEmpty());
        QVERIFY(tl->coverBarRect("m5").isEmpty());

        // Drag the divider upward by 80 px -> timeline grows, stage keeps sane height.
        const int compactH = tl->height();
        const QPoint divCenter = divider->rect().center();
        const QPointF gFrom = divider->mapToGlobal(QPointF(divCenter));
        const QPointF gTo = gFrom - QPointF(0, 80);
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(divCenter), gFrom, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(divider, &press);
        QMouseEvent move(QEvent::MouseMove, QPointF(divCenter) - QPointF(0, 80), gTo, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(divider, &move);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(divCenter) - QPointF(0, 80), gTo, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(divider, &release);
        QVERIFY2(tl->height() >= compactH + 70, qPrintable(QStringLiteral("expected expanded height >= %1, got %2").arg(compactH + 70).arg(tl->height())));
        QVERIFY(view->height() >= 180);

        // Expand to fit all 5 lanes via recording.review timelineHeight -> 5 stacked lines, 0 hidden.
        QVERIFY(window.drive({{"action", "timelineHeight"}, {"lanes", 5}}).code.isEmpty());
        tlState = window.inspect()["timeline"].toObject();
        QCOMPARE(tlState["lanes"].toInt(), 5);
        QCOMPARE(tlState["totalLanes"].toInt(), 5);
        QCOMPARE(tlState["hiddenCovers"].toInt(), 0);
        QCOMPARE(window.drive({{"action", "scrollLanes"}, {"offset", 10}}).code, QString("recording_state"));

        // All 5 cover bars live on 5 distinct non-overlapping rows.
        QList<QRect> bars;
        for (const char* id : {"m1", "m2", "m3", "m4", "m5"}) {
            const QRect r = tl->coverBarRect(QString::fromLatin1(id));
            QVERIFY2(!r.isEmpty(), id);
            bars.append(r);
        }
        for (int i = 1; i < bars.size(); ++i) QVERIFY2(bars[i].top() > bars[i - 1].bottom(), "lanes must not overlap");

        // Delete is blocked during active timeline and divider drags (even when Redact is armed).
        window.drive({{"action", "armRedact"}});
        window.drive({{"action", "selectMask"}, {"maskId", "m5"}});
        const QRect m5Bar = tl->coverBarRect("m5");
        const QPoint m5Right(m5Bar.right(), m5Bar.center().y());
        QTest::mousePress(tl, Qt::LeftButton, {}, m5Right);
        QMouseEvent tlMove(QEvent::MouseMove, QPointF(m5Right - QPoint(20, 0)), tl->mapToGlobal(QPointF(m5Right - QPoint(20, 0))), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(tl, &tlMove);
        QVERIFY(tl->dragging());
        QTest::keyClick(tl, Qt::Key_Delete);
        QTest::keyClick(&window, Qt::Key_Delete);
        QCOMPARE(proposals.size(), 0);
        QTest::keyClick(&window, Qt::Key_Escape);
        QVERIFY(!tl->dragging());
        QMouseEvent tlRelease(QEvent::MouseButtonRelease, QPointF(m5Right - QPoint(20, 0)), tl->mapToGlobal(QPointF(m5Right - QPoint(20, 0))), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(tl, &tlRelease);

        // Also verify Delete/Backspace are blocked when an Edits row retains keyboard focus during a divider drag.
        QVERIFY(window.drive({{"action", "panel"}, {"open", true}}).code.isEmpty());
        auto* panel = window.findChild<ReviewPanel*>();
        QVERIFY(panel);
        auto* coverRow = panel->rowFor(QStringLiteral("cover"), QStringLiteral("m5"));
        QVERIFY(coverRow);
        coverRow->setFocus(Qt::TabFocusReason);
        QVERIFY(coverRow->hasFocus());

        const QPoint divMid = divider->rect().center();
        const QPointF divGlobal = divider->mapToGlobal(QPointF(divMid));
        QMouseEvent divPress(QEvent::MouseButtonPress, QPointF(divMid), divGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(divider, &divPress);
        QMouseEvent divMove(QEvent::MouseMove, QPointF(divMid) - QPointF(0, 12), divGlobal - QPointF(0, 12), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(divider, &divMove);
        QVERIFY(coverRow->hasFocus());
        QTest::keyClick(coverRow, Qt::Key_Delete);
        QTest::keyClick(coverRow, Qt::Key_Backspace);
        QTest::keyClick(divider, Qt::Key_Delete);
        QTest::keyClick(&window, Qt::Key_Delete);
        QCOMPARE(proposals.size(), 0);
        QTest::keyClick(&window, Qt::Key_Escape);
        QMouseEvent divRelease(QEvent::MouseButtonRelease, QPointF(divMid) - QPointF(0, 12), divGlobal - QPointF(0, 12), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(divider, &divRelease);
        QVERIFY(window.drive({{"action", "panel"}, {"open", false}}).code.isEmpty());
        window.drive({{"action", "cancelPlacement"}});

        // Hit-testing & edge-dragging on lane 4 (m5's right edge) proposes updateMask cleanly.
        drag(tl, m5Right, m5Right - QPoint(80, 0));
        QCOMPARE(proposals.size(), 1);
        QCOMPARE(proposed(proposals)["op"].toString(), QString("updateMask"));
        QCOMPARE(proposed(proposals)["maskId"].toString(), QString("m5"));
        QVERIFY(proposed(proposals)["mask"].toObject()["end"].toDouble() < double(duration));

        // End followed by Down on the divider with 64 overlapping covers shrinks visibly on the first Down press.
        edit.revision = 4;
        edit.masks.clear();
        for (int i = 0; i < 64; ++i) edit.masks.append(mask(QStringLiteral("c%1").arg(i + 1), "solid", 0, duration));
        window.setEdit(edit);
        divider->setFocus(Qt::TabFocusReason);
        QTest::keyClick(divider, Qt::Key_End);
        const int maxExpandedH = tl->height();
        QTest::keyClick(divider, Qt::Key_Down);
        QVERIFY2(tl->height() < maxExpandedH, qPrintable(QStringLiteral("expected Down after End to shrink from %1, got %2").arg(maxExpandedH).arg(tl->height())));

        // Shrinking the window clamps timeline height so the video stage stays >= 180 px,
        // for as long as the lanes are above their own smallest height; below that the stage gives way (#3045).
        window.resize(1280, 640);
        QCoreApplication::processEvents();
        QVERIFY2(view->height() >= 180, qPrintable(QStringLiteral("stage height %1 < 180").arg(view->height())));
    }
    // #3369: a message that gets a row of its own above the picture takes the room from the open timeline, not from the picture.
    void aLateMessageLeavesThePictureItsRoom() {
        // The first message comes only after the timeline is open: its row has never been on screen before.
        const auto noDelay = qScopeGuard([] { qunsetenv("PUTGD_RECORD_REVIEW_DELAY_MS"); });
        qputenv("PUTGD_RECORD_REVIEW_DELAY_MS", "500");
        ReviewWindow window(options(), config());
        window.show();
        QVERIFY(putgd::test::waitForWindowExposed(&window));
        window.resize(window.minimumWidth(), window.minimumHeight() + 240);
        QCoreApplication::processEvents();
        auto* view = window.findChild<FrameView*>("frame");
        auto* band = window.findChild<QWidget*>("viewerToolBand");
        QVERIFY(view && band);
        RecordingEdit edit;
        edit.revision = 2;
        for (int i = 0; i < 64; ++i) edit.masks.append(mask(QStringLiteral("c%1").arg(i + 1), "solid", 0, duration));
        window.setEdit(edit);
        // On a slow machine the message can be there already. A picture takes it away.
        QImage picture(1280, 720, QImage::Format_RGB32);
        picture.fill(Qt::gray);
        view->setFrame(picture, 0);
        QVERIFY(!band->isVisible());
        QVERIFY(window.drive({{"action", "timelineHeight"}, {"lanes", 64}}).code.isEmpty());
        const int alone = timeline(window)->height();
        QCOMPARE(view->height(), 180);
        for (int time = 0; time < 2; ++time) {
            // The clip isn't there, so asking for its picture ends in the message.
            QVERIFY(window.drive({{"action", "retryPreview"}}).code.isEmpty());
            PUTGD_TRY_VERIFY(band->isVisible());
            QCOMPARE(view->height(), 180);
            QCOMPARE(timeline(window)->height(), alone - band->height());
            // The timeline has its height back once the message is gone.
            view->setFrame(picture, 0);
            QVERIFY(!band->isVisible());
            QCOMPARE(timeline(window)->height(), alone);
            QCOMPARE(view->height(), 180);
        }
    }
    // #2708: lost with auto-scroll off, the scrolling capture's bar says to
    // scroll back and its Auto-scroll button is off (the session refuses it
    // there); scroll.inspect reads the same rule. The bar keeps its one size.
    void scrollBarTurnsAutoScrollOffWhileLost() {
        ScrollBar bar;
        bar.setFinishKey(QStringLiteral("Esc"));
        bar.setHeight(12340);
        bar.setPicture(true);
        bar.show();
        QVERIFY(putgd::test::waitForWindowExposed(&bar));
        const QSize size = bar.size();
        auto* state = bar.findChild<QLabel*>(QStringLiteral("state"));
        auto* hint = bar.findChild<QLabel*>(QStringLiteral("hint"));
        auto* autoScroll = bar.findChild<QPushButton*>(QStringLiteral("autoScroll"));
        auto* done = bar.findChild<QPushButton*>(QStringLiteral("done"));
        QVERIFY(state && hint && autoScroll && done);
        bar.setState(QStringLiteral("following"));
        QVERIFY(autoScroll->isEnabled());
        // #2998: a screen reader gets the height that the bar shows.
        auto* height = bar.findChild<QLabel*>(QStringLiteral("height"));
        QVERIFY(height);
        QCOMPARE(height->accessibleName(), QStringLiteral("Height so far: ") + ScrollBar::heightText(12340));
        bar.setHeight(1548);
        QCOMPARE(height->accessibleName(), QStringLiteral("Height so far: ") + ScrollBar::heightText(1548));
        bar.setHeight(12340);
        bar.setState(QStringLiteral("lost"));
        QCOMPARE(state->text(), QStringLiteral("Lost the page"));
        QCOMPARE(hint->text(), QStringLiteral("Scroll back a little"));
        QVERIFY(!autoScroll->isEnabled());
        QCOMPARE(autoScroll->toolTip(), QStringLiteral("Not available while the page is lost"));
        QVERIFY(done->isEnabled());
        // Auto-scroll on and going back for the page: the button pauses it.
        bar.setAutoScroll(true);
        QVERIFY(autoScroll->isEnabled());
        bar.setAutoScroll(false);
        QVERIFY(!ScrollBar::autoScrollAvailable(QStringLiteral("lost"), false));
        QVERIFY(ScrollBar::autoScrollAvailable(QStringLiteral("lost"), true));
        QVERIFY(ScrollBar::autoScrollAvailable(QStringLiteral("following"), false));
        QCOMPARE(bar.size(), size);
        // Auto-scroll gave up: the same advice under its own label.
        bar.setState(QStringLiteral("lost"), QStringLiteral("lost"));
        QCOMPARE(hint->text(), QStringLiteral("Scroll back a little"));
        QVERIFY(!autoScroll->isEnabled());
        QCOMPARE(bar.size(), size);
        // #3674: a video that fills the screen is no page to scroll back to, by hand or after auto-scroll.
        bar.setLostToVideo(true);
        for (const QString& by : {QString(), QStringLiteral("lost")}) {
            bar.setState(QStringLiteral("lost"), by);
            QCOMPARE(state->text(), QStringLiteral("A video fills the screen"));
            QCOMPARE(hint->text(), QStringLiteral("Start again below it"));
            QVERIFY(!autoScroll->isEnabled());
            QCOMPARE(bar.size(), size);
        }
        bar.setLostToVideo(false);
        QCOMPARE(hint->text(), QStringLiteral("Scroll back a little"));
        // Found again: the button comes back.
        bar.setState(QStringLiteral("following"));
        QVERIFY(autoScroll->isEnabled());
        QCOMPARE(autoScroll->toolTip(), QStringLiteral("Scroll automatically. Move the mouse to pause."));
        QCOMPARE(bar.size(), size);
        QCOMPARE(hint->text(), ScrollBar::words(QStringLiteral("following"), QString(), QStringLiteral("Esc"))[1]);
    }
    // #2937: the way to the pause sign moves the mouse, which has paused
    // auto-scroll before the click lands. The click does what the sign said.
    void clickOnThePauseSignStaysOff() {
        ScrollBar bar;
        bar.setPicture(true);
        bar.show();
        QVERIFY(putgd::test::waitForWindowExposed(&bar));
        auto* button = bar.findChild<QPushButton*>(QStringLiteral("autoScroll"));
        auto* second = bar.findChild<QTimer*>(QStringLiteral("pauseSign"));
        QVERIFY(button);
        const auto enter = [&] { QEnterEvent e(QPointF(5, 5), QPointF(5, 5), QPointF(5, 5)); QApplication::sendEvent(button, &e); };
        const auto leave = [&] { QEvent e(QEvent::Leave); QApplication::sendEvent(button, &e); };
        const auto pause = [&](const QString& by, bool onButton = false) {
            if (onButton) enter(); else leave();
            bar.setAutoScroll(true);
            bar.setState(QStringLiteral("autoScrolling"));
            QVERIFY(button->isChecked());
            bar.setAutoScroll(false);
            bar.setPaused(by);
        };
        // The clock: a second after the pause.
        const auto aSecondLater = [&] { if (second && second->isActive()) { second->stop(); QMetaObject::invokeMethod(second, "timeout"); } };
        QSignalSpy asked(&bar, &ScrollBar::autoScrollRequested);
        const auto click = [&] { asked.clear(); button->click(); return asked.size() == 1 && asked[0][0].toBool(); };
        const QString pointer = QStringLiteral("pointer");
        // On the button within the second: the sign stays, and so does what it does.
        pause(pointer);
        enter();
        QVERIFY(button->isChecked());
        QCOMPARE(click(), false);
        QVERIFY(!button->isChecked());
        QCOMPARE(click(), true);
        // However long the pointer rests there first.
        pause(pointer);
        enter();
        aSecondLater();
        QCOMPARE(click(), false);
        // On the button before the bar has heard of the pause.
        pause(pointer, true);
        aSecondLater();
        QCOMPARE(click(), false);
        pause(pointer, true);
        leave();
        QVERIFY(!button->isChecked());
        // Left and come back: the button starts.
        pause(pointer);
        enter();
        leave();
        QVERIFY(!button->isChecked());
        enter();
        QCOMPARE(click(), true);
        // Paused a while ago, or by something else than the mouse: as ever.
        pause(pointer);
        aSecondLater();
        QVERIFY(!button->isChecked());
        enter();
        QCOMPARE(click(), true);
        pause(QStringLiteral("no_movement"));
        enter();
        QCOMPARE(click(), true);
        // Another reason after the mouse's, or the page lost and found again.
        pause(pointer);
        enter();
        bar.setPaused(QStringLiteral("no_movement"));
        QCOMPARE(click(), true);
        pause(pointer);
        enter();
        bar.setState(QStringLiteral("lost"));
        bar.setPaused(pointer);
        QCOMPARE(click(), true);
        // On again (scroll.auto): nothing is left of the pause.
        pause(pointer);
        enter();
        bar.setAutoScroll(true);
        bar.setAutoScroll(false);
        QVERIFY(!button->isChecked());
    }

    // #3117: selecting a cover shows a hint, which takes a row of its own above the picture in a small window. The
    // row waits until the button is up: a click never moves a cover, and a dragged cover stays under the pointer.
    void clickNeverMovesACover_data() {
        QTest::addColumn<QSize>("size");
        QTest::addColumn<QString>("zoom");
        QTest::addColumn<QString>("kind");
        QTest::addColumn<bool>("hintRow");
        for (const QString zoom : {"fit", "actual"})
            for (const QString kind : {"solid", "blur"}) {
                const auto row = [&](const char* name, QSize size, bool hintRow) {
                    QTest::addRow("%s, %s, %s", name, qPrintable(zoom), qPrintable(kind)) << size << zoom << kind << hintRow;
                };
                row("smallest", QSize(), kind == "blur");  // the hint about the arrows leaves the picture its room there (#3336)
                row("small", {1000, 700}, true);
                row("default", ReviewWindow::defaultSize(), false);
                row("large", {1800, 1000}, false);
            }
    }
    void clickNeverMovesACover() {
        QFETCH(QSize, size);
        QFETCH(QString, zoom);
        QFETCH(QString, kind);
        QFETCH(bool, hintRow);
        const auto anyScreen = qScopeGuard([] { Ui::setScreenRoomOverride({}); });
        Ui::setScreenRoomOverride({1896, 1032});
        QTemporaryDir dir;
        auto o = options();
        o.workingClip = dir.filePath("click.mkv");  // without a clip, the preview's error takes the hint's row
        o.durationUs = 1000000;
        QVERIFY(test::gopclip::write(o.workingClip, 1, o.canvas.width(), o.canvas.height()));
        for (const bool otherSelected : {true, false})
            for (const QPointF& travel : {QPointF(), QPointF(30, 20)}) {
                ReviewWindow window(o, config());
                QSignalSpy edits(&window, &ReviewWindow::editProposed);
                window.show();
                QVERIFY(putgd::test::waitForWindowExposed(&window));
                window.activateWindow();
                PUTGD_TRY_VERIFY(window.isActiveWindow());
                PUTGD_TRY_VERIFY(!window.inspect()["preview"].toObject()["shownUs"].isNull());
                window.resize(size.isValid() ? size : QSize(1, 1));
                QVERIFY(window.drive({{"action", "viewerZoom"}, {"mode", zoom}}).code.isEmpty());
                RecordingEdit edit;
                edit.revision = 2;
                edit.masks = {mask("cover", kind, 0, o.durationUs), mask("other", "solid", 0, o.durationUs)};
                edit.masks[0].rect = QRect(540, 300, 200, 120);
                edit.masks[1].rect = QRect(40, 40, 100, 60);
                window.setEdit(edit);
                QVERIFY(window.drive({{"action", "selectMask"}, {"maskId", otherSelected ? "other" : ""}}).code.isEmpty());
                QCoreApplication::processEvents();
                auto* view = window.findChild<FrameView*>("frame");
                QVERIFY(view);
                QCOMPARE(window.inspect()["selectedMaskId"].toString(), QString(otherSelected ? "other" : ""));

                // The pointer keeps its place on the screen while the window lays itself out.
                const auto send = [&](QEvent::Type type, QPointF global, Qt::MouseButton button, Qt::MouseButtons held) {
                    QMouseEvent event(type, view->mapFromGlobal(global), global, button, held, Qt::NoModifier);
                    QApplication::sendEvent(view, &event);
                    QCoreApplication::processEvents();
                };
                const auto picture = [&] { return view->imageRect().translated(view->mapToGlobal(QPoint(0, 0))); };
                const QPointF at = view->mapToGlobal(QPointF(view->textPosition(QRect(640, 360, 1, 1))));
                const QRectF before = picture();
                view->setFocus(Qt::MouseFocusReason);
                send(QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
                QCOMPARE(window.inspect()["selectedMaskId"].toString(), QString("cover"));
                QCOMPARE(QRectF(picture()), before);
                send(QEvent::MouseMove, at + travel, Qt::NoButton, Qt::LeftButton);
                QCOMPARE(QRectF(picture()), before);
                send(QEvent::MouseButtonRelease, at + travel, Qt::LeftButton, Qt::NoButton);
                if (hintRow) PUTGD_TRY_VERIFY(picture().top() - before.top() > 8);
                else QCOMPARE(QRectF(picture()), before);
                if (travel.isNull()) {
                    QCOMPARE(edits.size(), 0);
                    continue;
                }
                QCOMPARE(edits.size(), 1);
                const double scale = double(o.canvas.width()) / before.width();
                const auto rect = proposed(edits)["mask"].toObject()["rect"].toArray();
                QVERIFY(std::abs(rect[0].toInt() - 540 - travel.x() * scale) <= 1);
                QVERIFY(std::abs(rect[1].toInt() - 300 - travel.y() * scale) <= 1);
            }
    }

    // #3114: the clip's file can't be read for a moment, then holds its content again. The message stays while the
    // file is damaged; afterwards Retry preview shows the playhead's picture, and so does going to another time.
    void theFrameComesBackOnceTheFileReadsAgain_data() {
        QTest::addColumn<bool>("retry");
        QTest::newRow("Retry preview") << true;
        QTest::newRow("another time") << false;
    }
    void theFrameComesBackOnceTheFileReadsAgain() {
        QFETCH(bool, retry);
        QTemporaryDir dir;
        auto o = options();
        o.workingClip = dir.filePath("retry.mkv");
        o.durationUs = 8000000;
        QVERIFY(test::gopclip::write(o.workingClip, 8, 640, 360));
        QFile file(o.workingClip);
        QVERIFY(file.open(QIODevice::ReadWrite));
        const QByteArray content = file.readAll();
        // Other bytes in the same file, which the window's readers have open.
        const auto fill = [&](const QByteArray& bytes) { return file.seek(0) && file.write(bytes) == bytes.size() && file.flush(); };
        ReviewWindow window(o, config());
        window.show();
        const auto shownUs = [&] { return window.inspect()["preview"].toObject()["shownUs"].toDouble(-1); };
        const auto seek = [&](qint64 at) { return window.drive({{"action", "seek"}, {"time", double(at)}}).code.isEmpty(); };
        QVERIFY(seek(7000000));
        PUTGD_TRY_COMPARE(shownUs(), 7000000.0);
        auto* view = window.findChild<FrameView*>("frame");
        auto* button = window.findChild<QPushButton*>("retryPreview");
        auto* frames = window.findChild<FrameSkimmer*>("playheadFrames");
        QVERIFY(view && button && frames);

        QSignalSpy failures(frames, &FrameSkimmer::frameFailed);
        QVERIFY(fill(QByteArray(content.size(), 'Z')));
        QVERIFY(seek(1000000));
        PUTGD_TRY_COMPARE(failures.size(), 1);
        QVERIFY(!view->previewError().isEmpty());
        button->click();
        PUTGD_TRY_COMPARE(failures.size(), 2);
        QVERIFY(!view->previewError().isEmpty());
        QCOMPARE(shownUs(), -1.0);

        QVERIFY(fill(content));
        if (retry) button->click();
        else QVERIFY(seek(2000000));
        PUTGD_TRY_COMPARE(shownUs(), retry ? 1000000.0 : 2000000.0);
        QCOMPARE(view->previewError(), QString());
    }

    // #3662: Qt 6.8 / LayerShellQt 6.3 resets a layer-shell window's geometry
    // origin to 0,0 after Wayland configure. ScrollBar remembers where it was
    // placed so watch holes and rest placement keep the bar's real rectangle.
    void scrollBarRemembersPlacedRectAfterGeometryReset() {
        ScrollBar bar;
        const QRect screen = QGuiApplication::primaryScreen()->geometry();
        const QRect region(screen.left() + 200, screen.top() + 120, 600, 300);
        QVERIFY(bar.place(region));
        const QRect outside = bar.placedRect();
        QVERIFY(outside.top() > region.bottom());
        QCOMPARE(outside.size(), bar.size());
        bar.move(0, 0);
        QCOMPARE(bar.geometry().topLeft(), QPoint(0, 0));
        QCOMPARE(bar.placedRect(), outside);

        QVERIFY(bar.placeInside(screen));
        const QRect inside = bar.placedRect();
        QVERIFY(inside.left() > screen.left() && inside.top() > screen.top());
        QCOMPARE(inside.size(), bar.size());
        bar.move(0, 0);
        QCOMPARE(bar.geometry().topLeft(), QPoint(0, 0));
        QCOMPARE(bar.placedRect(), inside);
    }

    // #3851: warning banner in ControlBar while recording (and clears on recovery) and in ReviewWindow on review.
    void frameStallWarningShowsInControlBarAndReview() {
        ControlBar::Options bo;
        bo.targetLabel = QStringLiteral("Monitor · HDMI-A-1");
        bo.formats = {QStringLiteral("mp4")};
        bo.codecs = {{"mp4", QJsonArray{"h264"}}};
        ControlBar bar(bo, config());
        bar.show();
        auto* barBanner = bar.findChild<Ui::Banner*>("frameStallWarning");
        QVERIFY(barBanner);
        QVERIFY(!barBanner->isVisibleTo(&bar));
        bar.setState(QStringLiteral("recording"));
        const QString msg = QStringLiteral("The video has frozen. Stop recording to keep the part before.");
        bar.setFrameStall(msg);
        QVERIFY(barBanner->isVisibleTo(&bar));
        QCOMPARE(barBanner->textLabel()->text(), msg);
        bar.setFrameStall({});
        QVERIFY(!barBanner->isVisibleTo(&bar));
        bar.setFrameStall(msg);
        bar.setState(QStringLiteral("ready"));
        QVERIFY(!barBanner->isVisibleTo(&bar));

        auto ro = options();
        ro.frameStall = {{"reason", "source_silent"}, {"atUs", 12500000.0}, {"message", msg}};
        ReviewWindow review(ro, config());
        review.show();
        const auto inspected = review.inspect();
        QCOMPARE(inspected["frameStall"].toString(), QStringLiteral("The video froze at 0:12.5. After that it may show only one picture."));
        auto* stallBand = review.findChild<Ui::Banner*>("frameStallBand");
        QVERIFY(stallBand && stallBand->isVisibleTo(&review));
        stallBand->dismissButton()->click();
        QVERIFY(!stallBand->isVisibleTo(&review));
        QVERIFY(review.inspect()["frameStall"].isNull());
    }
};

QTEST_MAIN(ReviewWindowTest)
#include "test_review_window_actions.moc"
