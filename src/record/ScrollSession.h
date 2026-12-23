// The scroll capture's session loop (#1515): every frame of the region goes to
// the tracker (core/ScrollTracker.h) as it arrives, whoever scrolls. Two
// drivers sit on top of it:
//
// - the user: nothing is injected, the pointer is not moved, and the image
//   grows as the page moves under the user's own wheel, touchpad, keys or
//   scrollbar;
// - put.gd (auto-scroll): wheel steps at a steady pace, each small enough
//   that the frames of its animation overlap well, with the pointer visiting
//   the rectangle for the step only (#1514). It hands the wheel back when the
//   user moves the mouse or scrolls, when it cannot find its place again, and
//   when nothing scrolls under it; it ends the capture at the end of the page.
//
// Switching between the two keeps the image: the tracker follows the page
// through both. Standard library only, behind small interfaces, so the same
// loop runs against the synthetic application in test_scroll_session and
// against the frame tap and a desktop injector in the helper. It blocks: the
// helper runs it on a worker thread.
#pragma once
#include "core/ScrollTracker.h"
#include "ScrollPointerHistory.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace putgd::record {
// What auto-scroll may do to the desktop: wheel notches and pointer motion,
// never buttons, never keys. Points are frame pixels of the captured
// rectangle; a point outside the frame is outside the rectangle on the screen.
struct RunInjector {
    virtual ~RunInjector() = default;
    // Positive scrolls the content down. False when the event could not be sent.
    virtual bool scroll(int notches) = 0;
    virtual bool movePointer(int x, int y) = 0;
    // The wheel has come to rest: said to the desktop where it can be said
    // (KWin's fake input: an axis stop). True when something was sent.
    virtual bool rest() { return false; }
    // Before the first injection. X11 waits here until the modifier keys are up
    // (Ctrl plus wheel zooms); false when they never were, or `stop` was set.
    virtual bool waitReady(const std::atomic<bool>& stop) { (void)stop; return true; }
    // Called while auto-scroll is paused by the mouse, every few ms. Nothing
    // is injected then: the helper's one put-back of a pointer it pulled from
    // under the user's hand (#1514) goes out in the check that sees the hand.
    virtual void held() {}
};
struct RunFrame {
    scroll::FrameView view;    // valid until the next nextFrame() that returns a frame
    int64_t timestampMs = 0;   // the loop clock's time
};
struct RunFrames {
    virtual ~RunFrames() = default;
    // The newest frame, newer than the last one returned, or nothing after
    // timeoutMs. A stream that sends nothing while the screen is still is fine.
    virtual std::optional<RunFrame> nextFrame(int timeoutMs) = 0;
    // The source ended and no more frames will come.
    virtual bool lost() const { return false; }
    // A frame grabbed from the screen after this call began, whatever the
    // stream has sent: a damage-driven stream sends nothing while the screen
    // is still. Nothing when the source cannot give one.
    virtual std::optional<RunFrame> freshFrame(int timeoutMs) { (void)timeoutMs; return std::nullopt; }
};
struct RunClock {
    virtual ~RunClock() = default;
    virtual int64_t nowMs() = 0;
    virtual void sleepMs(int ms) = 0;
};
struct RunPoint { int x = 0, y = 0; };

// The canvas the tracker writes to, which the way to the top can empty: the
// image then starts again at the top of the page.
class SessionCanvas : public scroll::TrackerCanvas {
public:
    virtual void clear() = 0;
    // The image can no longer be written (its file could not grow): the
    // session ends at once.
    virtual bool failed() const { return false; }
};

enum class Driver { User, Putgd };
const char* toString(Driver);
// Why auto-scroll handed the wheel back by itself.
enum class HandBack {
    None,
    Pointer,     // the user moved the mouse (#1514)
    PointerUnavailable, // the desktop could not confirm the pointer position
    Scrolled,    // the page moved against auto-scroll's direction: the user scrolled
    Lost,        // the tracker lost the page and a step back did not find it again
    NoMovement,  // nothing scrolled under the wheel at any of its points
};
const char* toString(HandBack);
// What the bar says, as one word an agent reads.
enum class SessionState { Waiting, Following, Lost, ScrollingToTop, AutoScrolling, Paused };
const char* toString(SessionState);

