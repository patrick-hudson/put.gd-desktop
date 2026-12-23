#include "ScrollCapture.h"
#include "DebugLog.h"
#include "ScrollInjectors.h"
#include "ScrollSession.h"
#include "ScrollPointerHistory.h"
#include "ScrollSpool.h"
#include "X11ScrollInjector.h"
#include "X11Targets.h"
#include "platform/NativeSession.h"
#include "platform/hyprland/HyprlandIpc.h"
#include "platform/x11/CinnamonRegionCapture.h"
#include "platform/x11/X11Capture.h"
#ifdef PUTGD_RECORD_KDE_SCREENCAST
#include "KdeFakeInput.h"
#endif
#ifdef PUTGD_RECORD_LAYER_SHELL
#include "platform/wayland/LayerShellRegionOverlay.h"
#endif
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QImageWriter>
#include <QJsonArray>
#include <QPointer>
#include <QEnterEvent>
#include <QLineF>
#include <QMouseEvent>
#include <QPainter>
#include <QRegion>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <limits>
#include <mutex>
#include <thread>
#include <QScreen>
#include <QTimer>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <fcntl.h>
#include <optional>
#include <unistd.h>
#include "putgd/strings/record.h"

namespace putgd::record {
namespace {
QJsonArray rectJson(const QRect& r) { return {r.x(), r.y(), r.width(), r.height()}; }
QRect rectFromJson(const QJsonValue& value) {
    const auto a = value.toArray();
    if (a.size() != 4) return {};
    for (const auto& v : a) if (!v.isDouble() || std::floor(v.toDouble()) != v.toDouble()) return {};
    return QRect(a[0].toInt(), a[1].toInt(), a[2].toInt(), a[3].toInt());
}
Error stateError(const QString& message) { return {"scroll_state", message, {}}; }
Error unavailable(const QString& reason, const QString& message) { return {"scroll_unavailable", message, {{"reason", reason}}}; }
// How long the first frame may take, and the pointer's rest outside the region.
constexpr int firstFrameMs = 3000, awayMargin = 16;
// #1514: the rest pad's size, how far from where the capture put it a pointer
// the helper's surface reports is still the capture's (logical pixels, for
// rounding through the stream's scale), how long a visit's leave event may
// come late, and how still the mouse must be after the bar's Resume.
constexpr int padSize = 32, restTolerance = 4, visitLateMs = 1000, resumeQuietMs = 500;
// A hand's motion events come every 8 to 10 ms: one within this long of the
// pointer's arrival at its rest was under way when the capture moved it there.
constexpr int pullBackMs = 12;
// KWin's region stream (seen on 6.3.6, real desktop runs of 2026-11-10) holds
// back or drops a frame that no further damage follows: after one isolated
// repaint the loop saw the old picture for 500 ms and more, four or five steps
// in a capture. With damage somewhere on the output every 30 ms it sent every
// repaint within 90 ms.
constexpr int heartbeatMs = 30;
// The PNG writer may fail before its output exceeds the accepted bound, and
// stops at once when the capture is discarded.
class BoundedFile final : public QFile {
public:
    BoundedFile(qint64 bound, const std::atomic<bool>& abandon) : bound_(bound), abandon_(abandon) {}
    bool exceeded() const { return exceeded_; }
protected:
    qint64 writeData(const char* bytes, qint64 count) override {
        if (abandon_.load()) return -1;
        if (count < 0 || pos() > bound_ || count > bound_ - pos()) { exceeded_ = true; return -1; }
        return QFile::writeData(bytes, count);
    }
private:
    qint64 bound_;
    const std::atomic<bool>& abandon_;
    bool exceeded_ = false;
};
// A private file of the session: created here, 0600, never followed.
int createPrivate(const QString& path) { return ::open(QFile::encodeName(path).constData(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600); }
// The first frame was pulled to learn the stream's size; the loop gets it again.
struct Primed final : RunFrames {
    RunFrames& inner;
    std::optional<RunFrame> first;
    const std::atomic<bool>& gone;
    Primed(RunFrames& source, RunFrame frame, const std::atomic<bool>& lostElsewhere) : inner(source), first(frame), gone(lostElsewhere) {}
    std::optional<RunFrame> nextFrame(int timeoutMs) override {
        if (first) { RunFrame frame = *first; first.reset(); frame.timestampMs = FrameTap::nowMs(); return frame; }
        auto frame = inner.nextFrame(timeoutMs);
        // Lab timeline: when each frame arrived and whether its picture changed
        // (a sum over every sixteenth row; never the pixels).
        if (frame && debugLogEnabled()) {
            quint64 sum = 0;
            for (int y = 0; y < frame->view.height; y += 16) { const uint8_t* row = frame->view.row(y); for (int x = 0; x < frame->view.width * 4; x += 4) sum = sum * 31 + row[x] + (row[x + 1] << 8) + (row[x + 2] << 16); }
            debugLog(QStringLiteral("scroll frame: t=%1 %2").arg(frame->timestampMs % 1000000).arg(sum == lastSum ? QStringLiteral("same") : QStringLiteral("changed")));
            lastSum = sum;
        }
        return frame;
    }
    quint64 lastSum = 0;
    bool lost() const override { return gone.load() || inner.lost(); }
    std::optional<RunFrame> freshFrame(int timeoutMs) override {
        first.reset();
        auto frame = inner.freshFrame(timeoutMs);
        if (debugLogEnabled()) debugLog(QStringLiteral("scroll fresh frame: %1").arg(frame ? QStringLiteral("t=%1").arg(frame->timestampMs % 1000000) : QStringLiteral("none")));
        return frame;
    }
};
// Asks Hyprland where the pointer is, beside the frames of a person's scrolling:
// while it draws, Hyprland answers only after up to a whole refresh (#2831).
class PointerAsker {
public:
    explicit PointerAsker(std::function<std::optional<QPointF>(int)> ask) : ask_(std::move(ask)), thread_([this] { run(); }) {}
    ~PointerAsker() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        changed_.notify_all();
        thread_.join();
    }
    // Waits only where nothing is known from around then, as for the first frame,
    // and not again at once when Hyprland did not answer.
    std::optional<PaintedPointerBox> around(int64_t t) {
        std::unique_lock lock(mutex_);
        wantedAt_ = FrameTap::nowMs();
        changed_.notify_all();
        auto box = trail_.around(t);
        if (box || quiet_) return box;
        changed_.wait_for(lock, std::chrono::milliseconds(answerMs), [&] { return quiet_ || (box = trail_.around(t)); });
        return box;
    }

private:
    static constexpr int answerMs = 50, everyMs = 8, quietMs = 500, unwantedMs = 100;
    void run() {
        std::unique_lock lock(mutex_);
        while (!stop_) {
            // No frame wants it: nothing moves on the page, or auto-scroll keeps the pointer out itself.
            if (FrameTap::nowMs() - wantedAt_ > unwantedMs) {
                quiet_ = false;
                changed_.wait(lock);
                continue;
            }
            lock.unlock();
            const int64_t asked = FrameTap::nowMs();
            const auto at = ask_(answerMs);
            const int64_t told = FrameTap::nowMs();
            lock.lock();
            if (at) trail_.told(asked, told, at->x(), at->y());
            quiet_ = !at;
            changed_.notify_all();
            changed_.wait_for(lock, std::chrono::milliseconds(at ? everyMs : quietMs), [this] { return stop_; });
        }
    }
    const std::function<std::optional<QPointF>(int)> ask_;
    ScrollPointerTrail trail_;
    std::mutex mutex_;
    std::condition_variable changed_;
    int64_t wantedAt_ = std::numeric_limits<int64_t>::min() / 2;  // not yet
    bool stop_ = false, quiet_ = false;
    std::thread thread_;  // last: it uses the others
};
// A clear surface that takes the pointer (#1514): the rest pad and the watch.
class ClearSurface final : public QWidget {
public:
    explicit ClearSurface(const char* name) : QWidget(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::X11BypassWindowManagerHint | Qt::WindowDoesNotAcceptFocus) {
        setObjectName(QString::fromLatin1(name));
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_NoSystemBackground);
    }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(rect(), Qt::transparent);
    }
};
// Pixels kept out of the image around the bar where it sits inside the
// rectangle (#1519): the window manager's shadow on X11 reaches further.
int insideBarMargin() { return surfaceMode() == SurfaceMode::X11 ? 24 : 6; }
}

