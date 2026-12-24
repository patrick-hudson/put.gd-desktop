#pragma once
#include <optional>
#include "core/Error.h"
#include "core/RecordingModel.h"
#include "SmoothClock.h"
#include "X11EscapeWatch.h"
#include <QElapsedTimer>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QStringList>
#include <QRect>
#include <QTimer>
#include <QWidget>
class QTimer;
#include <functional>
#include "ui/RegionSelection.h"
#include "putgd/strings/record.h"

class QCheckBox;
class QComboBox;
class QHBoxLayout;
class QLabel;
class QPushButton;
class QTimer;
class QScreen;
namespace putgd::Ui { class Banner; }

namespace putgd::record {
// How the helper's own surfaces reach the screen. X11 windows bypass the window
// manager and use root pixels; KDE Wayland places layer-shell surfaces at
// logical positions; elsewhere on Wayland the compositor (or the desktop shell,
// through the resident) decides, and the helper shows only the bar.
enum class SurfaceMode { X11, LayerShell, Compositor };
SurfaceMode surfaceMode();
// The bar's window title; the resident passes it to the GNOME Shell extension, which finds the bar by it.
QString controlBarTitle();
// What the helper's bars share (the recording bar, the scroll capture's bar):
// the screens in Qt logical pixels, X11 root pixels as a logical rectangle
// (each screen's piece mapped at its own scale), and, on a layer-shell
// desktop, a widget made an overlay layer surface at a logical position.
QList<QRect> barScreens();
QRect barLogicalRect(const QRect& root);
// The other way: X11 root pixels of a logical point.
QPoint barRootPoint(const QPointF& logical);
void barToLayer(QWidget* widget, QScreen* screen, const QRect& logical, bool keyboard);

// Drag-to-select over every screen. Reports the selection in X11 root pixels;
// Escape or a right click cancels. Surfaces are released before reporting.
class SelectionOverlay final : public QObject {
    Q_OBJECT
public:
    explicit SelectionOverlay(QObject* parent = nullptr);
    ~SelectionOverlay() override;
    void start();
    void cancel(Error error = {"cancelled", putgd::strings::record::overlays::region_selection_cancelled(), {}});
    // Completes the selection with root pixels, as a drag release would.
    void complete(const QRect& rootRect);
signals:
    void selected(const QRect& rootRect);
    void cancelled(const putgd::Error&);
private:
    class Surface;
    friend class Surface;
    void press(QPointF);
    void move(QPointF);
    void release(QPointF);
    void finish();
    int keyboardScreen_ = -1, hintScreen_ = 0;
    QList<Surface*> surfaces_;
    // The start-up hint pill fades after about 2 s (#629).
    void repaintSurfaces();
    RegionHintFade hint_{[this] { repaintSurfaces(); }};
    RegionPaintStats stats_;
    QRectF selection_;
    QPointF anchor_;
    bool dragging_ = false, finished_ = false;
};

// The bounds (a ring just outside the recorded rectangle) and four dim strips
// covering everything outside it. Every window is transparent for input,
// bypasses the window manager (X11) or is an overlay layer surface (KDE
// Wayland) and stays on top; none of them overlaps the recorded pixels, so the
// capture never sees them. Rectangles are X11 root pixels or, on Wayland,
// logical desktop pixels. The dim strips map before the ring and before the
// control bar, so the ring and controls stay above them (#127, #599).
class BoundsOverlay final : public QObject {
    Q_OBJECT
public:
    explicit BoundsOverlay(QObject* parent = nullptr);
    ~BoundsOverlay() override;
    void showBounds(const QRect& rootRect, bool dimmed = false);
    void setDimmed(bool dimmed);
    bool isDimmed() const { return dimmed_; }
    // A clear one-pixel surface at `at`, committed again on every beat(): damage
    // on its output that changes no pixel. KWin's region stream delivers a
    // repaint reliably only when more damage follows it, so the scroll capture
    // keeps one coming while it reads frames (#1376). Gone with hideAll().
    void showHeartbeat(const QPoint& at);
    void beat();
    void hideAll();
    QRect rect() const { return rect_; }
private:
    void add(QList<QWidget*>& into, const QRect& geometry, const QColor& color);
    // Four strips around rect_ in `color`, replacing any.
    void addDim(const QColor& color);
    static inline const QColor dimColor{0, 0, 0, 110};
    QRect rect_;
    QList<QWidget*> ring_, dim_, heart_;
    bool dimmed_ = false;
};

// The floating controls: state dot and retained time, target and output,
// system-audio and format choices before Record, and Record / Pause / Resume /
// Stop / Discard…. It is placed outside the recorded rectangle when it fits
// (placeBar) and placed again whenever its size changes, so it never leaves its
// screen. When it has to sit inside, it collapses to a handle (state dot,
// Resume while paused, Stop) from Record on. On X11 it can be dragged; a bar
// outside the rectangle cannot be dragged into it. On a narrow screen (or at
// a large text size) it takes two rows: state and Start/Pause/Stop/Discard on
// the first, target, audio and format on the second. Discard… once recording
// has begun asks in the bar itself, with Keep recording or Keep paused first.
class ControlBar final : public QWidget {
    Q_OBJECT
public:
    struct Options {
        QString targetLabel; QStringList formats; QJsonObject codecs; bool audioSupported = false;
        // #1364: whether an input can be opened, its name, and otherwise why not.
        bool microphoneAvailable = false; QString microphoneLabel, microphoneUnavailable;
        bool clickHighlights = false;
    };
    explicit ControlBar(const Options&, const RecordingConfig&, QWidget* parent = nullptr);
    // X11: positions the bar around rootRect (root pixels) on any screen;
    // returns false when it had to sit inside it.
    bool placeAround(const QRect& rootRect);
    // KDE Wayland: makes the bar an overlay layer surface below or above the
    // logical rectangle, else on another screen, else inside its corner. Call
    // before the first show; returns whether it stays outside the rectangle.
    bool placeOnLayer(const QRect& logical);
    // Collapse to the handle while recording, paused or stopping.
    void setHandleWhileRecording(bool handle) { handle_ = handle; refresh(); updateTicker(); }
    bool handleWhileRecording() const { return handle_; }
    bool outside() const { return outside_; }
    void setState(const QString& state);  // ready | recording | paused | stopping
    // The pipeline's retained time in microseconds, or -1 with no recording. The bar reads it on
    // each tick while recording and counts smoothly between frames (#2158).
    void setTimeSource(std::function<qint64()> source) { timeSource_ = std::move(source); }
    // The pipeline's final time, shown as it is.
    void setRetained(qint64 us);
    // The time the bar shows, in microseconds, and whether its time ticker runs now.
    qint64 shownUs();
    bool ticking() const;
    // One row or two for this screen (Qt logical pixels); placement calls it
    // for the recorded area's screen, construction for the primary screen.
    void fitTo(const QRect& screen);
    bool twoRows() const { return twoRows_; }
    // The in-bar discard question is showing (Discard… while recording or paused).
    bool confirming() const { return confirming_; }
    RecordingConfig config() const { return config_; }
    bool requestedAudio() const { return audioIntent_; }
    bool effectiveAudio() const { return config_.audio.system; }
    QJsonObject audioState() const { return {{"requested", requestedAudio()}, {"effective", effectiveAudio()}}; }
    // The microphone toggle: what the user asked for and what is (or will be) recorded.
    bool requestedMicrophone() const { return microphoneIntent_; }
    bool effectiveMicrophone() const { return config_.audio.microphone; }
    QJsonObject microphoneState() const;
    // The input's newest peak level, 0..1, for the meter beside the toggle.
    void setMicrophoneLevel(float level);
    float microphoneLevel() const;
    // The microphone went away during the recording; the bar says so.
    void setMicrophoneLost(const QString& reason);
    // Video frames stopped arriving while the recording still runs (#3851).
    void setFrameStall(const QString& message);
    QString frameStall() const { return frameStall_; }
    // The input the toggle would open changed while the bar is at Ready: a microphone was plugged
    // in or pulled, or the default input changed. The toggle, its text and what will be recorded
    // follow; what the user asked for is kept, so a remembered choice takes effect again once there
    // is a microphone. Emits configChanged when what will be recorded changed.
    void setMicrophone(bool available, const QString& label, const QString& unavailable);
    // The toggles set as a click sets them (recording.audio); an absent value leaves its toggle alone.
    void chooseAudio(std::optional<bool> system, std::optional<bool> microphone);
signals:
    void recordRequested();
    void pauseRequested();
    void resumeRequested();
    void stopRequested();
    void cancelRequested();
    void configChanged(const RecordingConfig&);
protected:
    bool eventFilter(QObject*, QEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void paintEvent(QPaintEvent*) override;
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
private:
    enum class Placed { None, Root, Layer };
    void refresh();
    // Runs the time's ticker only while the time is on screen: while recording 60 times a second
    // on Wayland and 10 on X11,
    // five times a second while paused or stopping (to take frames still in flight).
    void updateTicker();
    void tick();
    // X11: no window manager gives the bar the keyboard, so while Esc means something to it
    // (ready, or asking whether to discard) it watches for the key itself (#3238).
    void updateEscapeWatch();
    // Answers one press of Esc, however many ways its event arrives.
    void escapePressed(quint64 time);
    void arrange(bool twoRows);
    void askDiscard();
    void keepRecording();
    // Places the bar again for its current size: by the placement rules, or,
    // after a drag, kept by its right edge on the screen it was dropped on.
    void reposition();
    void apply(const QRect& logical, int screen);
    // Moves a layer surface under the pointer, which is at `local` in the bar.
    void dragLayer(const QPoint& local);
    void finishDragStep();
    void endDrag();
    // The largest size the full bar takes in any state; placement decides with it.
    QSize widestSize();
    RecordingConfig config_;
    bool audioIntent_ = false, microphoneIntent_ = false;
    QString microphoneLost_;
    QString frameStall_;
    Ui::Banner* stallBanner_ = nullptr;
    QCheckBox* microphone_ = nullptr;
    QWidget* meter_ = nullptr;
    Options options_;
    QString state_ = "ready";
    Placed placed_ = Placed::None;
    QRect recorded_, spot_;
    int screen_ = -1, layerScreen_ = -1, fitWidth_ = 0;
    bool outside_ = false, handle_ = false, dragged_ = false, dragging_ = false, twoRows_ = false, confirming_ = false;
    QPoint dragOffset_, lastStep_, lastLocal_;
    bool lateFromNew_ = false;    // late_ is measured from the bar's new corner
    QTimer rest_;                 // the pointer rests after a move
    std::optional<QPoint> late_;  // where the pointer was last heard while a move was under way
    int moveFrames_ = 0;  // frames until the place a drag asked for last is on the screen
    QLabel *formatAudio_ = nullptr, *lockedAudio_ = nullptr, *lockedFormat_ = nullptr, *lockedFacts_ = nullptr;
    Ui::Dot* dot_ = nullptr;
    QLabel *state_label_ = nullptr, *time_ = nullptr, *target_ = nullptr, *question_ = nullptr;
    QCheckBox* audio_ = nullptr;
    QComboBox* format_ = nullptr;
    QPushButton *record_ = nullptr, *pause_ = nullptr, *resume_ = nullptr, *stop_ = nullptr, *cancel_ = nullptr, *keep_ = nullptr, *discard_ = nullptr;
    // Target, audio and format: inline after the time, or the second row.
    QWidget* choices_ = nullptr;
    QHBoxLayout* top_ = nullptr;
    std::function<qint64()> timeSource_;
    SmoothClock clock_;
    QElapsedTimer wall_;
    QTimer* ticker_ = nullptr;
    X11EscapeWatch escape_;
    bool watchingEscape_ = false;
    // The X server time of the last Esc that was answered here or by an open menu.
    quint64 escapeTime_ = 0;
};
// #198: the helper's windows in the interface's scheme. A stylesheet template
// with %token% placeholders (and %INDICATORS% for the painted tick) becomes the
// root's stylesheet, with a matching palette, and again on every scheme change.
QString formatLabel(const QString& format, const QString& codec);
QString formatTitle(const QString& format, const QString& codec);
QString formatPurpose(const QString& format, const QString& codec);
// Why to pick this output; shown as the combo item tooltip and in the review status.
QString formatHint(const QString& format, const QString& codec);
}