struct SessionProgress {
    SessionState state = SessionState::Waiting;
    Driver driver = Driver::User;
    HandBack pausedBy = HandBack::None;
    long long height = 0;      // rows of the image so far
    int placed = 0, skipped = 0;
    int steps = 0;             // wheel steps auto-scroll sent
    double pixelsPerNotch = 0;
    bool picture = false;      // the image has a frame: Done keeps something
    unsigned serial = 0;       // the last auto-scroll request the session has acted on
};

enum class SessionEnd {
    Finished,          // the stop flag: Done, the hotkey, Esc, scroll.stop
    Idle,              // nobody scrolled or used a control for idleLimitMs
    Forgotten,         // the same, and no placed frame ever moved: nothing to keep, ended like Cancel
    CanvasFailed,      // the image could not be written (its spool file could not grow: a full disk)
    PageEnd,           // auto-scroll reached the end of the page
    Capped,            // the image reached its height cap
    Discarded,         // the discard flag (Cancel)
    NoFrames,          // the source never delivered a frame
    SourceLost,
    FrameSizeChanged,  // the frames changed size (the display changed)
    InjectorFailed,    // the desktop refused auto-scroll's input
    NotReady,          // auto-scroll: modifier keys stayed down (X11)
};
const char* toString(SessionEnd);

struct SessionStats {
    // The tracker's counts for the image (after the way to the top, the
    // image's tracker only).
    int frames = 0, placed = 0, noMovement = 0, skipped = 0, recovered = 0, longestSkipRun = 0;
    int byExpectation = 0, onHint = 0, pinnedRegions = 0;
    // Cells under the excluded rectangle no frame showed clear, filled with
    // their column's plain colour, and the rows that hold them.
    long long hiddenCells = 0, hiddenRows = 0;
    // Frames that do not show what the image holds at their place or may be
    // joined to the wrong one, and cells no frame gave (TrackTotals).
    int mismatched = 0;
    // Frames that may belong on the other side of the one before (TrackTotals).
    int orderUnsure = 0;
    long long filledCells = 0;
    // Placed frames that moved, by who drove at the time.
    int movedByUser = 0, movedByPutgd = 0;
    // Every frame the source delivered, and how long the session read them:
    // the frame rate the desktop gives.
    int framesSeen = 0;
    int64_t readMs = 0;
    // Auto-scroll.
    int steps = 0, notches = 0, autoRuns = 0, handBacks = 0, stepsBack = 0;
    long long rowsAtDone = 0;     // what Done's fresh frame added to the image
    double pxPerNotch = 0;
    int maxResponseMs = 0;
    bool reachedEnd = false;   // auto-scroll proved the end of the page
    // The end was found where the page showed nothing: a blank stretch taller
    // than the region looks the same (reachedEnd is false then).
    bool endBlank = false;
    // Times the tracker lost the page while the person turned it and found
    // its place again. A place found again may be a look-alike one: the
    // result says so, and the image may be missing rows there. Auto-scroll's
    // own way back to its place is not counted.
    int foundAgain = 0;
    bool endedLost = false;    // the session ended while the tracker was lost
    bool capReached = false;
    bool topAsked = false, topReached = false;
    std::string toTopGaveUp;   // why the way to the top ended without proof
    int toTopSteps = 0;
    int64_t toTopMs = 0, elapsedMs = 0;
    long long top = 0, bottom = 0;  // the image's extent in page rows
    std::string lastError;
};