struct ScrollCapture::Gate final : RunInjector {
    ScrollInjector* injector = nullptr;
    // Closed for good at stop, cancel and the end of the control pipe.
    std::atomic<bool> armed{true};
    // Closed while paused (#1514): set by the main thread the moment it sees
    // the user's motion, before the loop has looked, so nothing slips through.
    std::atomic<bool> paused{false};
    struct RestTarget { QPoint stream; QPointF logical; bool onWatch = false; };
    struct ActiveRest { QPointF point; bool onWatch = false; bool valid = false; };
    // Where the pointer rests between wheel steps (stream pixels; written in
    // beforeAuto and read in movePointer under sendMutex): the outside bar/pad
    // rest and, on Plasma Wayland (#2717), nearby watch-surface rest spots for
    // distant wheel points.
    std::optional<RestTarget> initialRest;
    std::vector<RestTarget> watchRests;
    // What the main thread needs to tell the capture's pointer from the user's:
    // whether the last motion went to the rest spot, and whether the pointer has
    // been seen arriving there. Visits into the rectangle whose leave event has
    // not been seen yet live under sentMutex alongside activeRest.
    std::atomic<bool> resting{false}, detecting{false};
    // Every pointer motion sent counts: the main thread tells a pointer that
    // moved with nothing sent in between (the user) from one the capture moved.
    std::atomic<quint64> seq{0};
    // Desktop logical coordinates of the rectangle's corner (set before the
    // worker starts) and the stream's scale (set by the worker before its
    // first injection; the worker alone reads it).
    QPointF origin;
    double sx = 1, sy = 1;
    // The last motion sent, as one record: when (FrameTap::nowMs, the
    // monotonic clock), where (desktop logical), its count, the last point
    // the wheel was turned at, and whether it is still on its way to the
    // injector (recorded first: its own leave event can come before the
    // injector returns).
    struct Sent { qint64 ms = -1; QPointF at, visit; quint64 seq = 0; bool inFlight = false; };
    mutable std::mutex sentMutex;
    Sent sentLast;
    ActiveRest activeRest;
    int visits = 0;
    qint64 visitAt = 0;
    ScrollPointerHistory shellMotions;
    bool matchesShellMotion(quint64 stamp, QPointF at) const {
        std::lock_guard lock(sentMutex);
        return shellMotions.matches(stamp, at.x(), at.y(), restTolerance);
    }
    Sent lastSent() const { std::lock_guard lock(sentMutex); return sentLast; }
    ActiveRest currentRest() const { std::lock_guard lock(sentMutex); return activeRest; }
    void resetVisits() {
        std::lock_guard lock(sentMutex);
        visits = 0;
    }
    void clearStaleVisits(qint64 now) {
        std::lock_guard lock(sentMutex);
        if (visits > 0 && now - visitAt > visitLateMs) visits = 0;
    }
    // Returns true when a Leave on `watch` is ignored (not the active rest
    // surface, not yet detecting, or matched by a sent visit); false when the
    // user left the active rest surface with no visit sent.
    bool consumeLeave(bool watch) {
        std::lock_guard lock(sentMutex);
        if (!activeRest.valid || watch != activeRest.onWatch || !detecting.load()) return true;
        if (visits > 0) { --visits; return true; }
        return false;
    }
    void setInitialRestLogical(QPointF logical) {
        std::lock_guard lock(sentMutex);
        activeRest = {logical, false, true};
    }
    void setRestTargets(std::optional<RestTarget> initial, std::vector<RestTarget> watch) {
        std::lock_guard send(sendMutex);
        initialRest = initial;
        watchRests = std::move(watch);
        std::lock_guard lock(sentMutex);
        visits = 0;
        if (initial) activeRest = {initial->logical, initial->onWatch, true};
        else activeRest = {};
    }
    const RestTarget* findRest(QPoint stream) const {
        if (initialRest && initialRest->stream == stream) return &*initialRest;
        for (const auto& target : watchRests)
            if (target.stream == stream) return &target;
        return nullptr;
    }
    void recordSent(QPointF at, bool visit) {
        std::lock_guard lock(sentMutex);
        sentLast.ms = FrameTap::nowMs();
        sentLast.at = at;
        shellMotions.sent(sentLast.ms, at.x(), at.y());
        if (visit) sentLast.visit = at;
        sentLast.seq = seq.load();
        sentLast.inFlight = true;
    }
    void doneSent(quint64 count) {
        std::lock_guard lock(sentMutex);
        if (sentLast.seq == count) sentLast.inFlight = false;
    }
    // Held by the worker from its check of the hand to the end of the event it
    // sends, and by the main thread while it closes the gate and puts the
    // pointer back: either a motion went out whole before the hand was seen
    // (and the put-back is measured from it), or it sees the gate closed and
    // nothing goes out after the hand (#1515's acceptance).
    std::mutex sendMutex;
    bool desktopCorrects = false;
    // X11: the pointer is not where XTest left it. Called on the worker.
    std::function<void()> tookPointer;
    bool userHasIt() {
        // X11 asks the server where the pointer is, which needs no rest surface:
        // a region that fills its output with the bar hidden has none (CodeRabbit
        // on #1528).
        if (!injector->userHasPointer()) return false;
        paused.store(true);
        if (tookPointer) tookPointer();
        return true;
    }
    bool scroll(int notches) override {
        std::lock_guard send(sendMutex);
        if (!armed.load() || paused.load() || userHasIt()) return false;
        const bool sent = injector->scroll(notches);
        if (debugLogEnabled()) debugLog(QStringLiteral("scroll inject: t=%1 wheel %2 %3").arg(FrameTap::nowMs() % 1000000).arg(notches).arg(sent ? "sent" : "refused"));
        return sent;
    }
    bool movePointer(int x, int y) override {
        std::lock_guard send(sendMutex);
        if (!armed.load() || paused.load() || userHasIt()) return false;
        const RestTarget* target = findRest(QPoint(x, y));
        const bool toRest = target != nullptr;
        const bool hadRest = initialRest.has_value() || !watchRests.empty();
        // Counted before it is sent: the leave event may come before this returns.
        {
            std::lock_guard lock(sentMutex);
            if (hadRest && !toRest && resting.load()) { visitAt = FrameTap::nowMs(); ++visits; }
            if (toRest) {
                // Switching rest surfaces (bar/pad <-> watch): a late Leave from the
                // previous surface is ignored by watch != activeRest.onWatch and must
                // not consume a future visit's Leave on the new surface.
                if (activeRest.valid && activeRest.onWatch != target->onWatch) visits = 0;
                activeRest = {target->logical, target->onWatch, true};
            }
        }
        resting.store(toRest);
        const quint64 count = seq.fetch_add(1) + 1;
        recordSent(origin + QPointF(x / sx, y / sy), !toRest);
        const bool sent = injector->movePointer(QPoint(x, y));
        doneSent(count);
        if (debugLogEnabled()) debugLog(QStringLiteral("scroll inject: t=%1 pointer %2,%3 %4").arg(FrameTap::nowMs() % 1000000).arg(x).arg(y).arg(sent ? "sent" : "refused"));
        return sent;
    }
    bool rest() override {
        std::lock_guard send(sendMutex);
        if (!armed.load() || paused.load()) return false;
        const bool sent = injector->rest();
        if (sent && debugLogEnabled()) debugLog(QStringLiteral("scroll inject: t=%1 wheel rest sent").arg(FrameTap::nowMs() % 1000000));
        return sent;
    }
    bool waitReady(const std::atomic<bool>& stop) override { return armed.load() && injector->waitReady(stop); }
    // The put-back is the main thread's, in the check that first sees the
    // hand (putBack); nothing is sent later.
    void held() override {}
    // The one put-back (#1514), with sendMutex held: the pointer goes back by
    // the capture's own displacement, as a relative motion that keeps whatever
    // the hand did since; else to target.
    void putBack(QPointF delta, QPointF target) {
        if (!armed.load()) return;
        const quint64 count = seq.fetch_add(1) + 1;
        resting.store(false);
        recordSent(target, false);
        const bool by = injector->movePointerBy(delta);
        doneSent(count);
        if (by) {
            debugLog(QStringLiteral("scroll inject: t=%1 pointer put back by %2,%3 sent").arg(FrameTap::nowMs() % 1000000).arg(delta.x(), 0, 'f', 0).arg(delta.y(), 0, 'f', 0));
            return;
        }
        const QPoint stream(int(std::lround((target.x() - origin.x()) * sx)), int(std::lround((target.y() - origin.y()) * sy)));
        const bool sent = injector->movePointer(stream);
        doneSent(count);
        debugLog(QStringLiteral("scroll inject: t=%1 pointer put back at %2,%3 (desktop %4,%5) %6").arg(FrameTap::nowMs() % 1000000).arg(stream.x()).arg(stream.y()).arg(target.x(), 0, 'f', 0).arg(target.y(), 0, 'f', 0).arg(sent ? "sent" : "refused"));
    }
};
// What the main thread and the worker share for one capture.
struct ScrollCapture::Job {
    ScrollCapture* owner = nullptr;
    FrameTap* tap = nullptr;
    Gate gate;
    QString spoolPath, pngPath;
    // Desktop coordinates: the captured rectangle, its output, and the bar when it shows.
    QRect rect, screen, bar;
    // Where the pointer rests between wheel steps, on the bar or the rest pad
    // (desktop coordinates); unset where it has no such place (#1514). Written
    // by the main thread under restMutex (placeRest, raiseAutoSurfaces,
    // dropAutoSurfaces); the worker copies it under restMutex once `prepared`
    // says so, and never after an unanswered wait.
    struct WatchRest { QPointF hole, rest; };
    std::optional<QPoint> rest;
    std::vector<WatchRest> watchRests;
    std::mutex restMutex;
    // Called on the worker before auto-scroll's first wheel step of a run:
    // the main thread puts up the rest and the watch and then sets `prepared`
    // to the serial it was asked with. The worker waits a bounded time and
    // never blocks on it otherwise, as abandon() joins the worker.
    std::function<void(unsigned)> prepareAuto;
    std::atomic<unsigned> prepared{0};
    // GNOME: the Shell's pointer watch is on (its first report has come).
    bool shellPointer = false;
    std::atomic<bool> pointerArmed{false};
    // Auto-scroll as the main thread wants it: the wish, and a serial that
    // changes with every request; and the commands, which count against the
    // idle bound.
    std::atomic<bool> wantAuto{false};
    std::atomic<unsigned> autoSerial{0}, touches{0};
    // The bar inside the rectangle (#1519), desktop coordinates: the frames'
    // rows from its top down are not the page's. Empty: it is outside.
    QRect insideBar;
    int maxHeight = 0;
    qint64 maxPixels = 0;
    bool fromTop = false, autoStart = false;
    // The frames may show the mouse pointer although none was asked for (ext-image-copy-capture).
    bool paintedPointer = false, hyprland = false;
    std::function<bool()> endedByDesktop;
    std::atomic<bool> stop{false}, discard{false}, sourceGone{false}, layoutChanged{false};
};
struct ScrollCapture::Outcome {
    const Job* job = nullptr;
    SessionEnd end = SessionEnd::NoFrames;
    SessionStats stats;
    Error error;
    QJsonObject descriptor;
    bool nothing = false;  // stopped before any row existed
};

ScrollCapture::ScrollCapture(QObject* parent) : QObject(parent), bounds_(this) {
    // The Shell's screen-sharing indicator was clicked (GNOME): that is Stop.
    connect(&mutter_, &MutterScreenCast::lost, this, [this] { if (job_) job_->stop.store(true); });
#ifdef PUTGD_RECORD_KDE_SCREENCAST
    connect(&kde_, &KdeScreencast::lost, this, [this] { if (job_) job_->sourceGone.store(true); });
#endif
    auto layoutChanged = [this] { if (job_ && state_ == State::Capturing) { job_->layoutChanged.store(true); job_->stop.store(true); } };
    connect(&heartbeat_, &QTimer::timeout, this, [this] { bounds_.beat(); });
    resumeQuiet_.setSingleShot(true);
    connect(&resumeQuiet_, &QTimer::timeout, this, [this] { if (resumePending_) resumeNow(); });
    qApp->installEventFilter(this);
    connect(qGuiApp, &QGuiApplication::screenAdded, this, layoutChanged);
    connect(qGuiApp, &QGuiApplication::screenRemoved, this, layoutChanged);
}
ScrollCapture::~ScrollCapture() {
    abandon();
    delete bar_;
    delete pad_;
    delete watch_;
    delete selection_;
#ifdef PUTGD_RECORD_LAYER_SHELL
    delete layerSelection_;
#endif
}
void ScrollCapture::abandon() {
    if (job_) {
        job_->gate.armed.store(false);
        job_->discard.store(true);
        job_->stop.store(true);
    }
    cancelRequested_ = true;
    if (worker_.joinable()) worker_.join();
    job_.reset();
    closeSelector();
    release();
    // A finished image stays: the resident owns the staging directory and takes
    // the PNG from it, often after it has asked this helper to leave.
    if (state_ != State::Done) removeFiles();
    if (state_ != State::Done && state_ != State::Failed) state_ = State::Cancelled;
}
void ScrollCapture::removeFiles() {
    if (staging_.isEmpty()) return;
    QFile::remove(staging_ + "/rows.spool");
    QFile::remove(staging_ + "/scroll.png");
}
void ScrollCapture::release() {
    if (auto* wait = std::exchange(cinnamonWait_, {}).data()) wait->cancel();     // answers the start that waits for it
    hyprlandPointer_.reset();
    heartbeat_.stop();
    escape_.stop();
    tap_.stop();
    imageCopy_.reset();
    mutter_.close();
#ifdef PUTGD_RECORD_KDE_SCREENCAST
    kde_.close();
#endif
    injector_.reset();
    bounds_.hideAll();
    if (bar_) bar_->hide();
    delete pad_;
    pad_ = nullptr;
    delete watch_;
    watch_ = nullptr;
    restWindow_.clear();
    watchWindow_.clear();
    resumeQuiet_.stop();
    resumePending_ = false;
}
void ScrollCapture::closeSelector() {
    if (selection_) { selection_->disconnect(this); selection_->cancel(); selection_->deleteLater(); selection_ = nullptr; }
#ifdef PUTGD_RECORD_LAYER_SHELL
    if (layerSelection_) { layerSelection_->disconnect(this); layerSelection_->cancel(); layerSelection_->deleteLater(); layerSelection_ = nullptr; }
#endif
}
void ScrollCapture::fail(const Error& error) {
    state_ = State::Failed;     // before release(), so a start that is still waiting doesn't go on
    closeSelector();
    release();
    removeFiles();
    debugLog("scroll: failed " + error.code + " " + error.message);
    emit event({{"event", "failed"}, {"error", error.toJson()}});
}

void ScrollCapture::command(const QString& command, const QJsonObject& params, Reply reply) {
    if (command == "prepare") { prepare(params, std::move(reply)); return; }
    if (state_ == State::Idle) { reply(stateError(putgd::strings::record::scroll_capture::the_helper_has_no_prepared()), {}); return; }
    if (command == "select") {
        const QRect rect = rectFromJson(params["rect"]);
        if (rect.isEmpty()) { reply({"invalid_request", putgd::strings::record::scroll_capture::select_takes_rect_x_y(), {}}, {}); return; }
        if (state_ != State::Selecting) { reply(stateError(putgd::strings::record::scroll_capture::no_region_selection_is_open()), {}); return; }
        if (selectReply_) { reply(stateError(putgd::strings::record::scroll_capture::a_selection_is_already_being()), {}); return; }
        selectReply_ = std::move(reply);
        // An open selector completes as a drag release would; without one (the
        // Shell selected) the rectangle is simply taken.
        if (selection_) { selection_->complete(rect); return; }
#ifdef PUTGD_RECORD_LAYER_SHELL
        if (layerSelection_) { layerSelection_->select(QRectF(rect)); return; }
#endif
        selected(rect);
        return;
    }
    if (command == "start") {
        if (state_ != State::Ready) { reply(stateError(putgd::strings::record::scroll_capture::nothing_is_ready_to_capture()), {}); return; }
        start([reply](Error error, QJsonObject result) { reply(error, result); });
        return;
    }
    // Auto-scroll on or off; pause and resume are its names from #1514.
    if (command == "autoScroll" || command == "pause" || command == "resume") {
        if (state_ != State::Capturing || !job_ || stopRequested_ || cancelRequested_) { reply(stateError(putgd::strings::record::scroll_capture::nothing_is_being_captured()), {}); return; }
        if (command == "autoScroll" && !params["on"].isBool()) { reply({"invalid_request", putgd::strings::record::scroll_capture::autoscroll_takes_on(), {}}, {}); return; }
        const bool on = command == "autoScroll" ? params["on"].toBool() : command == "resume";
        job_->touches.fetch_add(1);
        setAutoScroll(on, false);
        reply({}, pauseView());
        return;
    }
    if (command == "stop") { stop(std::move(reply)); return; }
    if (command == "cancel") { cancel(std::move(reply)); return; }
    if (command == "pointer") {
        // GNOME (#1531): where the Shell saw the pointer, {at: [x, y], t}
        // in logical desktop pixels and CLOCK_MONOTONIC milliseconds.
        const QJsonArray at = params["at"].toArray();
        if (at.size() != 2 || !at[0].isDouble() || !at[1].isDouble() || !params["t"].isDouble() || params["t"].toDouble() < 0) { reply({"invalid_request", putgd::strings::record::scroll_capture::pointer_takes_at_x_y(), {}}, {}); return; }
        shellPointerSeen(QPointF(at[0].toDouble(), at[1].toDouble()), quint64(params["t"].toDouble()));
        reply({}, {});
        return;
    }
    if (command == "overlay") {
        // GNOME: the Shell placed no bar at all.
        if (params.contains("visible")) barHidden_ = !params["visible"].toBool(true);
        // GNOME: where the Shell put the bar, so the pointer can rest on it;
        // inside: in the rectangle's corner, kept out of the image (#1519).
        if (params.contains("rect")) shellBar_ = rectFromJson(params["rect"]);
        barInside_ = params["inside"].toBool(false) && !shellBar_.isEmpty();
        insideBar_ = barInside_ ? shellBar_ : QRect();
        // Where the bar's buttons are on the desktop, for lab runs that press them.
        if (debugLogEnabled() && !shellBar_.isEmpty() && bar_)
            if (auto* done = bar_->findChild<QWidget*>(QStringLiteral("done"))) {
                const QPoint p = shellBar_.topLeft() + done->mapTo(bar_, QPoint());
                debugLog(QStringLiteral("scroll: the Shell put the bar at %1,%2 %3x%4%5; done %6,%7 %8x%9").arg(shellBar_.x()).arg(shellBar_.y()).arg(shellBar_.width()).arg(shellBar_.height())
                             .arg(barInside_ ? QStringLiteral(" inside") : QString()).arg(p.x()).arg(p.y()).arg(done->width()).arg(done->height()));
            }
        showBar();
        reply({}, {{"visible", bar_ ? bar_->isVisible() : false}});
        return;
    }
    reply({"unknown_method", putgd::strings::record::scroll_capture::unknown_scroll_capture_command(), {}}, {});
}