struct SessionOptions {
    scroll::TrackerOptions tracker;
    // The driver at the start.
    bool autoScroll = false;
    // Auto-scroll goes to the top of the page first, when it begins while
    // nothing has moved yet; the image then starts at the top.
    bool fromTop = false;
    // A rectangle of the frame that is not the page: put.gd's bar where it
    // has to sit inside the region (#1519). The tracker keeps it out of the
    // image (ScrollTracker::setExcluded) and the wheel is not turned over it.
    scroll::TrackerRect excluded;
    // A session that nobody touches (no frame placed with movement, no
    // command) for this long ends as Idle, the image kept.
    int idleLimitMs = 600000;
    int firstFrameTimeoutMs = 3000;
    // Auto-scroll's pace. A step is this share of the frame's height (frames
    // of a smooth scroll overlap the more, the smaller it is), at most
    // maxNotches. It is settled when the page has not moved for settleMs; a
    // step that moved nothing for responseMs (or responseFactor times the
    // slowest answer seen, at most responseMaxMs) is still.
    double stepFraction = 0.40;
    int maxNotches = 12;
    // The next step goes only once the page has been seen at rest, as a
    // person's scrolling gives it for free: a frame that shows what the last
    // placed frame showed, at least settleMs after the page last moved; or no
    // frame at all for restQuietMs after the last that moved (a stream that
    // sends a frame only when the picture changes: KWin, Mutter, image copy).
    // Chrome leaves parts of the page undrawn while a scroll runs on: a step
    // taken at 85% of the last one's way left cells of the image that no
    // frame ever showed drawn (Python's documentation, 2026-11-14), at 16.7 s
    // per 10,000 px; the rest costs 22.4 s and leaves none. nextAtShare > 0
    // takes the next step once the page has moved that share of the step.
    double nextAtShare = 0;
    int restFrames = 1;
    int restQuietMs = 100;
    // Done takes a fresh frame of the screen (waiting at most this long) before it finishes.
    int freshAtDoneMs = 1500;
    // Lost: up to this many steps back, each judged on three frames and at
    // least recoverWaitMs, before auto-scroll hands the page back; and no
    // more than this many ways back in a row that the image did not grow after.
    int recoverTries = 5, recoverWaitMs = 2500;
    int settleMs = 150;
    int responseMs = 600;
    double responseFactor = 3.0;
    int responseMaxMs = 3000;
    int stepTimeoutMs = 3000;   // a step whose page never rests is taken as settled after this
    // The longest step before two steps have agreed on the distance per notch (#3612).
    int unsureNotches = 2;
    int partWaitMs = 1000;      // the longest wait for a further part of a step on a slow desktop (#3612)
    int stepGapMs = 40;
    // How long an animated wheel step is expected to take, for the hint.
    int animationMs = 300;
    // The way to the top: wheel steps up of toTopNotches, doubled while the
    // page moves up to toTopMaxNotches; the top is two checked steps that
    // moved nothing and a fresh frame that agrees. At most toTopLimitMs;
    // a page that never comes to rest for toTopRestlessMs gives up.
    int toTopNotches = 10, toTopMaxNotches = 40, toTopLimitMs = 90000, toTopRestlessMs = 15000;
    // The pointer: auto-scroll moves it into the rectangle for each wheel
    // step and back to `away` (its rest on a surface of the helper's) right
    // after. Without `away` it stays at the wheel point. beforeAuto, when
    // set, gives the rest for each run of auto-scroll instead.
    bool pointer = false;
    std::optional<RunPoint> away;
    // The frames show the pointer (Hyprland paints it whatever was asked):
    // frames from a wheel step's visit, and the next, do not go to the tracker.
    bool blindVisits = false;
    int entryInset = 48, pointerSettleMs = 60, leaveDelayMs = 30;
    // The user took the pointer, or auto-scroll is off on the helper's side:
    // nothing may be injected while it returns true (#1514).
    std::function<bool()> paused;
    // Each placement, wheel send and return needs its own observation on
    // Hyprland. A late answer cannot authorize a subsequent action. Without
    // one within pointerAnswerMs auto-scroll hands the page back.
    std::function<void(std::shared_ptr<std::atomic<PointerCheck>>)> checkPointer;
    int pointerAnswerMs = 2000;
    // Done during a painted-pointer visit needs a fresh, unobscured grab.
    std::function<bool()> pointerOffPage;
    // Asked once before auto-scroll's first injection of each run (the
    // helper puts up its rest and watch surfaces): where the pointer rests
    // between wheel steps. Must not block long.
    std::function<std::optional<RunPoint>()> beforeAuto;
    // Optional per-wheel-point rest spot (frame pixels) for a visit to `at`.
    // When unset or returning std::nullopt, visits return to `away`. Used on
    // Plasma Wayland so visits to a distant fallback wheel point rest beside
    // `at` on the watch surface instead of oscillating across hundreds of
    // pixels and triggering KWin's Shake Cursor effect (#2717).
    std::function<std::optional<RunPoint>(RunPoint at)> restForVisit;
    // Requests from other threads: auto-scroll on or off (a serial that
    // changes with every request, and the wish), and a count of commands
    // that changes with every one (they count against the idle bound).
    std::function<std::pair<unsigned, bool>()> request;
    std::function<unsigned()> activity;
    // After every frame and every change of state; on the loop's thread.
    std::function<void(const SessionProgress&)> onProgress;
    // Every frame's result, with its hint (diagnostics, tests).
    std::function<void(const scroll::TrackResult&, const scroll::TrackerHint&, int64_t t)> onFrame;
    // Every wheel step: notches, and where.
    std::function<void(int notches, RunPoint at)> onStep;
};

class ScrollSession {
public:
    ScrollSession(RunInjector&, RunFrames&, RunClock&, SessionCanvas&, SessionOptions);
    ~ScrollSession();
    ScrollSession(const ScrollSession&) = delete;
    ScrollSession& operator=(const ScrollSession&) = delete;
    // Runs until the stop or discard flag, the idle bound, the cap, the end
    // of the page under auto-scroll, or a failure. The tracker is finished on
    // every path that keeps an image (its pinned parts written once).
    SessionEnd run(const std::atomic<bool>& stop, const std::atomic<bool>& discard);
    const SessionStats& stats() const { return stats_; }
    const scroll::ScrollTracker& tracker() const { return *tracker_; }
    // Where the wheel is turned: just inside the edge the pointer rests
    // beyond, else the centre a third down, near the right edge, two thirds down.
    static RunPoint parkPoint(int position, int width, int height);
    static RunPoint entryPoint(RunPoint away, int entryInset, int width, int height);
    // Where a visit first puts the pointer: this many pixels beside the wheel
    // point, inside the watch's hole around it (8 px across), so the move onto
    // the point is a motion the application sees (#2408).
    static constexpr int besideOffset = 2;
    static RunPoint besidePoint(RunPoint at, int width);
    // Every point the wheel may be turned at, for a frame of this size.
    std::vector<RunPoint> wheelPoints(int width, int height) const;

private:
    enum class Phase { Off, ToTop, Step, Settle, Recover, Prove };
    void feed(const RunFrame&);
    void expireSkips(int64_t now);
    void accountWaited();
    void placeWaiting();
    void feedTracker(const scroll::FrameView&, int64_t t);
    void account(const scroll::TrackResult&, int64_t t);
    scroll::TrackerHint hintFor(int64_t t);
    void observeToTop(const scroll::FrameView&, int64_t t);
    void keepScreen(const scroll::FrameView& view);
    void beginImage();
    void observeLanding(const scroll::FrameView&, int64_t t);
    void landingTick();
    scroll::FrameView keptScreen() const { return {lastPixels_.data(), lastPixelsW_, lastPixelsH_, std::ptrdiff_t(lastPixelsW_) * 4}; }
    // Waits up to ms, feeding whatever frames come.
    bool pump(int ms);
    void applyRequests();
    void startAuto();
    enum class WheelStage { BeforeSend, AfterSend };
    bool pointerStillHere(WheelStage);
    void handBack(HandBack why);
    void autoTick();
    void toTopTick();
    void endToTop(bool proved, const std::string& gaveUp);
    void resetTracker();
    void dropOwed();
    bool visit(int notches);
    bool injected(bool sent);
    RunPoint wheelPoint() const;
    int centreIndex() const;
    int planNotches() const;
    int responseWaitMs() const;
    void settled(int64_t t);
    void measured(double sample);
    void unsure();
    void partSeen(int64_t t);
    void startRecover();
    int frameRowsFull() const { return frameH_; }
    void stillStep(int64_t t);
    void lookAtEnd();
    void observe(const scroll::FrameView&);
    void stayUntilAnswered();
    void startProof(const scroll::FrameView& end);
    void proofTick();
    SessionState state() const;
    void progress(bool force = false);
    bool interrupted() const { return stopping() || !auto_ || (opts_.request && opts_.request().first != seenSerial_); }
    bool pausedNow() const { return opts_.paused && opts_.paused(); }
    bool stopping() const { return (stop_ && stop_->load()) || (discard_ && discard_->load()); }
    void finishTracker();
    void takeScreenAtDone();