void ScrollCapture::prepare(const QJsonObject& params, Reply reply) {
    if (state_ != State::Idle) { reply(stateError(putgd::strings::record::scroll_capture::the_helper_already_has_a()), {}); return; }
    const QString staging = params["staging"].toString();
    if (staging.isEmpty() || !QFileInfo(staging).isDir()) { reply({"invalid_request", putgd::strings::record::scroll_capture::the_staging_directory_is_missing(), {}}, {}); return; }
    const auto probe = probeScroll();
    if (!probe["available"].toBool()) { reply(unavailable(probe["reason"].toString(), probe["message"].toString()), {}); return; }
    const QString selection = params["selection"].toString(QStringLiteral("helper"));
    const double maxHeight = params["maxHeight"].toDouble(scrollDefaultHeight), maxPixels = params["maxPixels"].toDouble(0);
    const QString driver = params["driver"].toString(QStringLiteral("user"));
    if ((selection != "helper" && selection != "shell") || (driver != "user" && driver != "putgd") || (params.contains("finishKey") && !params["finishKey"].isString()) || (params.contains("shellPointer") && !params["shellPointer"].isBool()) || (params.contains("rect") && rectFromJson(params["rect"]).isEmpty()) || !std::isfinite(maxHeight) || maxHeight < 1 || !std::isfinite(maxPixels) || maxPixels < 0) {
        reply({"invalid_request", putgd::strings::record::scroll_capture::invalid_scroll_capture_request(), {}}, {}); return;
    }
    id_ = params["id"].toString();
    staging_ = staging;
    frames_ = probe["frames"].toString();
    selectionMode_ = selection;
    maxHeight_ = int(std::clamp(maxHeight, double(scrollMinEdge), double(scrollMaxHeight)));
    maxPixels_ = qint64(std::min(maxPixels, 4e12));
    fromTop_ = params["fromTop"].toBool(false);
    autoStart_ = params["autoStart"].toBool(true);
    autoAtStart_ = driver == "putgd";
    shellPointer_ = params["shellPointer"].toBool(false);
    // The key that finishes the capture here, named on the bar: Esc on X11,
    // else the resident's `scroll` hotkey where one is bound.
    // X11 finishes on Esc as well as on the bound `scroll` hotkey: the bar names both (#1515's acceptance on Cinnamon).
    const QString bound = params["finishKey"].toString().left(40).remove(QLatin1Char('\n'));
    finishKey_ = surfaceMode() == SurfaceMode::X11 ? (bound.isEmpty() ? putgd::strings::record::scroll_capture::esc() : putgd::strings::record::scroll_capture::esc() + QLatin1Char('\n') + bound) : bound;
    debugLog(QStringLiteral("scroll: prepare frames %1 injector %2 maxHeight %3 fromTop %4 autoStart %5 driver %6").arg(frames_, probe["injector"].toString()).arg(maxHeight_).arg(fromTop_).arg(autoStart_).arg(driver));
    if (params.contains("rect")) {
        if (auto e = setRect(rectFromJson(params["rect"]))) { reply(e, {}); return; }
        if (!autoStart_) { reply({}, {{"state", "ready"}, {"rect", rectJson(rect_)}}); return; }
        start(std::move(reply));
        return;
    }
    state_ = State::Selecting;
    if (selection == "helper") {
        if (auto e = openSelector()) { state_ = State::Failed; reply(e, {}); return; }
    }
    reply({}, {{"state", "selecting"}});
}

Error ScrollCapture::openSelector() {
    // The selector is the recording's: live, with nothing streaming until the
    // rectangle exists, so Escape leaves no compositor session behind.
    auto cancelled = [this](const Error& error) {
        closeSelector();
        const bool user = error.code == "cancelled";
        state_ = user ? State::Cancelled : State::Failed;
        if (auto reply = std::exchange(selectReply_, {})) reply(user ? Error{"cancelled", putgd::strings::record::scroll_capture::region_selection_cancelled(), {}} : error, {});
        if (user) emit event({{"event", "cancelled"}});
        else emit event({{"event", "failed"}, {"error", error.toJson()}});
    };
    const auto mode = surfaceMode();
    if (mode == SurfaceMode::X11) {
        selection_ = new SelectionOverlay(this);
        connect(selection_, &SelectionOverlay::selected, this, [this](const QRect& root) {
            selection_->deleteLater();
            selection_ = nullptr;
            outlineClosed_ = true;
            selected(root);
        });
        connect(selection_, &SelectionOverlay::cancelled, this, cancelled);
        selection_->start();
        return {};
    }
#ifdef PUTGD_RECORD_LAYER_SHELL
    if (mode == SurfaceMode::LayerShell) {
        QList<CaptureFrame> frames;
        for (QScreen* screen : QGuiApplication::screens()) {
            CaptureFrame frame;
            frame.identity = screen->name();
            frame.logicalRect = screen->geometry();
            frame.rotation = screen->angleBetween(screen->nativeOrientation(), screen->orientation());
            frames.append(frame);
        }
        layerSelection_ = new LayerShellRegionOverlay(frames, this, true);
        connect(layerSelection_, &LayerShellRegionOverlay::selected, this, [this](const QRectF& logical) {
            if (!layerSelection_) return;
            layerSelection_->deleteLater();
            layerSelection_ = nullptr;
            const QRect rect = logical.toAlignedRect();
            // Emitted from a Wayland callback: open the stream and the surfaces outside it.
            QTimer::singleShot(0, this, [this, rect] { if (state_ == State::Selecting) selected(rect); });
        });
        connect(layerSelection_, &LayerShellRegionOverlay::cancelled, this, [this, cancelled](const Error& error) { if (layerSelection_) cancelled(error); });
        layerSelection_->start();
        return {};
    }
#endif
    return unavailable(QStringLiteral("region_unavailable"), putgd::strings::record::failure::scroll_selector_missing());
}

void ScrollCapture::selected(const QRect& rect) {
    if (state_ != State::Selecting) return;
    auto reply = std::exchange(selectReply_, {});
    if (auto e = setRect(rect)) {
        if (reply) reply(e, {});
        fail(e);
        return;
    }
    emit event({{"event", "selected"}, {"rect", rectJson(rect_)}});
    if (!autoStart_) { if (reply) reply({}, {{"state", "ready"}, {"rect", rectJson(rect_)}}); return; }
    QPointer<ScrollCapture> guard(this);
    start([guard, reply](Error error, QJsonObject result) {
        if (reply) reply(error, result);
        // Nobody asked: the failure is the session's to report.
        else if (error && guard && guard->state_ != State::Cancelled && !guard->cancelRequested_) guard->fail(error);
    });
}

// The region must lie on one output and be at least 64 px each way.
Error ScrollCapture::setRect(const QRect& rect) {
    const auto region = [&](const QString& message) { return Error{"scroll_region", message, {{"rect", rectJson(rect)}, {"minimum", scrollMinEdge}}}; };
    if (rect.width() < scrollMinEdge || rect.height() < scrollMinEdge) return region(putgd::strings::record::scroll_capture::the_region_must_be_at(scrollMinEdge));
    QRect chosen = rect, output;
    QString name;
    if (surfaceMode() == SurfaceMode::X11) {
        // Root pixels, checked against the RandR layout like a region recording.
        RecordingTarget target;
        target.kind = QStringLiteral("region");
        target.rect = rect;
        ResolvedTarget resolved;
        if (auto e = resolveX11Target(target, resolved)) return e.code == "recording_target" ? region(e.message) : e;
        for (const auto& value : resolved.layout["outputs"].toArray()) {
            const auto native = value.toObject()["native"].toArray();
            const QRect candidate = native.size() == 4 ? QRect(native[0].toInt(), native[1].toInt(), native[2].toInt(), native[3].toInt()) : QRect();
            if (candidate.contains(rect)) { output = candidate; name = value.toObject()["identity"].toString(); }
        }
    } else {
        for (QScreen* screen : QGuiApplication::screens()) if (screen->geometry().contains(rect)) { output = screen->geometry(); name = screen->name(); }
    }
    if (output.isEmpty()) return region(putgd::strings::record::scroll_capture::the_region_must_stay_on());
    rect_ = chosen;
    screen_ = output;
    screenName_ = name;
    // X11 and layer-shell desktops draw the ring themselves; elsewhere the
    // resident's shell (the GNOME extension) draws it.
    if (surfaceMode() != SurfaceMode::Compositor) bounds_.showBounds(rect_);
    delete bar_;
    bar_ = new ScrollBar;
    bar_->setFinishKey(finishKey_);
    connect(bar_, &ScrollBar::doneRequested, this, [this] { if (job_) job_->touches.fetch_add(1); stop([](Error, QJsonObject) {}); });
    connect(bar_, &ScrollBar::autoScrollRequested, this, [this](bool on) { if (job_) job_->touches.fetch_add(1); setAutoScroll(on, true); });
    // The event follows the worker's end: nothing is injected after it.
    connect(bar_, &ScrollBar::cancelRequested, this, [this] { cancel([this](Error, QJsonObject) { emit event({{"event", "cancelled"}}); }); });
    barOutside_ = bar_->place(rect_);
    barInside_ = false;
    insideBar_ = {};
    // No room beside the rectangle (#1519): in its corner, its rows kept out of the image.
    if (!barOutside_ && surfaceMode() != SurfaceMode::Compositor && bar_->placeInside(rect_)) {
        barInside_ = true;
        const QRect g = bar_->geometry();
        insideBar_ = surfaceMode() == SurfaceMode::X11 ? QRect(barRootPoint(QPointF(g.topLeft())), barRootPoint(QPointF(g.bottomRight() + QPoint(1, 1))) - QPoint(1, 1)) : g;
        debugLog(QStringLiteral("scroll: no room beside the rectangle, the bar sits inside at %1,%2 %3x%4").arg(insideBar_.x()).arg(insideBar_.y()).arg(insideBar_.width()).arg(insideBar_.height()));
    }
    state_ = State::Ready;
    showBar();
    return {};
}

// The bar is beside the rectangle where there is room, else inside its
// corner with its rows kept out of the image (#1519). GNOME: the Shell moves
// it, which needs it on screen first, so it shows when the capture does not
// start by itself (the resident places it, then starts), and the resident
// hides it (`overlay`) only when the Shell placed no bar at all.
void ScrollCapture::showBar() {
    if (!bar_) return;
    const bool live = state_ == State::Ready || state_ == State::Starting || state_ == State::Capturing;
    const bool allowed = surfaceMode() == SurfaceMode::Compositor ? !autoStart_ : barOutside_ || barInside_;
    if (live && allowed && !barHidden_) {
        const bool was = bar_->isVisible();
        bar_->show();
        bar_->raise();
        // Where the bar and its buttons are (desktop logical pixels on Wayland,
        // root pixels on X11), for lab runs that press them as a person would.
        if (!was && debugLogEnabled()) {
            QStringList at;
            for (const char* name : {"autoScroll", "done", "cancel"})
                if (auto* button = bar_->findChild<QWidget*>(QLatin1String(name))) {
                    const QPoint p = bar_->pos() + button->mapTo(bar_, QPoint());
                    at << QStringLiteral("%1 %2,%3 %4x%5").arg(QLatin1String(name)).arg(p.x()).arg(p.y()).arg(button->width()).arg(button->height());
                }
            debugLog(QStringLiteral("scroll: bar at %1,%2 %3x%4 %5; %6").arg(bar_->x()).arg(bar_->y()).arg(bar_->width()).arg(bar_->height()).arg(barInside_ ? QStringLiteral("inside") : QStringLiteral("outside")).arg(at.join(QStringLiteral(", "))));
        }
    } else bar_->hide();
}