    RunInjector& injector_;
    RunFrames& source_;
    RunClock& clock_;
    SessionCanvas& canvas_;
    SessionOptions opts_;
    std::unique_ptr<scroll::ScrollTracker> tracker_;
    std::optional<scroll::FrameView> screen_;  // the frame given last, taken fresh; no other is asked for after it
    SessionStats stats_;
    const std::atomic<bool>* stop_ = nullptr;
    const std::atomic<bool>* discard_ = nullptr;
    int width_ = 0, height_ = 0;  // the tracker's frames
    int frameW_ = 0, frameH_ = 0;  // the source's frames
    int64_t firstFrameAt_ = -1;
    bool sizeChanged_ = false, capped_ = false, failed_ = false, notReady_ = false, pageEnd_ = false;
    int64_t start_ = 0, lastActivity_ = 0;
    unsigned seenSerial_ = 0, seenActivity_ = 0;
    bool readyChecked_ = false;
    // Driver, and where the pointer rests between its wheel steps.
    bool auto_ = false;
    std::optional<RunPoint> away_;
    // Blind: frames until this time are a visit's (blindVisits).
    int64_t blindUntil_ = -1;
    // When the last frame since the wheel was turned came, if it was left out
    // as a visit's; -1: the page has been seen since, or no frame came.
    int64_t leftOutAt_ = -1;
    HandBack pausedBy_ = HandBack::None;
    int64_t handBackAt_ = 0;
    Phase phase_ = Phase::Off;
    bool movedYet_ = false;      // a frame has been placed that moved
    bool movedDown_ = false;     // auto-scroll has moved the page in its direction
    int64_t nextStepAt_ = 0, stepSentAt_ = -1, stepFirstMoveAt_ = -1, lastMoveAt_ = -1;
    int64_t answerLateMs_ = 0;   // how much later stepSentAt_ is than the wheel: a late pointer answer's
    int stepNotches_ = 0, stillSteps_ = 0, patience_ = 1, wheelAt_ = 0, triesHere_ = 0;
    int recoverTries_ = 0, stepCap_ = 0, goodSteps_ = 0, backNotches_ = 1, framesSinceStep_ = 0;
    int recoversWithoutGrowth_ = 0;  // ways back begun since the image last grew
    int animationMs_ = 0;        // the longest recent step animation seen
    bool notchSure_ = false;     // two steps gave stats_.pxPerNotch
    double notchBefore_ = 0;     // what the last measured step gave, until then; after that what they agreed on
    bool lateBefore_ = false;    // a part of the step before came once that one was over
    int notchTries_ = 0;         // steps that did not agree
    int mostNotches_ = 0;        // how long the next step may be, but for unsureNotches
    int64_t askedAt_ = -1;       // the first wheel the page has not answered yet
    int64_t wheeledAt_ = -1;     // when this step's wheel was turned; -1: not yet
    int64_t lateAnswerMs_ = 0;   // how long that wheel had waited when the page moved
    int64_t slowestPartMs_ = 0;  // how long the desktop has held back a part of a step lately
    int64_t lastPartAt_ = -1;    // when the last part came, of whatever step
    bool restedBefore_ = true, stepFromRest_ = true;
    long long stepMoved_ = 0;
    long long lastStepMove_ = 0;  // how far the last placed frame of this step moved
    double upSinceStep_ = 0;     // how far the page went up since auto-scroll's last step
    bool upPending_ = false;     // it went up far enough to be the user's, if the next frame agrees
    bool lostSincePlaced_ = false;  // the tracker was lost and has not found the page since (stats_.foundAgain)
    bool lastSkipped_ = false;   // the tracker's latest result was a skipped frame (dropOwed)
    bool lastStill_ = false;
    bool lastShowedStill_ = false, lastProvedStill_ = false;
    bool lastFrameBlank_ = false;   // the last frame (under auto-scroll) showed nothing  // the last frame showed the page where the last placed one had it
    int stillRun_ = 0;           // frames in a row that showed the page still
    int64_t lastFrameAt_ = -1;   // when the last frame went to the tracker
    // The hint's model of what auto-scroll's steps still owe in movement.
    double pending_ = 0, attributed_ = 0;
    int unplacedNotches_ = 0, notchPixels_ = 0;
    long long emitted_ = 0;
    bool chainHinted_ = true;    // every frame since the tracker's last placed one had a hint
    int64_t lastHintAt_ = -1;
    // The way to the top: per-row-band digests of the last frame, the frame
    // before it, the last check, and bands observed animating in place during
    // a known-stationary zero-input window (#2510).
    std::vector<uint64_t> digest_, prevDigest_, checkDigest_, scratchDigest_, toTopAnimBase_, toTopMovedDigest_;
    std::vector<uint8_t> toTopAnim_, toTopAnimMask_, toTopMovedBands_;
    int toTopRows_ = 0;
    std::vector<uint8_t> lastPixels_;
    int lastPixelsW_ = 0, lastPixelsH_ = 0;
    int64_t toTopStart_ = 0, toTopRested_ = 0, toTopSent_ = -1, toTopFirstAt_ = -1, toTopChangedAt_ = -1;
    int64_t toTopAnimObserveFrom_ = -1, toTopAnimUntil_ = -1, toTopAnimMaxUntil_ = -1;
    int toTopNotchesNow_ = 0, toTopStill_ = 0, toTopAnimFrames_ = 0;
    // Wheel points the way has turned the wheel at, and whether a step of the
    // way really moved the page (at the point it is at).
    int toTopPointsTried_ = 0;
    bool toTopChanged_ = false, toTopDone_ = false, toTopMoved_ = false, toTopMovedBefore_ = false, toTopLostStep_ = false;
    bool toTopAnimFailed_ = false, toTopAnimProbed_ = false, toTopMaskScrolled_ = false;
    // The way to the top was interrupted with a step still under way: the
    // image begins once the page rests, and when the page was last seen moving.
    bool landing_ = false, toTopTurned_ = false;  // toTopTurned_: the step's wheel was really sent
    int landingResponseMs_ = 0;  // the slowest answer seen, with the step the landing waits for
    int64_t landingChangedAt_ = -1;
    // Lost wheel steps (#3229). The picture watched for an answer while the
    // pointer stays on the page, and when it changed; and whether a still step
    // was ever followed by movement, so that standing still does not prove the
    // page's end.
    std::vector<uint64_t> watched_;
    int64_t changedAt_ = -1, visitedAt_ = -1;
    bool staying_ = false, stillSince_ = false, missedStep_ = false;
    // The proof of the end then: rounds since the image last grew, whether the
    // page answered a step up in one, and the round under way.
    int proofs_ = 0, proofNotches_ = 0;
    bool answered_ = false, proofBack_ = false, afterProof_ = false;
    int64_t proofSentAt_ = -1;
    std::vector<uint64_t> endDigest_;
    // Progress.
    SessionProgress shown_;
    int64_t shownAt_ = -1;
};
}