void ScrollCapture::start(Reply reply) {
    state_ = State::Starting;
    QPointer<ScrollCapture> guard(this);
    auto refused = [guard, reply](const Error& error) {
        if (!guard) return;
        // A cancel closed the source that was opening.
        if (guard->state_ == State::Cancelled) { reply({"cancelled", putgd::strings::record::scroll_capture::scrolling_capture_cancelled_before_it(), {}}, {}); return; }
        guard->release();
        guard->state_ = State::Failed;
        reply(error, {});
    };
    FrameTap::Source source;
    if (frames_ == "ximagesrc") {
        injector_ = std::make_unique<X11ScrollInjector>();
        source.x11Rect = rect_;
        // The root shows what the compositor last drew, and a busy Cinnamon keeps the selector's
        // outline there after it closed (#3097). Other captures wait the same way (X11SourceAdapter).
        const bool wait = std::exchange(outlineClosed_, false) && X11Capture().cinnamonCompositor();
        if (wait) QGuiApplication::sync();     // the server takes the outline down before Cinnamon is asked
        afterCinnamonDraws(wait ? 2 : 0, QDeadlineTimer(1000), [guard, source, reply] { if (guard) guard->begin(source, reply); });
        return;
    }
    if (frames_ == "image-copy") {
        auto injector = std::make_unique<WlrScrollInjector>();
        imageCopy_ = std::make_unique<ImageCopySource>();
        ImageCopySource::Target target;
        target.identity = screenName_;
        QSize size;
        QString identity;
        if (auto e = imageCopy_->open(target, &size, &identity, nullptr, false, nullptr, true)) { refused(unavailable(QStringLiteral("frame_source_unavailable"), e.message)); return; }
        // The stream is the output in its own pixels; the region is logical.
        const double sx = double(size.width()) / screen_.width(), sy = double(size.height()) / screen_.height();
        const QRect logical = rect_.translated(-screen_.topLeft());
        source.imageCopy = imageCopy_.get();
        source.streamSize = size;
        source.crop = QRect(qRound(logical.x() * sx), qRound(logical.y() * sy), qRound(logical.width() * sx), qRound(logical.height() * sy)).intersected(QRect(QPoint(), size));
        injector->setOutput(identity, size, source.crop);
        injector_ = std::move(injector);
        begin(source, std::move(reply));
        return;
    }
    if (frames_ == "mutter-screencast") {
        injector_ = std::make_unique<MutterScrollInjector>(mutter_);
        mutter_.recordAreaLinked(rect_, [guard, reply, refused](Error error, MutterScreenCast::Stream stream) {
            if (!guard) return;
            if (error) { refused(error.code == "scroll_unavailable" ? error : unavailable(QStringLiteral("frame_source_unavailable"), error.message)); return; }
            FrameTap::Source source;
            source.pipewireNode = stream.node;
            guard->begin(source, reply);
        });
        return;
    }
#ifdef PUTGD_RECORD_KDE_SCREENCAST
    if (frames_ == "kde-screencast") {
        injector_ = std::make_unique<KdeFakeInput>();
        // The pointer hidden and the output's own pixels, not one per logical pixel.
        kde_.streamRegion(rect_, [guard, reply, refused](Error error, KdeScreencast::Stream stream) {
            if (!guard) return;
            if (error) { refused(unavailable(QStringLiteral("frame_source_unavailable"), error.message)); return; }
            FrameTap::Source source;
            source.pipewireNode = stream.node;
            guard->begin(source, reply);
        }, true, true);
        return;
    }
#endif
    refused(unavailable(QStringLiteral("frame_source_unavailable"), putgd::strings::record::scroll_capture::no_screen_capture_source_is()));
}

void ScrollCapture::afterCinnamonDraws(int drawings, QDeadlineTimer deadline, std::function<void()> next) {
    if (drawings <= 0 || state_ != State::Starting || cancelRequested_) { next(); return; }
    if (deadline.hasExpired()) {
        debugLog(QStringLiteral("scroll: Cinnamon did not draw in time; capturing without waiting"));
        next();
        return;
    }
    // Cinnamon writes a picture while it draws and shows that drawing afterwards, so once the second
    // picture is written the first drawing is on the screen. One pixel is enough.
    CaptureFrame pixel;
    pixel.nativeRect = QRect(rect_.topLeft(), QSize(1, 1));
    auto* request = new CinnamonRegionCapture({pixel}, ResourceLimits{}, this);
    cinnamonWait_ = request;
    connect(request, &CinnamonRegionCapture::acquired, this, [this, drawings, deadline, next](QList<CaptureFrame>, const Error& error) {
        if (error && state_ == State::Starting && !cancelRequested_) debugLog("scroll: Cinnamon did not draw on request (" + error.code + "); capturing without waiting");
        afterCinnamonDraws(error ? 0 : drawings - 1, deadline, next);
    });
    QTimer::singleShot(int(deadline.remainingTime()), request, &CinnamonRegionCapture::cancel);
    request->start();
}

void ScrollCapture::begin(const FrameTap::Source& source, Reply reply) {
    auto refused = [this, reply](const Error& error) { release(); state_ = State::Failed; reply(error, {}); };
    // A cancel that arrived while the source was opening starts nothing.
    if (state_ != State::Starting || cancelRequested_) { release(); reply({"cancelled", putgd::strings::record::scroll_capture::scrolling_capture_cancelled_before_it(), {}}, {}); return; }
    if (!injector_ || !injector_->unavailableReason().isEmpty()) { refused(unavailable(QStringLiteral("injection_unavailable"), injector_ ? injector_->unavailableReason() : putgd::strings::record::scroll_capture::desktop_doesnt_allow_put_gd())); return; }
    removeFiles();
    if (auto e = tap_.start(source)) { refused(e); return; }
    job_ = std::make_shared<Job>();
    job_->owner = this;
    job_->tap = &tap_;
    job_->gate.injector = injector_.get();
    job_->spoolPath = staging_ + "/rows.spool";
    job_->pngPath = staging_ + "/scroll.png";
    job_->rect = rect_;
    job_->screen = screen_;
    job_->bar = bar_ && bar_->isVisible() && surfaceMode() == SurfaceMode::X11 ? bar_->geometry() : QRect();
    job_->maxHeight = maxHeight_;
    job_->maxPixels = maxPixels_;
    job_->fromTop = fromTop_;
    job_->paintedPointer = frames_ == "image-copy";
    job_->hyprland = job_->paintedPointer && desktopNamesHyprland() && !desktopNamesBudgie();
    job_->endedByDesktop = [this] { return mutter_.closedByCompositor(); };
    job_->autoStart = autoAtStart_;
    job_->shellPointer = shellPointer_ && surfaceMode() == SurfaceMode::Compositor;
    job_->wantAuto.store(autoAtStart_);
    job_->insideBar = barInside_ ? insideBar_ : QRect();
    // Nothing is injected while the user drives.
    job_->gate.paused.store(!autoAtStart_);
    QPointer<ScrollCapture> guard(this);
    const std::weak_ptr<Job> weak = job_;
    job_->prepareAuto = [guard, weak](unsigned serial) {
        QMetaObject::invokeMethod(guard, [guard, weak, serial] {
            if (guard) guard->prepareAuto();
            if (auto job = weak.lock()) job->prepared.store(serial);
        }, Qt::QueuedConnection);
    };
    job_->gate.tookPointer = [guard] { QMetaObject::invokeMethod(guard, [guard] { if (guard) guard->pause(QStringLiteral("pointer")); }, Qt::QueuedConnection); };
    state_ = State::Capturing;
    pausedBy_.clear();
    autoOn_ = autoAtStart_;
    progressState_ = autoAtStart_ ? (fromTop_ ? QStringLiteral("scrollingToTop") : QStringLiteral("autoScrolling")) : QStringLiteral("waiting");
    lastProgress_ = {};
    watchSeqBase_ = 0;
    haveSeen_ = lastWasArrival_ = false;
    watchTakeover_.begin();
    arrivedMs_ = -1;
    job_->gate.origin = QPointF(rect_.topLeft());
    // Where the desktop cannot be asked where the pointer is, a pointer pulled
    // back from under the hand is put back (X11 asks before every motion).
    job_->gate.desktopCorrects = surfaceMode() != SurfaceMode::X11;
    if (frames_ == "kde-screencast" && surfaceMode() == SurfaceMode::LayerShell) {
        bounds_.showHeartbeat(screen_.topLeft());
        heartbeat_.start(heartbeatMs);
    }
    if (bar_) { bar_->setState(progressState_); bar_->setAutoScroll(autoOn_); }
    showBar();
    debugLog(QStringLiteral("scroll: capturing %1,%2 %3x%4 with %5").arg(rect_.x()).arg(rect_.y()).arg(rect_.width()).arg(rect_.height()).arg(injector_->name()));
    worker_ = std::thread(&ScrollCapture::work, job_);
    // Escape on X11 is Done: the image so far is kept.
    if (surfaceMode() == SurfaceMode::X11) escape_.start([this](quint32) { if (state_ == State::Capturing && !stopRequested_ && !cancelRequested_) stop([](Error, QJsonObject) {}); });
    reply({}, {{"state", "capturing"}, {"rect", rectJson(rect_)}});
}

void ScrollCapture::stop(Reply reply) {
    if (state_ == State::Done) { reply({}, finished_); return; }
    // A Stop behind a Cancel whose worker has not ended yet is answered as the
    // Cancel will end the capture, not as a fault: the resident took the
    // refusal for a failed capture (acceptance of 2026-11-11).
    if (state_ == State::Capturing && job_ && cancelRequested_) { reply({"cancelled", putgd::strings::record::scroll_capture::scrolling_capture_cancelled(), {}}, {}); return; }
    if (state_ != State::Capturing || !job_ || cancelRequested_) { reply(stateError(putgd::strings::record::scroll_capture::nothing_is_being_captured()), {}); return; }
    if (stopReply_) { reply(stateError(putgd::strings::record::scroll_capture::the_capture_is_already_stopping()), {}); return; }
    stopRequested_ = true;
    stopReply_ = std::move(reply);
    // A Resume waiting for the mouse to be still does not go on after Stop.
    resumePending_ = false;
    resumeQuiet_.stop();
    job_->stop.store(true);
    if (bar_) bar_->setState(QStringLiteral("finishing"));
}

void ScrollCapture::cancel(Reply reply) {
    if (state_ == State::Capturing && job_) {
        // The worker ends before its next injection; the reply waits for it.
        if (cancelReply_) { reply({}, {}); return; }
        cancelRequested_ = true;
        cancelReply_ = std::move(reply);
        resumePending_ = false;
        resumeQuiet_.stop();
        job_->discard.store(true);
        job_->stop.store(true);
        if (bar_) bar_->hide();
        return;
    }
    // Set first: closing a source that is still opening reports through start().
    if (state_ != State::Failed) state_ = State::Cancelled;
    if (auto pending = std::exchange(selectReply_, {})) pending({"cancelled", putgd::strings::record::scroll_capture::scrolling_capture_cancelled(), {}}, {});
    closeSelector();
    release();
    removeFiles();
    reply({}, {});
}

// The user moved the mouse while auto-scroll was on (#1514). The gate closes
// at once; the session sees it before its next injection, hands the wheel back
// and goes on following whatever the user does.
void ScrollCapture::pause(const QString& by) {
    if (!job_ || state_ != State::Capturing || stopRequested_ || cancelRequested_) return;
    job_->gate.paused.store(true);
    const bool wasResuming = resumePending_;
    resumePending_ = false;
    resumeQuiet_.stop();
    // The desktop is the user's again: also when Resume's quiet period had put
    // the watch up and auto-scroll was not on yet (#1520's review).
    if (watch_) watch_->hide();
    if (!autoOn_) {
        // Paused already, or the user drives: a pause in Resume's quiet
        // period keeps the reason it was paused for.
        if (wasResuming) {
            if (bar_) {
                bar_->setAutoScroll(false);
                // Lost stays lost on the bar, as in sessionProgress: shown
                // paused, the bar would offer Auto-scroll, which the session
                // refuses while the page is lost (#2708).
                if (progressState_ == "lost") bar_->setState(QStringLiteral("lost"), pausedBy_ == "lost" ? pausedBy_ : QString());
                else if (!pausedBy_.isEmpty()) bar_->setPaused(pausedBy_);
                else bar_->setState(progressState_ == "paused" ? QStringLiteral("following") : progressState_);
            }
            dropAutoSurfaces();
            emitProgress();
        }
        return;
    }
    autoOn_ = false;
    pausedBy_ = by;
    // The pad goes a moment later: a pointer pulled back from under the hand
    // is still being put back where the hand has it (Gate::held).
    QPointer<ScrollCapture> guard(this);
    QTimer::singleShot(300, this, [guard] { if (guard && !guard->autoOn_ && !guard->resumePending_) guard->dropAutoSurfaces(); });
    debugLog(QStringLiteral("scroll: auto-scroll paused by %1 at t=%2").arg(by).arg(FrameTap::nowMs() % 1000000));
    if (bar_) {
        bar_->setAutoScroll(false);
        if (progressState_ == "lost") bar_->setState(QStringLiteral("lost"));
        else bar_->setPaused(by);
    }
    emitProgress();
}
void ScrollCapture::setAutoScroll(bool on, bool quiet) {
    if (!job_ || state_ != State::Capturing || stopRequested_ || cancelRequested_) return;
    if (!on) { autoOff(); return; }
    if (autoOn_ || resumePending_) return;
    resume(quiet);
}
// The bar's Auto-scroll waits until the hand is off the mouse: the click
// itself comes with motion, and a pause the moment it begins helps nobody.
void ScrollCapture::resume(bool quiet) {
    if (!job_ || autoOn_ || state_ != State::Capturing || stopRequested_ || cancelRequested_) return;
    if (!quiet) { resumeNow(); return; }
    resumePending_ = true;
    if (bar_) bar_->setState(QStringLiteral("resuming"));
    emitProgress();
    // The rest and the watch go up now: the watch sees whether the hand is
    // still moving over the page, with the gate still closed (pointerSeen
    // restarts the quiet period).
    raiseAutoSurfaces();
    resumeQuiet_.start(resumeQuietMs);
}
void ScrollCapture::resumeNow() {
    // Never after Stop or Cancel: the quiet period's timer can still fire.
    if (!job_ || autoOn_ || state_ != State::Capturing || stopRequested_ || cancelRequested_) return;
    resumePending_ = false;
    resumeQuiet_.stop();
    pausedBy_.clear();
    // The pointer is wherever the user left it: the capture's next motion is
    // its own, and the user is told from the capture again once it has arrived.
    job_->gate.detecting.store(false);
    job_->gate.resting.store(false);
    job_->gate.resetVisits();
    job_->gate.injector->beginPointerRun();
    watchSeqBase_ = job_->gate.seq.load();
    haveSeen_ = lastWasArrival_ = false;
    watchTakeover_.begin();
    arrivedMs_ = -1;
    autoOn_ = true;
    // The rest and the watch are up before the gate opens: an off and an on
    // that came before the worker read either took them down, and the worker
    // may still be in a step (CodeRabbit on #1536).
    raiseAutoSurfaces();
    // The gate opens before the session hears of it, or it would find itself paused.
    job_->gate.paused.store(false);
    job_->wantAuto.store(true);
    job_->autoSerial.fetch_add(1);
    debugLog(QStringLiteral("scroll: auto-scroll on at t=%1").arg(FrameTap::nowMs() % 1000000));
    if (bar_) { bar_->setAutoScroll(true); bar_->setState(QStringLiteral("autoScrolling")); }
    emitProgress();
}
void ScrollCapture::autoOff() {
    if (!job_) return;
    resumePending_ = false;
    resumeQuiet_.stop();
    job_->wantAuto.store(false);
    job_->autoSerial.fetch_add(1);
    job_->gate.paused.store(true);
    const bool was = autoOn_ || !pausedBy_.isEmpty();
    autoOn_ = false;
    pausedBy_.clear();
    dropAutoSurfaces();
    if (was) debugLog(QStringLiteral("scroll: auto-scroll off at t=%1").arg(FrameTap::nowMs() % 1000000));
    if (bar_) {
        bar_->setAutoScroll(false);
        const QString state = lastProgress_["state"].toString();
        bar_->setState(state == "lost" || state == "following" || state == "waiting" ? state : lastProgress_["placed"].toInt() > 1 ? QStringLiteral("following") : QStringLiteral("waiting"));
    }
    emitProgress();
}
// The worker is about to send auto-scroll's first wheel step of a run: the
// pointer's rest, and on layer-shell desktops the watch with holes at the
// wheel points.
void ScrollCapture::prepareAuto() {
    if (!job_ || !autoOn_ || state_ != State::Capturing) return;
    raiseAutoSurfaces();
}
void ScrollCapture::raiseAutoSurfaces() {
    if (!job_ || state_ != State::Capturing) return;
    if (!restWindow_) placeRest();
    // The image-copy route is already selected. Let the asynchronous request
    // handle a busy socket instead of probing it on the GUI thread at Resume.
    if (!hyprlandPointer_ && job_->hyprland && !HyprlandIpc::requestSocket().isEmpty())
        watchHyprlandPointer();
    // GNOME: the Shell watches the pointer everywhere for the length of the
    // auto-scroll (the bar's window sees it only on the bar, #1531).
    if (job_->shellPointer && !shellWatchOn_) {
        shellWatchOn_ = true;
        job_->pointerArmed.store(false);
        emit event(QJsonObject{{"event", "pointerWatch"}, {"on", true}});
    }
    if (surfaceMode() == SurfaceMode::LayerShell && job_->rest) {
        // The wheel points as the session finds them (ScrollSession::wheelPoints),
        // in desktop logical pixels: the entry just inside the edge the pointer
        // rests beyond, and the three park points.
        const int above = insideBar_.top() - rect_.top() - insideBarMargin();
        const int rows = barInside_ && above > rect_.height() / 4 ? above : rect_.height();
        const QPoint at = *job_->rest - rect_.topLeft();
        QList<QPointF> holes;
        if (!QRect(QPoint(), rect_.size()).contains(at)) {
            const RunPoint e = ScrollSession::entryPoint({at.x(), at.y()}, 48, rect_.width(), rows);
            holes << QPointF(rect_.topLeft()) + QPointF(e.x, e.y);
        }
        for (int position = 0; position < 3; ++position) {
            const RunPoint p = ScrollSession::parkPoint(position, rect_.width(), rows);
            holes << QPointF(rect_.topLeft()) + QPointF(p.x, p.y);
        }
        if (!watch_) showWatch(holes);
        else { watch_->show(); watchWindow_ = watch_->windowHandle(); }
        // Plasma Wayland (#2717): for any wheel point far from the outside rest,
        // pick a nearby rest spot on the already-mapped transparent watch surface
        // so visits never oscillate across KWin's 100 px Shake Cursor threshold.
        std::vector<Job::WatchRest> watchRests;
        if (frames_ == "kde-screencast" && watch_) {
            std::vector<WatchRect> cutouts;
            cutouts.reserve(size_t(holes.size()) + 2);
            for (const QPointF& hole : holes) {
                const QPoint tl = (hole - QPointF(4, 4)).toPoint();
                cutouts.push_back({tl.x(), tl.y(), 8, 8});
            }
            if (bar_ && bar_->isVisible()) {
                const QRect bg = bar_->geometry();
                cutouts.push_back({bg.x(), bg.y(), bg.width(), bg.height()});
            }
            if (pad_) {
                const QRect pg = pad_->geometry();
                cutouts.push_back({pg.x(), pg.y(), pg.width(), pg.height()});
            }
            const WatchRect screenRect{screen_.x(), screen_.y(), screen_.width(), screen_.height()};
            const WatchPoint initial{double(job_->rest->x()), double(job_->rest->y())};
            for (const QPointF& hole : holes) {
                if (const auto spot = chooseWatchRest({hole.x(), hole.y()}, initial, screenRect, cutouts))
                    watchRests.push_back({hole, QPointF(spot->x, spot->y)});
            }
            if (!watchRests.empty() && debugLogEnabled()) {
                QStringList pairs;
                for (const auto& wr : watchRests)
                    pairs << QStringLiteral("%1,%2->%3,%4").arg(wr.hole.x(), 0, 'f', 1).arg(wr.hole.y(), 0, 'f', 1).arg(wr.rest.x(), 0, 'f', 1).arg(wr.rest.y(), 0, 'f', 1);
                debugLog(QStringLiteral("scroll: watch rests for distant wheel points: %1").arg(pairs.join(' ')));
            }
        }
        std::lock_guard lock(job_->restMutex);
        job_->watchRests = std::move(watchRests);
    }
}
void ScrollCapture::dropAutoSurfaces() {
    hyprlandPointer_.reset();
    if (shellWatchOn_) {
        shellWatchOn_ = false;
        emit event(QJsonObject{{"event", "pointerWatch"}, {"on", false}});
    }
    delete pad_;
    pad_ = nullptr;
    delete watch_;
    watch_ = nullptr;
    restWindow_.clear();
    watchWindow_.clear();
    if (job_) {
        std::lock_guard lock(job_->restMutex);
        job_->rest.reset();
        job_->watchRests.clear();
    }
}
// The session's progress (worker thread, queued here). A hand-back the
// session made by itself (it lost the page, the user scrolled, nothing
// scrolled under the wheel) closes the gate and takes the surfaces down;
// progress from before the latest auto-scroll request decides nothing.
void ScrollCapture::sessionProgress(const QJsonObject& p) {
    if (!job_ || state_ != State::Capturing || stopRequested_ || cancelRequested_) return;
    lastProgress_ = {{"state", p["state"]}, {"height", p["height"]}, {"placed", p["placed"]}, {"skipped", p["skipped"]}, {"steps", p["steps"]}, {"pixelsPerNotch", p["pixelsPerNotch"]}};
    const QString driver = p["driver"].toString(), by = p["pausedBy"].toString();
    progressState_ = p["state"].toString();
    const bool current = unsigned(p["serial"].toDouble()) == job_->autoSerial.load();
    if (current && driver == "user" && autoOn_ && !resumePending_) {
        job_->gate.paused.store(true);
        autoOn_ = false;
        if (watch_) watch_->hide();
        dropAutoSurfaces();
        debugLog(QStringLiteral("scroll: auto-scroll handed the wheel back (%1)").arg(by.isEmpty() ? QStringLiteral("off") : by));
    }
    // A real motion can reach the GUI before the worker's timeout report.
    // Keep that observation for this run. Resume clears the previous reason.
    if (current && driver == "user" && !by.isEmpty() &&
        !(pausedBy_ == "pointer" && by == "pointer_unavailable")) pausedBy_ = by;
    if (bar_) {
        bar_->setHeight(p["height"].toInt());
        bar_->setPicture(p["picture"].toBool());
        if (!resumePending_) {
            bar_->setAutoScroll(autoOn_);
            if (progressState_ == "paused") bar_->setPaused(pausedBy_.isEmpty() ? by : pausedBy_);
            else bar_->setState(progressState_, progressState_ == "lost" && by == "lost" ? by : QString());
        }
    }
    emitProgress();
}
QJsonObject ScrollCapture::pauseView() const {
    QJsonObject view{{"state", "capturing"}, {"driver", autoOn_ ? "putgd" : "user"}, {"paused", !pausedBy_.isEmpty()}};
    if (!pausedBy_.isEmpty()) view["pausedBy"] = pausedBy_;
    return view;
}
void ScrollCapture::emitProgress() {
    QJsonObject progress = lastProgress_;
    progress["event"] = "progress";
    if (!progress.contains("state")) progress["state"] = progressState_;
    if (resumePending_) progress["state"] = QStringLiteral("resuming");
    // What the bar's Auto-scroll button allows now: off while the page is lost.
    progress["autoScrollAvailable"] = ScrollBar::autoScrollAvailable(progress.value("state").toString(), autoOn_);
    const auto view = pauseView();
    progress.remove("pausedBy");
    for (auto i = view.begin(); i != view.end(); ++i) if (i.key() != "state") progress[i.key()] = i.value();
    if (!progress.contains("height")) { progress["height"] = 0; progress["placed"] = 0; progress["skipped"] = 0; progress["steps"] = 0; progress["pixelsPerNotch"] = 0; }
    emit event(progress);
}

// Where the pointer rests between wheel steps (#1514): on the bar where it is
// beside the rectangle, in a margin of the bar that holds no button and on its
// edge nearest the rectangle, so the way to the page is short (Plasma's
// "shake cursor", ScrollSession::entryPoint); else at the old rest spot, 16 px
// outside the rectangle, on a clear pad of the helper's own. Where frames show
// a painted pointer the arrow, which hangs down and right from its tip, stays
// out of the rectangle. With no such place (the rectangle fills its output, or
// GNOME without the bar) there is none, and the user's motion is not seen.
void ScrollCapture::placeRest() {
    const auto mode = surfaceMode();
    const bool painted = frames_ == "image-copy";
    const QRect capture = mode == SurfaceMode::X11 ? barLogicalRect(rect_) : rect_;
    const QRect output = mode == SurfaceMode::X11 ? barLogicalRect(screen_) : screen_;
    const QRect guard = capture.adjusted(-2, -2, 2, 2);
    QWidget* surface = nullptr;
    QRect place;
    std::optional<QPoint> rest;
    const bool barShown = bar_ && bar_->isVisible() && !barHidden_;
    const QRect bar = mode == SurfaceMode::Compositor ? shellBar_ : barShown && (barOutside_ || barInside_) ? bar_->geometry() : QRect();
    // The bar inside the rectangle (#1519) covers page rows the image leaves out: the pointer may rest on it.
    const QRect onBar = barInside_ ? bar.adjusted(4, 4, -4, -4) : QRect();
    const auto clear = [&](const QPoint& p) {
        return onBar.contains(p) || (painted ? paintedPointerClear(p.x() - capture.x(), p.y() - capture.y(), capture.width(), capture.height())
                                             : !guard.contains(p));
    };
    if (barShown && !bar.isEmpty() && (barInside_ || !bar.intersects(capture))) {
        // Over the state text at the bar's left end, never a button, and at
        // least 14 px from every edge of the bar: a hand's first motion
        // event (about 6 px at a brisk pace) then lands on the bar and is
        // seen, where at 3 px from its edge it left the bar at once and its
        // leave was taken for the capture's own (GNOME acceptance, two
        // pull-backs in one try).
        const int inset = 14;
        qint64 best = -1;
        for (int y = bar.top() + inset; y <= bar.bottom() - inset; y += 2)
            for (int x = bar.left() + 16; x <= bar.left() + bar.width() * 35 / 100; x += 4) {
                const QPoint p(x, y);
                if (!clear(p)) continue;
                const int dx = std::max({capture.left() - x, 0, x - capture.right()}), dy = std::max({capture.top() - y, 0, y - capture.bottom()});
                const qint64 d = qint64(dx) * dx + qint64(dy) * dy;
                if (best < 0 || d < best) { best = d; rest = p; }
            }
        // The way into the rectangle stays short (Plasma's shake cursor): a bar
        // whose text end is far from the rectangle is no rest where a pad can be.
        if (rest && best > 60 * 60 && mode != SurfaceMode::Compositor && !barInside_) rest.reset();
        if (rest) { surface = bar_; place = bar; }
    }
    if (!rest && mode != SurfaceMode::Compositor) {
        const QRect& r = capture;
        for (const QPoint& candidate : {QPoint(r.left() - awayMargin, r.top() + r.height() / 3), QPoint(r.right() + 1 + awayMargin, r.top() + r.height() / 3),
                                        QPoint(r.center().x(), r.top() - awayMargin), QPoint(r.center().x(), r.bottom() + 1 + awayMargin)}) {
            QRect pad(candidate - QPoint(padSize / 2, padSize / 2), QSize(padSize, padSize));
            // Kept off the rectangle: moved outward by as much as it overlaps.
            if (candidate.x() < r.left()) pad.moveRight(std::min(pad.right(), r.left() - 1));
            else if (candidate.x() > r.right()) pad.moveLeft(std::max(pad.left(), r.right() + 1));
            else if (candidate.y() < r.top()) pad.moveBottom(std::min(pad.bottom(), r.top() - 1));
            else pad.moveTop(std::max(pad.top(), r.bottom() + 1));
            if (!output.contains(pad) || pad.intersects(capture) || (barShown && bar.intersects(pad)) || !pad.contains(candidate) || !clear(candidate)) continue;
            auto* w = new ClearSurface("putgd-scroll-rest");
            const auto screens = QGuiApplication::screens();
            QScreen* on = nullptr;
            for (QScreen* each : screens) if (each->geometry().contains(pad)) on = each;
            if (mode == SurfaceMode::LayerShell && on) barToLayer(w, on, pad, false);
            else w->setGeometry(pad);
            w->show();
            pad_ = w;
            surface = w;
            place = pad;
            rest = candidate;
            break;
        }
    }
    if (!rest || !surface) {
        debugLog(QStringLiteral("scroll: no rest surface, the user's motion is not watched"));
        return;
    }
    restLocal_ = QPointF(*rest - place.topLeft());
    restOrigin_ = QPointF(place.topLeft());
    restWindow_ = surface->windowHandle();
    {
        std::lock_guard lock(job_->restMutex);
        job_->rest = mode == SurfaceMode::X11 ? barRootPoint(QPointF(*rest)) : *rest;
    }
    // Initialized before the worker starts; updated under sentMutex if Plasma Wayland rests on the watch.
    job_->gate.setInitialRestLogical(QPointF(*job_->rest));
    debugLog(QStringLiteral("scroll: rest on the %1 at %2,%3 (local %4,%5)").arg(surface == bar_ ? QStringLiteral("bar") : QStringLiteral("pad")).arg(job_->rest->x()).arg(job_->rest->y()).arg(restLocal_.x()).arg(restLocal_.y()));
}

// A pointer event on one of the helper's surfaces: the rest (the bar or the
// pad) or the watch; local: where on it, none: it left; stamp: the event's
// time. The capture's own: arriving at the rest spot, leaving it for a visit
// it sent. The user: the pointer anywhere else on the rest once it has
// arrived there, leaving the rest with no visit sent, on the watch once the
// capture has moved it (ScrollWatchTakeover), or moved on any of them with
// nothing sent in between (so a hand is seen before the first arrival too: a
// Hyprland guest's first rest came 3.2 s into the capture, after the whole
// gesture).
void ScrollCapture::pointerSeen(bool watch, std::optional<QPointF> local, quint64 stamp) {
    if (!job_ || state_ != State::Capturing || stopRequested_ || cancelRequested_) return;
    auto& gate = job_->gate;
    const std::optional<QPointF> global = local ? std::optional<QPointF>(*local + (watch ? QPointF(screen_.topLeft()) : restOrigin_)) : std::nullopt;
    const auto activeRest = gate.currentRest();
    // Ignore watch Leave events whenever the watch is not the active rest
    // surface, including during Resume's quiet period (keeps non-KWin unchanged).
    if (!global && watch && !activeRest.onWatch) return;
    if (resumePending_) { resumeQuiet_.start(resumeQuietMs); return; }
    if (gate.paused.load()) return;
    if (!global) {
        if (gate.consumeLeave(watch)) return;
        debugLog(QStringLiteral("scroll: pointer left the rest surface with no visit sent"));
        // A leave has neither a place nor a time: it decides nothing about a pull-back.
        pause(QStringLiteral("pointer"));
        return;
    }
    const quint64 seq = gate.seq.load();
    const bool movedAlone = haveSeen_ && seq == seenSeq_ && QLineF(*global, seen_).length() > restTolerance;
    const bool afterArrival = lastWasArrival_ && arrivalStamp_ && quint32(stamp - arrivalStamp_) <= quint32(pullBackMs);
    haveSeen_ = true;
    seen_ = *global;
    seenSeq_ = seq;
    lastWasArrival_ = false;
    const bool atRest = activeRest.onWatch
        ? (watch && QLineF(*global, activeRest.point).length() <= restTolerance)
        : (!watch && QLineF(*local, restLocal_).length() <= restTolerance);
    if (atRest) {
        if (gate.resting.load()) {
            if (!gate.detecting.exchange(true)) debugLog(QStringLiteral("scroll: pointer at rest, watching from t=%1").arg(FrameTap::nowMs() % 1000000));
            // A leave that never came is not waited for.
            gate.clearStaleVisits(FrameTap::nowMs());
            lastWasArrival_ = true;
            arrivalStamp_ = stamp;
            arrivedMs_ = FrameTap::nowMs();
        }
        return;
    }
    const bool onWatch = watch && watchTakeover_.taken(gate.detecting.load(), global->x(), global->y(), restTolerance);
    QString why;
    if (movedAlone) why = QStringLiteral("moved with nothing sent");
    else if (!watch && gate.detecting.load()) why = QStringLiteral("not at its rest");
    else if (onWatch && seq > watchSeqBase_) why = QStringLiteral("on the watch");
    if (why.isEmpty()) return;
    // The gate closes first, before a line is logged, under the worker's send
    // lock: a motion is either out whole before this check or never sent.
    // The one put-back (#1514) is sent here, in the check that first sees the
    // hand, and never later: a late one moved the pointer from under a hand
    // already on its way (k72 by 92 ms, Hyprland; #1515's acceptance).
    // - The capture moved the pointer after the hand had moved it, told by the
    //   event's own time (the compositor's monotonic milliseconds, the
    //   capture's clock, used only where the two agree within a second): the
    //   pointer goes back to where the event says the hand had it.
    // - Without a watch (GNOME's rest surface sees the hand only after the move
    //   back), a motion within pullBackMs of the pointer's arrival at rest was
    //   under way when it arrived: back to the visit's point.
    // An event older than putBackLateMs, or one with no time of its own, is
    // seen too late to put the pointer back without fighting the hand: none.
    {
        std::lock_guard send(gate.sendMutex);
        const auto sent = gate.lastSent();
        const auto restNow = gate.currentRest();
        gate.paused.store(true);
        if (gate.desktopCorrects && sent.ms >= 0) {
            // base: where the hand had it; anchor: where the capture put it
            // after; latest: where the hand has it now, as far as is known.
            struct Back { QPointF base, anchor, latest; };
            std::optional<Back> back;
            const auto now = FrameTap::nowMs();
            const auto correction = pointerCorrection(now, stamp, sent.ms,
                                                      !watch && !watch_ && afterArrival);
            if (correction == PointerCorrection::Hand) back = Back{*global, sent.at, sent.at};
            if (correction == PointerCorrection::Visit) back = Back{sent.visit, restNow.point, *global};
            if (correction == PointerCorrection::TooLate)
                debugLog(QStringLiteral("scroll: the hand was seen %1 ms late; the pointer is not put back").arg(quint32(now - stamp)));
            if (back) gate.putBack(back->base - back->anchor, back->base + (back->latest - back->anchor));
        }
    }
    debugLog(QStringLiteral("scroll: pointer at %1,%2 %3 (%4)").arg(global->x()).arg(global->y()).arg(watch ? QStringLiteral("on the watch") : QStringLiteral("on the rest surface")).arg(why));
    pause(QStringLiteral("pointer"));
}

// GNOME (#1531): a position the Shell saw the pointer at. The capture's own
// motions (to a wheel point, back to the rest) are seen too and are not the
// user; any other position is the hand, decided as on a watch surface.
void ScrollCapture::shellPointerSeen(QPointF global, quint64 stamp) {
    if (!job_ || !shellWatchOn_ || state_ != State::Capturing || stopRequested_ || cancelRequested_) return;
    auto& gate = job_->gate;
    // The worker's first wheel step waits for the watch: it is marked on only
    // once this report (the first is where the pointer was when the watch
    // began) has been decided, before any motion of the capture's.
    struct Armed { Job& job; ~Armed() { if (!job.pointerArmed.exchange(true)) debugLog(QStringLiteral("scroll: the Shell watches the pointer from t=%1").arg(FrameTap::nowMs() % 1000000)); } } armed{*job_};
    if (gate.matchesShellMotion(stamp, global)) return;
    // job_->rest is the main thread's own (written here, under restMutex for the worker).
    if (job_->rest && QLineF(global, QPointF(*job_->rest)).length() <= restTolerance) return;
    pointerSeen(true, global - QPointF(screen_.topLeft()), stamp);
}

// Hyprland can leave both the bar and the watch without motion events
// (#1554). Ask the compositor asynchronously, one request at a time. An
// untimed position can hand control back, never move the pointer.
void ScrollCapture::watchHyprlandPointer() {
    hyprlandPointer_ = std::make_unique<HyprlandIpc>();
    auto* timer = new QTimer(hyprlandPointer_.get());
    timer->setSingleShot(true);
    timer->setInterval(32);
    connect(timer, &QTimer::timeout, this, [this, timer] {
        if (!job_ || job_->stop.load()) return;
        const auto sent = job_->gate.lastSent();
        if (!autoOn_ || job_->gate.paused.load() || sent.inFlight || sent.seq <= watchSeqBase_) {
            timer->start();
            return;
        }
        const ScrollPointerSample sample{sent.seq, sent.at.x(), sent.at.y()};
        hyprlandPointer_->json("j/cursorpos", [this, timer, sample](QJsonDocument doc, Error error) {
            timer->start();
            if (error || !job_ || !autoOn_ || job_->stop.load() || sample.sequence <= watchSeqBase_) return;
            const auto pos = doc.object();
            if (!pos["x"].isDouble() || !pos["y"].isDouble()) return;
            auto& gate = job_->gate;
            if (!sample.taken(gate.seq.load(), pos["x"].toDouble(), pos["y"].toDouble(), restTolerance)) return;
            {
                std::lock_guard send(gate.sendMutex);
                if (!gate.armed.load() || gate.paused.load() || gate.seq.load() != sample.sequence) return;
                gate.paused.store(true);
            }
            debugLog(QStringLiteral("scroll: Hyprland reported pointer motion outside the last placement"));
            pause(QStringLiteral("pointer"));
        });
    });
    timer->start();
}

void ScrollCapture::showWatch(const QList<QPointF>& holes) {
    if (!job_ || state_ != State::Capturing || watch_) return;
    QScreen* on = nullptr;
    for (QScreen* each : QGuiApplication::screens()) if (each->geometry() == screen_) on = each;
    if (!on) return;
    auto* w = new ClearSurface("putgd-scroll-watch");
    QRegion input(QRect(QPoint(), screen_.size()));
    // A wheel step goes to the page only through these holes, 8 px across.
    for (const QPointF& hole : holes) input -= QRect((hole - QPointF(4, 4)).toPoint() - screen_.topLeft(), QSize(8, 8));
    if (bar_ && bar_->isVisible()) input -= bar_->geometry().translated(-screen_.topLeft());
    if (pad_) input -= pad_->geometry().translated(-screen_.topLeft());
    w->setMask(input);
    barToLayer(w, on, screen_, false);
    watch_ = w;
    // Made while paused (the pause came before the first frame): kept hidden,
    // since the desktop is the user's until Resume, which shows it.
    if (job_->gate.paused.load() && !resumePending_) {
        debugLog(QStringLiteral("scroll: watch made while paused, shown on Resume"));
    } else {
        w->show();
        watchWindow_ = w->windowHandle();
    }
    QStringList where;
    for (const QPointF& hole : holes) where << QStringLiteral("%1,%2").arg(hole.x(), 0, 'f', 1).arg(hole.y(), 0, 'f', 1);
    debugLog(QStringLiteral("scroll: watch over %1 with holes at %2").arg(screenName_, where.join(' ')));
}
bool ScrollCapture::eventFilter(QObject* object, QEvent* e) {
    // The capture's pointer is only ever at its rest (on the bar or the pad,
    // cut out of the watch) or in a hole: see pointerSeen.
    const bool watch = watchWindow_ && object == watchWindow_.data(), rest = restWindow_ && object == restWindow_.data();
    if (watch || rest) {
        switch (e->type()) {
            case QEvent::MouseMove: { auto* m = static_cast<QMouseEvent*>(e); pointerSeen(watch, m->position(), m->timestamp()); break; }
            // An enter's time is not its own (Qt fills in an earlier event's).
            case QEvent::Enter: pointerSeen(watch, static_cast<QEnterEvent*>(e)->position(), 0); break;
            case QEvent::Leave: pointerSeen(watch, std::nullopt, 0); break;
            default: break;
        }
    }
    return QObject::eventFilter(object, e);
}

void ScrollCapture::finish(std::shared_ptr<Outcome> outcome) {
    if (!job_ || outcome->job != job_.get()) return;
    if (worker_.joinable()) worker_.join();
    job_.reset();
    release();
    const SessionStats& st = outcome->stats;
    debugLog(QStringLiteral("scroll: ended %1, %2 rows, placed %3, skipped %4, recovered %5, moved by user %6 by put.gd %7, %8 wheel steps, %9 px per notch, %10 ms%11")
                 .arg(QString::fromLatin1(toString(outcome->end))).arg(st.bottom - st.top).arg(st.placed).arg(st.skipped).arg(st.recovered).arg(st.movedByUser).arg(st.movedByPutgd).arg(st.steps)
                 .arg(st.pxPerNotch, 0, 'f', 1).arg(st.elapsedMs).arg(st.lastError.empty() ? QString() : QStringLiteral(" (%1)").arg(QString::fromStdString(st.lastError))));
    debugLog(QStringLiteral("scroll: %1 frames do not show what the image holds at their place or may be joined to the wrong one, %2 may be in the wrong order, %3 cells of the image no frame gave").arg(st.mismatched).arg(st.orderUnsure).arg(st.filledCells));
    if (outcome->end == SessionEnd::Finished) debugLog(QStringLiteral("scroll: Done's fresh frame added %1 rows").arg(st.rowsAtDone));
    // How fast the desktop's frame source delivered: what a person's scrolling is followed at.
    debugLog(QStringLiteral("scroll: source %1 frames in %2 ms (%3 per second), slowest response %4 ms").arg(st.framesSeen).arg(st.readMs)
                 .arg(st.readMs > 0 ? 1000.0 * (st.framesSeen - 1) / double(st.readMs) : 0.0, 0, 'f', 1).arg(st.maxResponseMs));
    auto stopReply = std::exchange(stopReply_, {});
    auto cancelReply = std::exchange(cancelReply_, {});
    if (cancelRequested_) {
        removeFiles();
        state_ = State::Cancelled;
        if (stopReply) stopReply({"cancelled", putgd::strings::record::scroll_capture::scrolling_capture_cancelled(), {}}, {});
        if (cancelReply) cancelReply({}, {});
        return;
    }
    if (outcome->nothing) {
        // Stop before the first frame was stitched, or a capture forgotten
        // (the idle bound with nothing ever moved): there is no image to keep.
        removeFiles();
        state_ = State::Cancelled;
        QJsonObject cancelled{{"event", "cancelled"}};
        if (outcome->end == SessionEnd::Forgotten) cancelled["reason"] = QStringLiteral("idle");
        emit event(cancelled);
        if (stopReply) stopReply({"cancelled", putgd::strings::record::scroll_capture::the_capture_was_stopped_before(), {}}, {});
        return;
    }
    if (outcome->error) {
        removeFiles();
        state_ = State::Failed;
        emit event({{"event", "failed"}, {"error", outcome->error.toJson()}});
        if (stopReply) stopReply(outcome->error, {});
        return;
    }
    state_ = State::Done;
    finished_ = outcome->descriptor;
    QJsonObject finished = finished_;
    finished["event"] = "finished";
    emit event(finished);
    if (stopReply) stopReply({}, finished_);
}

// The capture itself, off the main thread: the first frame, the session, the
// pointer's way back, then the spool as one PNG.
void ScrollCapture::work(std::shared_ptr<Job> job) {
    auto outcome = std::make_shared<Outcome>();
    outcome->job = job.get();
    ScrollCapture* owner = job->owner;
    const auto report = [&] { QMetaObject::invokeMethod(owner, [owner, outcome] { owner->finish(outcome); }, Qt::QueuedConnection); };
    // The first frame gives the stream's size: the rectangle at its output's scale.
    std::optional<RunFrame> first;
    const int64_t started = FrameTap::nowMs();
    while (!first && !job->stop.load() && !job->tap->lost() && FrameTap::nowMs() - started < firstFrameMs) first = job->tap->nextFrame(100);
    SessionStats stats;
    SessionEnd end = SessionEnd::NoFrames;
    int width = 0, applied = 0;
    bool spoolFailed = false, diskFull = false;
    SpoolCanvas canvas;
    int spoolFd = -1;
    if (first) {
        width = first->view.width;
        const int height = first->view.height;
        job->gate.injector->setArea(job->rect, QSize(width, height));
        applied = job->maxHeight;
        if (job->maxPixels > 0) applied = int(std::min<qint64>(applied, job->maxPixels / width));
        applied = std::max(applied, scrollMinEdge);
        const QRect& r = job->rect;
        const double sx = double(width) / r.width(), sy = double(height) / r.height();
        job->gate.sx = sx;
        job->gate.sy = sy;
        // The bar inside the rectangle (#1519), with the window manager's
        // shadow around it, in frame pixels: not the page.
        scroll::TrackerRect excluded;
        if (!job->insideBar.isEmpty()) {
            const QRect bar = job->insideBar.adjusted(-insideBarMargin(), -insideBarMargin(), insideBarMargin(), insideBarMargin()).translated(-r.topLeft());
            const int x0 = std::clamp(int(std::floor(bar.left() * sx)), 0, width), y0 = std::clamp(int(std::floor(bar.top() * sy)), 0, height);
            const int x1 = std::clamp(int(std::ceil((bar.right() + 1) * sx)), 0, width), y1 = std::clamp(int(std::ceil((bar.bottom() + 1) * sy)), 0, height);
            excluded = {x0, y0, x1 - x0, y1 - y0};
        }
        // Room at both ends: the cap's rows above the first frame and below it, and a frame besides.
        spoolFd = createPrivate(job->spoolPath);
        if (spoolFd < 0 || !canvas.open(spoolFd, width, qint64(applied) + height, qint64(applied) + 2LL * height)) spoolFailed = true;
        SessionOptions options;
        options.tracker.maxOutputRows = applied;
        options.autoScroll = job->autoStart;
        options.fromTop = job->fromTop;
        options.excluded = excluded;
        options.pointer = true;
        options.entryInset = std::max(24, int(std::lround(48 * sy)));
        // Hyprland paints the pointer into the frames whatever was asked: the
        // frames of a wheel step's visit are not the page's.
        options.blindVisits = job->paintedPointer;
        if (job->hyprland) {
            // Worker only, after Stop. The live watch may already be gone.
            // Never move the pointer to obtain a clean final frame.
            const auto pointer = [job](int timeoutMs) -> std::optional<QPointF> {
                QByteArray bytes;
                if (job->discard.load() || HyprlandIpc::requestBlocking("j/cursorpos", &bytes, timeoutMs)) return {};
                const auto pos = QJsonDocument::fromJson(bytes).object();
                if (!pos["x"].isDouble() || !pos["y"].isDouble()) return {};
                return QPointF(pos["x"].toDouble(), pos["y"].toDouble()) - job->rect.topLeft();
            };
            options.pointerOffPage = [job, pointer] {
                const auto at = pointer(250);
                return at && !job->discard.load() && paintedPointerClear(at->x(), at->y(), job->rect.width(), job->rect.height());
            };
            // While a person scrolls nothing moves the pointer off the page:
            // its place is kept out of the image instead (#2831).
            options.pointerBox = [asker = std::make_shared<PointerAsker>(pointer), sx, sy](int64_t t) -> std::optional<scroll::TrackerRect> {
                const auto box = asker->around(t);
                if (!box) return {};
                const int x = int(std::floor(box->left * sx)), y = int(std::floor(box->top * sy));
                return scroll::TrackerRect{x, y, int(std::ceil(box->right * sx)) - x, int(std::ceil(box->bottom * sy)) - y};
            };
            options.checkPointer = [owner, job](std::shared_ptr<std::atomic<PointerCheck>> reply) {
                // No send lock across IPC. This request can only answer its own
                // visit, never move the pointer or wake a subsequent run.
                const auto sent = job->gate.lastSent();
                const int64_t began = FrameTap::nowMs();
                QMetaObject::invokeMethod(owner, [owner, job, sent, reply, began] {
                    // Which of the two is slow: put.gd's main thread or Hyprland (#3110).
                    const auto answer = [reply, began, asked = FrameTap::nowMs()](PointerCheck check) {
                        reply->store(check);
                        if (const int64_t took = FrameTap::nowMs() - began; took > 250)
                            debugLog(QStringLiteral("scroll: the pointer check took %1 ms, %2 of them before Hyprland was asked%3").arg(took).arg(asked - began)
                                         .arg(check == PointerCheck::Unavailable ? QStringLiteral("; no answer") : QString()));
                    };
                    if (owner->job_ != job || !owner->hyprlandPointer_ || job->stop.load() ||
                        sent.inFlight || sent.seq <= owner->watchSeqBase_ || job->gate.paused.load()) {
                        answer(PointerCheck::Unavailable);
                        return;
                    }
                    const ScrollPointerSample sample{sent.seq, sent.at.x(), sent.at.y()};
                    owner->hyprlandPointer_->json("j/cursorpos", [job, sample, answer](QJsonDocument doc, Error error) {
                        const auto pos = doc.object();
                        if (error || !pos["x"].isDouble() || !pos["y"].isDouble()) {
                            answer(PointerCheck::Unavailable);
                            return;
                        }
                        answer(sample.check(job->gate.seq.load(), pos["x"].toDouble(), pos["y"].toDouble(), restTolerance));
                    });
                }, Qt::QueuedConnection);
            };
        }
        options.paused = [job] { return job->gate.paused.load(); };
        options.request = [job] { return std::pair<unsigned, bool>(job->autoSerial.load(), job->wantAuto.load()); };
        options.activity = [job] { return job->touches.load(); };
        // Before each run of auto-scroll: the rest and the watch (#1514) on the
        // main thread, then the rest in stream pixels.
        unsigned asked = 0;
        struct VisitRest { QPointF holeLogical; RunPoint restStream; };
        auto visitRests = std::make_shared<std::vector<VisitRest>>();
        options.beforeAuto = [job, &asked, visitRests, r, sx, sy, width, height]() -> std::optional<RunPoint> {
            const unsigned serial = ++asked;
            job->prepareAuto(serial);
            const int64_t since = FrameTap::nowMs();
            while (job->prepared.load() != serial && !job->stop.load() && FrameTap::nowMs() - since < 1000) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            // The main thread did not answer: no rest of its is taken as placed
            // (CodeRabbit on #1528); the pointer goes to a place outside all the same.
            const bool answered = job->prepared.load() == serial;
            // Mapped by the compositor before the first injection.
            if (answered && surfaceMode() == SurfaceMode::LayerShell) std::this_thread::sleep_for(std::chrono::milliseconds(150));
            // GNOME: the Shell's pointer watch is on before the first visit;
            // an extension that never answers leaves the bar's own detection.
            if (answered && job->shellPointer) {
                const int64_t asked = FrameTap::nowMs();
                while (!job->pointerArmed.load() && !job->stop.load() && FrameTap::nowMs() - asked < 500) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            const auto stream = [&](const QPointF& p) { return RunPoint{int(std::lround((p.x() - r.left()) * sx)), int(std::lround((p.y() - r.top()) * sy))}; };
            std::optional<QPoint> rest;
            std::vector<Job::WatchRest> watchRests;
            if (answered) {
                std::lock_guard lock(job->restMutex);
                rest = job->rest;
                watchRests = job->watchRests;
            }
            visitRests->clear();
            if (rest) {
                const RunPoint away = stream(QPointF(*rest));
                std::vector<Gate::RestTarget> gateWatch;
                gateWatch.reserve(watchRests.size());
                visitRests->reserve(watchRests.size());
                for (const auto& wr : watchRests) {
                    const RunPoint s = stream(wr.rest);
                    const QPointF actualLogical(r.left() + s.x / sx, r.top() + s.y / sy);
                    gateWatch.push_back({QPoint(s.x, s.y), actualLogical, true});
                    visitRests->push_back({wr.hole, s});
                }
                job->gate.setRestTargets(Gate::RestTarget{QPoint(away.x, away.y), QPointF(*rest), false}, std::move(gateWatch));
                return away;
            }
            job->gate.setRestTargets(std::nullopt, {});
            // No surface of the helper's to rest on: a place outside the rectangle
            // all the same, where nobody watches for the user's motion.
            for (const QPoint& candidate : {QPoint(r.left() - awayMargin, r.top() + r.height() / 3), QPoint(r.right() + 1 + awayMargin, r.top() + r.height() / 3),
                                            QPoint(r.center().x(), r.top() - awayMargin), QPoint(r.center().x(), r.bottom() + 1 + awayMargin)})
                if (job->screen.contains(candidate) && !job->bar.contains(candidate)) return stream(QPointF(candidate));
            // A painted arrow hangs down and right of its tip: off the screen in the bottom right corner.
            if (job->paintedPointer) return RunPoint{width - 1, height - 1};
            return std::nullopt;
        };
        options.restForVisit = [visitRests, r, sx, sy](RunPoint at) -> std::optional<RunPoint> {
            if (visitRests->empty()) return std::nullopt;
            const QPointF atLogical(r.left() + at.x / sx, r.top() + at.y / sy);
            for (const auto& entry : *visitRests)
                if (QLineF(atLogical, entry.holeLogical).length() <= restTolerance) return entry.restStream;
            return std::nullopt;
        };
        options.onProgress = [owner, job](const SessionProgress& p) {
            QJsonObject o{{"state", QString::fromLatin1(toString(p.state))}, {"driver", QString::fromLatin1(toString(p.driver))}, {"pausedBy", QString::fromLatin1(toString(p.pausedBy))},
                          {"height", double(p.height)}, {"placed", p.placed}, {"skipped", p.skipped}, {"steps", p.steps}, {"pixelsPerNotch", std::round(p.pixelsPerNotch * 10) / 10},
                          {"picture", p.picture}, {"serial", double(p.serial)}};
            QMetaObject::invokeMethod(owner, [owner, job, o] { if (owner->job_ == job) owner->sessionProgress(o); }, Qt::QueuedConnection);
        };
        // Geometry of every frame's result for the lab log; never pixels.
        if (debugLogEnabled()) {
            options.onFrame = [](const scroll::TrackResult& tr, const scroll::TrackerHint& hint, int64_t t) {
                debugLog(QStringLiteral("scroll track: t=%1 %2%3 offset %4 position %5 added %6/%7 confidence %8 hint %9 state %10%11")
                             .arg(t % 1000000).arg(QString::fromLatin1(scroll::toString(tr.status)))
                             .arg(tr.reason == scroll::SkipReason::None ? QString() : QStringLiteral(" ") + QString::fromLatin1(scroll::toString(tr.reason)))
                             .arg(tr.offset).arg(tr.position).arg(tr.addedTop).arg(tr.addedBottom).arg(tr.confidence, 0, 'f', 2)
                             .arg(hint.known ? QStringLiteral("%1±%2").arg(hint.offset).arg(hint.uncertainty) : QStringLiteral("none"))
                             .arg(QString::fromLatin1(scroll::toString(tr.state))).arg(tr.recovered ? QStringLiteral(" recovered") : QString()));
            };
            options.onStep = [](int notches, RunPoint at) { debugLog(QStringLiteral("scroll step: %1 notches at %2,%3").arg(notches).arg(at.x).arg(at.y)); };
        }
        debugLog(QStringLiteral("scroll: frames %1x%2 for %3x%4, cap %5 rows, excluded %6, driver %7").arg(width).arg(height).arg(r.width()).arg(r.height()).arg(applied)
                     .arg(excluded.empty() ? QStringLiteral("none") : QStringLiteral("%1,%2 %3x%4").arg(excluded.x).arg(excluded.y).arg(excluded.w).arg(excluded.h))
                     .arg(job->autoStart ? QStringLiteral("putgd") : QStringLiteral("user")));
        Primed frames(*job->tap, *first, job->sourceGone);
        SteadyClock clock;
        ScrollSession session(job->gate, frames, clock, canvas, options);
        job->tap->watchPace(true);
        if (!spoolFailed) end = session.run(job->stop, job->discard);
        job->tap->watchPace(false);
        stats = session.stats();
        if (canvas.failed()) spoolFailed = true;
        if (canvas.error() == ENOSPC) diskFull = true;
        // X11: the pointer goes back where the user had it, unless the pipe
        // closed or the user has taken it (it then stays where they put it).
        if (job->gate.armed.load() && stats.steps > 0) job->gate.injector->restorePointer();
    } else if (job->stop.load()) end = SessionEnd::Finished;
    else if (job->tap->lost()) end = SessionEnd::SourceLost;
    // Nothing is injected from here on.
    job->gate.armed.store(false);
    // GNOME: the session was ended from the Shell's indicator. That is Done.
    if ((end == SessionEnd::InjectorFailed || end == SessionEnd::SourceLost) && job->endedByDesktop && job->endedByDesktop()) end = SessionEnd::Finished;
    if (job->layoutChanged.load()) end = SessionEnd::FrameSizeChanged;
    outcome->end = end;
    outcome->stats = stats;
    if (first && stats.topAsked)
        debugLog(QStringLiteral("scroll: way to the top %1 steps, %2 ms, %3%4").arg(stats.toTopSteps).arg(stats.toTopMs).arg(stats.topReached ? QStringLiteral("top proved") : QStringLiteral("top not proved"))
                     .arg(stats.toTopGaveUp.empty() ? QString() : QStringLiteral(" (%1)").arg(QString::fromStdString(stats.toTopGaveUp))));
    const bool kept = end == SessionEnd::Finished || end == SessionEnd::Idle || end == SessionEnd::PageEnd || end == SessionEnd::Capped;
    // What ended it (#1515). end_of_content: auto-scroll proved the end of the
    // page and no frame was skipped. A capture finished by the user is whole
    // as far as they scrolled, unless it ended lost or at the cap.
    QString reason;
    if (end == SessionEnd::Capped || stats.capReached) reason = QStringLiteral("height_cap");
    else if (end == SessionEnd::PageEnd && stats.skipped == 0 && !stats.endBlank) reason = stats.topAsked && !stats.topReached ? QStringLiteral("top_not_reached") : QStringLiteral("end_of_content");
    else if (stats.endedLost) reason = QStringLiteral("lost_track");
    else reason = QStringLiteral("done");
    const bool truncated = reason == "height_cap" || reason == "lost_track" || reason == "top_not_reached";
    const qint64 rows = canvas.bottom() - canvas.top();
    if (spoolFailed)
        outcome->error = {"encoding_failed", diskFull ? putgd::strings::record::scroll_capture::couldnt_write_the_capture_to() : putgd::strings::record::scroll_capture::the_capture_could_not_be(),
                          {{"stage", "capture"}, {"check", "spool"}}};
    else if (end == SessionEnd::Discarded) {}
    else if (end == SessionEnd::Finished && (stats.placed == 0 || rows <= 0)) outcome->nothing = true;
    // A capture left alone until the idle bound in which nothing ever moved:
    // no picture of one screen is saved, uploaded or put in History.
    else if (end == SessionEnd::Forgotten) outcome->nothing = true;
    else if (!kept) {
        switch (end) {
            case SessionEnd::InjectorFailed: outcome->error = unavailable(QStringLiteral("injection_unavailable"), putgd::strings::record::scroll_capture::the_desktop_refused_the_scroll()); outcome->error.details["stage"] = "capture"; break;
            case SessionEnd::NotReady: outcome->error = {"capture_timeout", putgd::strings::record::scroll_capture::a_modifier_key_stayed_held(), {{"stage", "capture"}, {"check", "modifiers_released"}}}; break;
            case SessionEnd::FrameSizeChanged: outcome->error = {"display_changed", putgd::strings::record::scroll_capture::the_display_changed_during_the(), {{"stage", "capture"}}}; break;
            case SessionEnd::SourceLost: outcome->error = unavailable(QStringLiteral("frame_source_unavailable"), putgd::strings::record::scroll_capture::the_frame_stream_ended_during()); outcome->error.details["stage"] = "capture"; break;
            default: outcome->error = {"capture_timeout", putgd::strings::record::scroll_capture::the_screen_capture_stream_didnt(), {{"stage", "capture"}, {"check", "first_frame"}}}; break;
        }
    } else if (!job->discard.load()) {
        // The spool as one PNG, straight from the file's pages.
        const qint64 raw = rows * qint64(width) * 4;
        const uchar* pixels = rows > 0 ? canvas.image() : nullptr;
        if (!pixels) outcome->error = {"encoding_failed", putgd::strings::record::scroll_capture::the_captures_staging_file_could_not(), {{"stage", "encode"}, {"check", "spool"}}};
        else {
            const QImage image(pixels, width, int(rows), qsizetype(width) * 4, QImage::Format_RGB32);
            BoundedFile png(raw + raw / 1000 + rows + 65536, job->discard);
            const int fd = createPrivate(job->pngPath);
            bool written = fd >= 0 && png.open(fd, QIODevice::WriteOnly, QFileDevice::AutoCloseHandle);
            if (fd >= 0 && !written) ::close(fd);
            if (written) {
                QImageWriter writer(&png, "png");
                // A fast zlib level: a 30,000-row image must encode inside the stop deadline.
                writer.setQuality(50);
                written = writer.write(image) && png.flush();
            }
            const qint64 bytes = png.size();
            png.close();
            QCryptographicHash hash(QCryptographicHash::Sha256);
            QFile check(job->pngPath);
            if (written && !job->discard.load() && check.open(QIODevice::ReadOnly) && hash.addData(&check) && check.size() == bytes) {
                const QString scrolledBy = stats.movedByUser > 0 && stats.movedByPutgd > 0 ? QStringLiteral("both") : stats.movedByPutgd > 0 ? QStringLiteral("putgd") : stats.movedByUser > 0 ? QStringLiteral("user") : QStringLiteral("none");
                const double fps = stats.readMs > 0 ? std::round(10000.0 * (stats.framesSeen - 1) / double(stats.readMs)) / 10 : 0;
                outcome->descriptor = {{"path", job->pngPath}, {"bytes", double(bytes)}, {"sha256", QString::fromLatin1(hash.result().toHex())}, {"width", width}, {"height", int(rows)},
                    {"endReason", reason}, {"truncated", truncated}, {"appliedMaxHeight", applied},
                    {"scrolledBy", scrolledBy}, {"framesPlaced", stats.placed}, {"framesSkipped", stats.skipped}, {"endedLost", stats.endedLost}, {"reachedEnd", stats.reachedEnd},
                    {"foundAgain", stats.foundAgain}, {"mismatched", stats.mismatched}, {"orderUnsure", stats.orderUnsure},
                    {"stats", QJsonObject{{"steps", stats.steps}, {"pixelsPerNotch", std::round(stats.pxPerNotch * 10) / 10}, {"lowConfidenceSteps", stats.byExpectation + stats.onHint}, {"elapsedMs", double(stats.elapsedMs)},
                                          {"frames", stats.framesSeen}, {"recovered", stats.recovered}, {"pinnedRegions", stats.pinnedRegions}, {"framesPerSecond", fps},
                                          {"rowsAtDone", double(stats.rowsAtDone)}}}};
                // A fixed-rate source (X11): the rate asked for, the rate at the
                // end, what it delivered while the session read, and why it went
                // down (#2064). For this capture alone, not a shared log.
                if (const FrameTap::Rate rate = job->tap->rate(); rate.asked > 0) {
                    QJsonObject source{{"asked", rate.asked}, {"atEnd", rate.now}, {"delivered", std::round(rate.delivered * 10) / 10}};
                    if (!rate.fallback.isEmpty()) source["fallback"] = rate.fallback;
                    // At the rate asked for, and over the two pace windows that
                    // made it go down: the loop's, the grab's and the copy's CPU
                    // time a frame, and how long each waited for a CPU (#2099).
                    const auto loadJson = [](const FrameTap::Load& load) {
                        const auto tenth = [](double v) { return std::round(v * 10) / 10; };
                        QJsonObject at{{"ms", load.ms}, {"framesTaken", double(load.taken)}};
                        if (load.known && load.taken > 0) {
                            at["loopCpuMsPerFrame"] = tenth(load.loopCpuMs / double(load.taken));
                            at["loopWaitedMs"] = tenth(load.loopWaitedMs);
                            at["grabCpuMsPerFrame"] = tenth(load.grabCpuMs / double(load.grabbed));
                            at["grabWaitedMs"] = tenth(load.grabWaitedMs);
                            at["copyCpuMsPerFrame"] = tenth(load.copyCpuMs / double(load.copied));
                            at["copyWaitedMs"] = tenth(load.copyWaitedMs);
                        }
                        return at;
                    };
                    if (rate.load.ms > 0) source["atAsked"] = loadJson(rate.load);
                    if (rate.trigger.ms > 0) source["fallbackWindows"] = loadJson(rate.trigger);
                    QJsonObject statsObject = outcome->descriptor["stats"].toObject();
                    statsObject["sourceRate"] = source;
                    outcome->descriptor["stats"] = statsObject;
                }
                // Rows under the bar inside the region that no frame showed clear (#1519).
                if (stats.hiddenCells > 0) { outcome->descriptor["hiddenCells"] = double(stats.hiddenCells); outcome->descriptor["hiddenRows"] = double(stats.hiddenRows); }
                // noteCode names the note for the resident, which says it in its own words; the note is for the log.
                if (end == SessionEnd::Idle) { outcome->descriptor["note"] = putgd::strings::record::scroll_capture::nobody_scrolled_used_the_bar(SessionOptions{}.idleLimitMs / 60000); outcome->descriptor["noteCode"] = QStringLiteral("idle"); }
                else if (reason == "lost_track") outcome->descriptor["note"] = putgd::strings::record::scroll_capture::the_capture_was_finished_put();
                else if (stats.endBlank) outcome->descriptor["noteCode"] = QStringLiteral("blank_end"), outcome->descriptor["note"] = putgd::strings::record::scroll_capture::scroll_stopped_where_the_page();
                if (stats.topAsked && !stats.topReached) {
                    // Whatever ended the capture: its first row is not the page's.
                    outcome->descriptor["topReached"] = false;
                    if (reason == "top_not_reached" && !stats.toTopGaveUp.empty()) { outcome->descriptor["note"] = QString::fromStdString(stats.toTopGaveUp); outcome->descriptor.remove("noteCode"); }
                }
            } else if (!job->discard.load()) outcome->error = {png.exceeded() ? "input_excessive" : "encoding_failed", png.exceeded() ? putgd::strings::record::scroll_capture::the_encoded_png_exceeded_its() : putgd::strings::record::scroll_capture::couldnt_write_the_captured_png(), {{"stage", "encode"}, {"check", "png"}}};
        }
    }
    canvas.close();
    if (spoolFd >= 0) ::close(spoolFd);
    QFile::remove(job->spoolPath);
    if (outcome->error || outcome->nothing || job->discard.load()) QFile::remove(job->pngPath);
    report();
}
}
