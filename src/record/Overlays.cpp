#include "Duration.h"
#include "FormatBox.h"
#include <QCursor>
#include "Overlays.h"
#include "BarPlacement.h"
#include "ui/SelectionOutline.h"
#include "ui/RegionSelection.h"
#include "ui/Theme.h"
#include "ui/Ui.h"
#include "ui/Fonts.h"
#include <QApplication>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCursor>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QFontMetricsF>
#include <QElapsedTimer>
#include <QPalette>
#include <QPainter>
#include <QPaintEvent>
#include <QPushButton>
#include <QScreen>
#include <QTimer>
#include <QWindow>
#include <algorithm>
#include <cmath>
#include <utility>
#include "putgd/strings/core.h"
#include "putgd/strings/record.h"
#ifdef PUTGD_RECORD_LAYER_SHELL
#include <LayerShellQt/Window>
#endif

namespace putgd::record {
namespace {
// Keep the recording selector's original small-drag cancellation threshold;
// video selection has never promised single-pixel still-image precision.
constexpr int minimumSelectionSize=4;
}

QString controlBarTitle() { return putgd::strings::core::recording_model::control_bar_title(); }
SurfaceMode surfaceMode() {
    static const SurfaceMode mode = [] {
        if (!QGuiApplication::platformName().startsWith("wayland")) return SurfaceMode::X11;
#ifdef PUTGD_RECORD_LAYER_SHELL
        // KWin, labwc (Budgie 10.10) and Hyprland implement wlr-layer-shell; the
        // same selector serves their screenshots. Add a desktop here only once
        // its compositor's layer surfaces are accepted.
        for (const auto& desktop : qEnvironmentVariable("XDG_CURRENT_DESKTOP").split(':', Qt::SkipEmptyParts))
            if (desktop.compare("KDE", Qt::CaseInsensitive) == 0 || desktop.compare("Budgie", Qt::CaseInsensitive) == 0 || desktop.compare("Hyprland", Qt::CaseInsensitive) == 0) return SurfaceMode::LayerShell;
#endif
        return SurfaceMode::Compositor;
    }();
    return mode;
}
namespace {
#ifdef PUTGD_RECORD_LAYER_SHELL
// An overlay layer surface at a logical desktop position on `screen`; panels'
// exclusive zones are ignored so the margins are relative to the output.
void toLayer(QWidget* widget, QScreen* screen, const QRect& logical, bool keyboard) {
    widget->setScreen(screen);
    widget->setGeometry(logical);
    widget->winId();
    auto* layer = LayerShellQt::Window::get(widget->windowHandle());
    layer->setScope(QStringLiteral("putgd-record"));
    layer->setLayer(LayerShellQt::Window::LayerOverlay);
    layer->setAnchors(LayerShellQt::Window::Anchors(LayerShellQt::Window::AnchorTop) | LayerShellQt::Window::AnchorLeft);
    layer->setExclusiveZone(-1);
    layer->setKeyboardInteractivity(keyboard ? LayerShellQt::Window::KeyboardInteractivityOnDemand : LayerShellQt::Window::KeyboardInteractivityNone);
    layer->setMargins(QMargins(logical.x() - screen->geometry().x(), logical.y() - screen->geometry().y(), 0, 0));
}
#endif
constexpr Qt::WindowFlags passiveFlags = Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::X11BypassWindowManagerHint | Qt::WindowDoesNotAcceptFocus | Qt::WindowTransparentForInput;
// X11 root pixels from Qt's logical screen coordinates.
QRect toRoot(const QRectF& logical) {
    QScreen* screen = QGuiApplication::screenAt(logical.center().toPoint());
    if (!screen) screen = QGuiApplication::primaryScreen();
    const qreal dpr = screen ? screen->devicePixelRatio() : 1.0;
    const QRectF origin = screen ? screen->geometry() : QRectF();
    const QPointF native = screen ? QPointF(origin.topLeft()) * dpr : QPointF();
    const QRectF shifted = logical.translated(-origin.topLeft());
    return QRectF(native + shifted.topLeft() * dpr, shifted.size() * dpr).toAlignedRect();
}
QRectF fromRoot(const QRect& root) {
    for (QScreen* screen : QGuiApplication::screens()) {
        const qreal dpr = screen->devicePixelRatio();
        const QRectF native(QPointF(screen->geometry().topLeft()) * dpr, QSizeF(screen->geometry().size()) * dpr);
        if (native.contains(QPointF(root.center()))) {
            const QPointF local = (QPointF(root.topLeft()) - native.topLeft()) / dpr;
            return QRectF(QPointF(screen->geometry().topLeft()) + local, QSizeF(root.size()) / dpr);
        }
    }
    return root;
}
// Qt logical rectangle of root pixels that may span screens with different
// scales: each screen's piece is mapped on its own.
QRect fromRootSpan(const QRect& root) {
    QRectF span;
    for (QScreen* screen : QGuiApplication::screens()) {
        const qreal dpr = screen->devicePixelRatio();
        const QRectF native(QPointF(screen->geometry().topLeft()) * dpr, QSizeF(screen->geometry().size()) * dpr);
        const QRectF piece = QRectF(root).intersected(native);
        if (piece.isEmpty()) continue;
        span |= QRectF(QPointF(screen->geometry().topLeft()) + (piece.topLeft() - native.topLeft()) / dpr, piece.size() / dpr);
    }
    return span.isEmpty() ? fromRoot(root).toAlignedRect() : span.toAlignedRect();
}
QList<QRect> screenRects() {
    QList<QRect> rects;
    for (QScreen* screen : QGuiApplication::screens()) rects.append(screen->geometry());
    return rects;
}
// The bar in the interface's scheme (#198), a frameless surface; the primary
// actions use the shared neutral role.

}
QList<QRect> barScreens() { return screenRects(); }
QRect barLogicalRect(const QRect& root) { return fromRootSpan(root); }
QPoint barRootPoint(const QPointF& logical) { return toRoot(QRectF(logical, QSizeF(1, 1))).topLeft(); }
void barToLayer(QWidget* widget, QScreen* screen, const QRect& logical, bool keyboard) {
#ifdef PUTGD_RECORD_LAYER_SHELL
    toLayer(widget, screen, logical, keyboard);
#else
    Q_UNUSED(screen); Q_UNUSED(keyboard);
    widget->setGeometry(logical);
#endif
}

namespace {
// The microphone's level beside its toggle: a short bar that follows the
// input's peak and falls back over about a third of a second, so the user sees
// that the microphone is live before and during a recording (#1364).
class LevelBar final : public QWidget {
public:
    explicit LevelBar(QWidget* parent) : QWidget(parent) {
        setObjectName("microphoneLevel");
        setAccessibleName(putgd::strings::record::overlays::microphone_level());
        setFixedSize(Ui::scaled(44), Ui::scaled(10));
        setToolTip(putgd::strings::record::overlays::microphone_level());
    }
    void setLevel(float level) {
        // Peaks rise at once and fall slowly; quiet speech still moves the bar (square-root scale).
        const float shown = std::sqrt(std::clamp(level, 0.0f, 1.0f));
        level_ = std::max(shown, level_ * 0.72f);
        if (level_ < 0.005f) level_ = 0.0f;
        setAccessibleDescription(QStringLiteral("%1%").arg(int(level_ * 100)));
        update();
    }
    float level() const { return level_; }
protected:
    void paintEvent(QPaintEvent*) override {
        const auto& tokens = Theme::current();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF track = QRectF(rect()).adjusted(0.5, 1.5, -0.5, -1.5);
        const qreal radius = track.height() / 2;
        Ui::paintRoundedBox(&painter, track, tokens.borderStrong, {}, radius);
        if (level_ <= 0.0f) return;
        QRectF fill = track;
        fill.setWidth(std::max(track.height(), track.width() * qreal(level_)));
        Ui::paintRoundedBox(&painter, fill, level_ > 0.92f ? tokens.live : tokens.accent, {}, radius);
    }
private:
    float level_ = 0.0f;
};
}
QString formatHint(const QString& format, const QString& codec) {
    if (format == "mp4" && codec == "h265") return putgd::strings::record::overlays::smaller_files_but_firefox_chrome();
    if (format == "mp4") return putgd::strings::record::overlays::recommended_browser_sharing();
    if (format == "webm") return putgd::strings::record::overlays::vp9_with_opus_audio_plays();
    if (format == "gif") return putgd::strings::record::overlays::animation_limits();
    return putgd::strings::record::overlays::silent_animated_webp_up_to();
}
// A format's words in parts: its purpose ("Smaller video"), the purpose with its codec (the popup's title), and the
// whole label with any recommendation. The format box shows each part from these, never by cutting the label.
QString formatPurpose(const QString& format, const QString& codec) {
    if (format == "mp4") return codec == "h265" ? putgd::strings::record::overlays::smaller_video() : putgd::strings::record::overlays::compatible_video();
    if (format == "webm") return putgd::strings::record::overlays::browser_video();
    return format == "gif" ? putgd::strings::record::overlays::animated_gif() : putgd::strings::record::overlays::animated_webp();
}
QString formatTitle(const QString& format, const QString& codec) {
    if (format == "mp4") return codec == "h265" ? putgd::strings::record::overlays::smaller_video_mp4_h265() : putgd::strings::record::overlays::compatible_video_mp4_h264();
    if (format == "webm") return putgd::strings::record::overlays::browser_video_webm_vp9();
    return format == "gif" ? formatPurpose(format, codec) : putgd::strings::record::overlays::animated_webp_silent();
}
QString formatLabel(const QString& format, const QString& codec) {
    return format == "mp4" && codec != "h265" ? putgd::strings::record::overlays::compatible_video_mp4_h264_recommended() : formatTitle(format, codec);
}
namespace {
void addFormat(QComboBox* box, const QString& format, const QString& codec) {
    box->addItem(formatLabel(format, codec), QStringList{format, codec});
    const int index = box->count() - 1;
    box->setItemData(index, formatLabel(format, codec) + "\n" + formatHint(format, codec), Qt::ToolTipRole);
    box->setItemData(index, formatTitle(format, codec), FormatBox::TitleRole);
    box->setItemData(index, formatPurpose(format, codec), FormatBox::PurposeRole);
}
}

namespace {
QString displayName(QScreen* screen) {
    return putgd::strings::record::overlays::display_screen(QGuiApplication::screens().indexOf(screen) + 1);
}
}

class SelectionOverlay::Surface final : public QWidget {
public:
    Surface(SelectionOverlay& owner, QScreen* screen) : QWidget(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::X11BypassWindowManagerHint | Qt::WindowDoesNotAcceptFocus), owner_(owner), logical_(screen->geometry()) {
        setObjectName("putgd-record-select");
        setAccessibleName(putgd::strings::record::overlays::recording_region());
        describeRegion(this, {}, true, displayName(screen), screen->geometry());
        setAttribute(Qt::WA_TranslucentBackground);
        setScreen(screen);
        setGeometry(logical_.toAlignedRect());
        setCursor(Qt::CrossCursor);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        connect(&Theme::Notifier::instance(), &Theme::Notifier::changed, this, qOverload<>(&QWidget::update));
    }
    // Damage only the outline rings and pills of the previous and next state,
    // so a pointer event costs a few strips, not a monitor-sized repaint (#6).
    void refresh() {
        describeRegion(this, owner_.selection_, true, displayName(QGuiApplication::screens()[activeScreen()]), QGuiApplication::screens()[activeScreen()]->geometry(), regionScreenFrames(), owner_.dragging_);
        const auto next = chromeArea();
        update(painted_ | next);
        painted_ = next;
    }
    QRegion chromeArea() const {
        const int own = std::max(0, int(QGuiApplication::screens().indexOf(screen())));
        QList<QRectF> displays;
        for (auto* output : QGuiApplication::screens()) displays.append(output->geometry());
        return regionChromeArea(rect(), QFontMetrics(font()), owner_.selection_.translated(-logical_.topLeft()), regionSizeLabel(owner_.selection_), own == owner_.hintScreen_ && owner_.hint_.visible(), regionLabelDisplay(displays, owner_.selection_) == own);
    }
protected:
    void paintEvent(QPaintEvent* e) override {
        QElapsedTimer work;
        work.start();
        QPainter painter(this);
        painter.setClipRegion(e->region());
        // No scrim on any display (#629): the outline, a fading hint and the size.
        const auto clipped = owner_.selection_.intersected(logical_);
        if (!clipped.isEmpty()) paintSelectionOutline(painter, clipped.translated(-logical_.topLeft()));
        const int own = std::max(0, int(QGuiApplication::screens().indexOf(screen())));
        QList<QRectF> displays;
        for (auto* output : QGuiApplication::screens()) displays.append(output->geometry());
        paintRegionChrome(painter, rect(), owner_.selection_.translated(-logical_.topLeft()), regionSizeLabel(owner_.selection_), own == owner_.hintScreen_, owner_.hint_.opacity(), regionLabelDisplay(displays, owner_.selection_) == own);
        owner_.stats_.painted(work.nsecsElapsed() / 1e6);
    }
    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() == Qt::RightButton) { owner_.cancel(); return; }
        if (e->button() == Qt::LeftButton) { owner_.press(e->globalPosition()); grabMouse(); }
    }
    void mouseMoveEvent(QMouseEvent* e) override { owner_.move(e->globalPosition()); }
    void mouseReleaseEvent(QMouseEvent* e) override { if (e->button() == Qt::LeftButton) { releaseMouse(); owner_.release(e->globalPosition()); } }
    bool event(QEvent* e) override {
        if (e->type() == QEvent::KeyPress) { auto* key = static_cast<QKeyEvent*>(e); if (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab) { keyPressEvent(key); return true; } }
        return QWidget::event(e);
    }
    int activeScreen() const { return owner_.keyboardScreen_ >= 0 ? owner_.keyboardScreen_ : std::max(0, int(QGuiApplication::screens().indexOf(screen()))); }
    void keyPressEvent(QKeyEvent* e) override {
        int screen = activeScreen();
        QList<QRectF> screens;
        for (auto* output : QGuiApplication::screens()) screens.append(output->geometry());
        const bool switched = switchRegionDisplay(owner_.selection_, screens, screen, e->key(), e->modifiers());
        switch (switched ? RegionKeyAction::Change : regionKey(owner_.selection_, screens[screen], e->key(), e->modifiers())) {
        case RegionKeyAction::Cancel: owner_.cancel(); break;
        case RegionKeyAction::Accept: owner_.complete(toRoot(owner_.selection_)); break;
        case RegionKeyAction::Change: owner_.keyboardScreen_ = screen; owner_.dragging_ = false; for (auto* s : owner_.surfaces_) s->refresh(); break;
        case RegionKeyAction::Ignore: e->ignore(); break;
        }
    }

private:
    SelectionOverlay& owner_;
    QRectF logical_;
    QRegion painted_;
};
SelectionOverlay::SelectionOverlay(QObject* parent) : QObject(parent) {}
void SelectionOverlay::repaintSurfaces() { for (auto* surface : surfaces_) surface->refresh(); }
SelectionOverlay::~SelectionOverlay() { finish(); for (auto* s : surfaces_) delete s; }
void SelectionOverlay::start() {
    for (QScreen* screen : QGuiApplication::screens()) { auto* surface = new Surface(*this, screen); surfaces_.append(surface); surface->show(); surface->raise(); }
    Surface* focus = surfaces_.isEmpty() ? nullptr : surfaces_.first();
    for (auto* s : surfaces_) if (s->geometry().contains(QCursor::pos())) focus = s;
    if (focus) { keyboardScreen_ = hintScreen_ = QGuiApplication::screens().indexOf(focus->screen()); focus->grabKeyboard(); for (auto* surface : surfaces_) surface->refresh(); }
    hint_.start();
    connect(qGuiApp, &QGuiApplication::screenAdded, this, [this] { cancel({"display_changed", putgd::strings::record::overlays::display_changed_during_region_selection(), {}}); });
    connect(qGuiApp, &QGuiApplication::screenRemoved, this, [this] { cancel({"display_changed", putgd::strings::record::overlays::display_changed_during_region_selection(), {}}); });
}
void SelectionOverlay::press(QPointF point) { if (finished_) return; keyboardScreen_ = -1; anchor_ = point; dragging_ = true; selection_ = QRectF(point, QSizeF{}); for (auto* surface : surfaces_) surface->refresh(); }
void SelectionOverlay::move(QPointF point) { if (!dragging_ || finished_) return; selection_ = QRectF(anchor_, point).normalized(); ++stats_.moves; for (auto* s : surfaces_) s->refresh(); }
void SelectionOverlay::release(QPointF point) {
    if (!dragging_ || finished_) return;
    move(point);
    if (selection_.width()<minimumSelectionSize||selection_.height()<minimumSelectionSize) { cancel(); return; }
    const auto root = toRoot(selection_);
    finish();
    emit selected(root);
}
void SelectionOverlay::complete(const QRect& root) {
    if (finished_) return;
    finish();
    emit selected(root);
}
void SelectionOverlay::finish() {
    if (!finished_ && stats_.paints) regionDebugLog(stats_.summary(QStringLiteral("record selection")));
    finished_ = true;
    hint_.stop();
    for (auto* s : std::as_const(surfaces_)) { s->releaseKeyboard(); s->releaseMouse(); s->hide(); }
}
void SelectionOverlay::cancel(Error error) { if (finished_) return; finish(); emit cancelled(error); }

BoundsOverlay::BoundsOverlay(QObject* parent) : QObject(parent) {}
BoundsOverlay::~BoundsOverlay() { hideAll(); }
namespace {
// A flat, input-transparent surface: ring segments and dim strips.
class PassiveSurface final : public QWidget {
public:
    PassiveSurface(const QColor& color) : QWidget(nullptr, passiveFlags), color_(color) {
        setObjectName("putgd-record-bounds");
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_NoSystemBackground);
    }
    void setColor(const QColor& color) { if (color_ == color) return; color_ = color; update(); }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(rect(), color_);
    }
private:
    QColor color_;
};
}
void BoundsOverlay::add(QList<QWidget*>& into, const QRect& rect, const QColor& color) {
    if (rect.width() < 1 || rect.height() < 1) return;
#ifdef PUTGD_RECORD_LAYER_SHELL
    if (surfaceMode() == SurfaceMode::LayerShell) {
        // Layer surfaces live on one output: split strips that cross a seam.
        for (QScreen* screen : QGuiApplication::screens()) {
            const QRect piece = rect.intersected(screen->geometry());
            if (piece.isEmpty()) continue;
            auto* w = new PassiveSurface(color);
            toLayer(w, screen, piece, false);
            into.append(w);
            w->show();
        }
        return;
    }
#endif
    auto* w = new PassiveSurface(color);
    w->setGeometry(fromRoot(rect).toAlignedRect());
    into.append(w);
    w->show();
}
void BoundsOverlay::showBounds(const QRect& root, bool dimmed) {
    hideAll();
    rect_ = root;
    dimmed_ = dimmed;
    // KWin layer surfaces and Mutter override-redirect windows follow map order
    // (#127, #599). Map the dim strips before the ring and before the control bar
    // so the crisp outline and the controls always stay above the dim.
    if (dimmed_ || surfaceMode() == SurfaceMode::LayerShell || surfaceMode() == SurfaceMode::X11) addDim(dimmed_ ? dimColor : Qt::transparent);
    constexpr int thickness = 3;
    const QRect outer = root.adjusted(-thickness, -thickness, thickness, thickness);
    const QList<QRect> edges{QRect(outer.left(), outer.top(), outer.width(), thickness), QRect(outer.left(), root.bottom() + 1, outer.width(), thickness),
        QRect(outer.left(), root.top(), thickness, root.height()), QRect(root.right() + 1, root.top(), thickness, root.height())};
    for (const auto& edge : edges) add(ring_, edge, QColor(255, 255, 255, 235));
    // A dark hairline inside the white ring keeps it visible over light content.
    const QRect inner = root.adjusted(-1, -1, 1, 1);
    const QList<QRect> lines{QRect(inner.left(), inner.top(), inner.width(), 1), QRect(inner.left(), root.bottom() + 1, inner.width(), 1), QRect(inner.left(), root.top(), 1, root.height()), QRect(root.right() + 1, root.top(), 1, root.height())};
    for (const auto& line : lines) add(ring_, line, QColor(0, 0, 0, 200));
}
void BoundsOverlay::addDim(const QColor& color) {
    for (auto* w : dim_) delete w;
    dim_.clear();
    if (rect_.isEmpty()) return;
    QRect desktop;
    for (QScreen* screen : QGuiApplication::screens()) desktop |= surfaceMode() == SurfaceMode::X11 ? toRoot(screen->geometry()) : screen->geometry();
    const QList<QRect> strips{QRect(desktop.left(), desktop.top(), desktop.width(), rect_.top() - desktop.top()), QRect(desktop.left(), rect_.bottom() + 1, desktop.width(), desktop.bottom() - rect_.bottom()),
        QRect(desktop.left(), rect_.top(), rect_.left() - desktop.left(), rect_.height()), QRect(rect_.right() + 1, rect_.top(), desktop.right() - rect_.right(), rect_.height())};
    for (const auto& strip : strips) add(dim_, strip, color);
}
void BoundsOverlay::setDimmed(bool dimmed) {
    dimmed_ = dimmed;
    if ((surfaceMode() == SurfaceMode::LayerShell || surfaceMode() == SurfaceMode::X11) && !dim_.isEmpty()) {
        for (auto* w : dim_) static_cast<PassiveSurface*>(w)->setColor(dimmed ? dimColor : QColor(Qt::transparent));
        return;
    }
    if (dimmed) addDim(dimColor);
    else { for (auto* w : dim_) delete w; dim_.clear(); }
}
void BoundsOverlay::showHeartbeat(const QPoint& at) {
    for (auto* w : heart_) delete w;
    heart_.clear();
    add(heart_, QRect(at, QSize(1, 1)), Qt::transparent);
}
void BoundsOverlay::beat() {
    for (auto* w : heart_) w->update();
}
void BoundsOverlay::hideAll() {
    for (auto* w : ring_ + dim_ + heart_) delete w;
    ring_.clear();
    dim_.clear();
    heart_.clear();
    rect_ = {};
    dimmed_ = false;
}

ControlBar::ControlBar(const Options& options, const RecordingConfig& config, QWidget* parent) : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::X11BypassWindowManagerHint), config_(config), audioIntent_(config.audio.system), microphoneIntent_(config.audio.microphone), options_(options) {
    config_.audio.system = audioIntent_ && options_.audioSupported && !config_.silent();
    config_.audio.microphone = microphoneIntent_ && options_.microphoneAvailable && !config_.silent();
    setObjectName("putgd-record-bar");
    setWindowTitle(controlBarTitle());
    setAttribute(Qt::WA_ShowWithoutActivating);
    // The app's painted controls; the bar paints its own surface.
    Fonts::load();
    if (auto* app = qobject_cast<QApplication*>(QCoreApplication::instance())) Ui::apply(*app);
    connect(&Theme::Notifier::instance(), &Theme::Notifier::changed, this, [this] { refresh(); update(); });
    auto* rows = new QVBoxLayout(this);
    rows->setContentsMargins(Ui::space(Ui::Space::m), Ui::space(Ui::Space::s), Ui::space(Ui::Space::m), Ui::space(Ui::Space::s));
    rows->setSpacing(Ui::space(Ui::Space::s));
    top_ = new QHBoxLayout;
    top_->setSpacing(Ui::space(Ui::Space::s));
    rows->addLayout(top_);
    dot_ = new Ui::Dot(this);
    dot_->setFixedSize(Ui::scaled(12), Ui::scaled(12));
    // The state is written, not only coloured.
    state_label_ = new QLabel(this);
    state_label_->setObjectName("state");
    Ui::role(state_label_, "strong");
    time_ = new QLabel(durationTextMs(0), this);
    time_->setObjectName("time");
    // Mono digits are all one width, so the label keeps its size as the milliseconds change.
    Ui::setMono(time_, Ui::Type::body);
    time_->setMinimumWidth(QFontMetrics(time_->font()).horizontalAdvance(QStringLiteral("00:00.000")) + 4);
    wall_.start();
    ticker_ = new QTimer(this);
    ticker_->setObjectName("timeTicker");
    ticker_->setTimerType(Qt::PreciseTimer);
    connect(ticker_, &QTimer::timeout, this, &ControlBar::tick);
    rest_.setSingleShot(true);
    rest_.setInterval(50);
    connect(&rest_, &QTimer::timeout, this, &ControlBar::finishDragStep);
    choices_ = new QWidget(this);
    choices_->setObjectName("choices");
    auto* choices = new QHBoxLayout(choices_);
    choices->setContentsMargins(0, 0, 0, 0);
    choices->setSpacing(Ui::space(Ui::Space::s));
    target_ = new QLabel(options.targetLabel, choices_);
    target_->setObjectName("target");
    // A label that sets its size apart with " · " (the UI catalog's "Region · 960 × 600") keeps the size on one
    // line. The separator is layout, not words: RecordSession's labels are whole catalog entries without it.
    auto targetText = options.targetLabel;
    const auto dimensions = targetText.lastIndexOf(QStringLiteral(" · "));
    if (dimensions >= 0) targetText = targetText.left(dimensions + 3) + targetText.mid(dimensions + 3).replace(' ', QChar(0x00a0));
    target_->setText(targetText);
    target_->setWordWrap(true);
    target_->setMinimumWidth(0);
    target_->setToolTip(options.targetLabel);
    target_->setAccessibleName(options.targetLabel);
    audio_ = new QCheckBox(putgd::strings::record::overlays::system_audio(), choices_);
    audio_->setChecked(config.audio.system);
    microphone_ = new QCheckBox(putgd::strings::record::overlays::microphone(), choices_);
    microphone_->setObjectName("microphone");
    microphone_->setChecked(config.audio.microphone);
    meter_ = new LevelBar(choices_);
    format_ = new FormatBox(choices_);
    format_->setObjectName("format");
    format_->setProperty("purposeMinimum", true);
    format_->setAccessibleName(putgd::strings::record::overlays::recording_format());
    format_->setToolTip(putgd::strings::record::overlays::format_label());
    for (const auto& format : options.formats) {
        const auto codecs = options.codecs[format].toArray();
        if (codecs.isEmpty()) addFormat(format_, format, {});
        for (const auto& codec : codecs) addFormat(format_, format, codec.toString());
    }
    format_->setToolTip((options_.targetLabel.isEmpty() ? QString() : options_.targetLabel + QStringLiteral("\n")) + format_->currentData(Qt::ToolTipRole).toString());
    for (int i = 0; i < format_->count(); ++i) { const auto value = format_->itemData(i).toStringList(); if (value.size() == 2 && value[0] == config.format && value[1] == config.codec) format_->setCurrentIndex(i); }
    formatAudio_ = new QLabel(choices_);
    formatAudio_->setObjectName("formatAudio");
    Ui::role(formatAudio_, "muted");
    Ui::setLocked(formatAudio_, true);
    lockedAudio_ = new QLabel(choices_);
    lockedAudio_->setObjectName("lockedAudio");
    lockedFormat_ = new QLabel(choices_);
    lockedFormat_->setObjectName("lockedFormat");
    lockedFacts_ = new QLabel(choices_);
    lockedFacts_->setObjectName("recordingFacts");
    choices->addWidget(lockedFacts_);
    for (auto* label : {target_, lockedAudio_, lockedFormat_, lockedFacts_}) { Ui::role(label, "muted"); Ui::setLocked(label, true); }
    for (auto* w : std::initializer_list<QWidget*>{target_, audio_, microphone_, meter_, format_, formatAudio_, lockedAudio_, lockedFormat_}) choices->addWidget(w);
    record_ = new QPushButton(putgd::strings::record::overlays::start_recording(), this); record_->setObjectName("record");
    Ui::role(record_, "primary");
    record_->setProperty("uiSemanticIcon", true);
    pause_ = new QPushButton(putgd::strings::record::overlays::pause(), this);
    pause_->setIcon(Ui::icon("pause"));
    resume_ = new QPushButton(putgd::strings::record::overlays::resume(), this);
    resume_->setIcon(Ui::icon("play"));
    stop_ = new QPushButton(putgd::strings::record::overlays::stop_recording(), this); stop_->setObjectName("stop");
    stop_->setIcon(Ui::icon("stop"));
    Ui::role(stop_, "primary");
    cancel_ = new QPushButton(putgd::strings::record::overlays::cancel(), this);
    cancel_->setObjectName("cancel");
    cancel_->setToolTip(putgd::strings::record::overlays::cancel_recording());
    Ui::role(cancel_, "quiet");
    // The discard question, in the bar so it stays where the bar may be (never over the clip).
    question_ = new QLabel(putgd::strings::record::overlays::discard_recording(), this);
    question_->setObjectName("discardQuestion");
    Ui::role(question_, "strong");
    keep_ = new QPushButton(putgd::strings::record::overlays::keep_recording(), this);
    keep_->setObjectName("keepRecording");
    discard_ = new QPushButton(putgd::strings::record::overlays::discard_recording_action(), this);
    discard_->setObjectName("discardRecording");
    Ui::role(discard_, "danger");
    for (auto* w : std::initializer_list<QWidget*>{dot_, state_label_, time_, choices_, question_}) top_->addWidget(w);
    top_->addStretch(1);
    for (auto* w : std::initializer_list<QWidget*>{record_, pause_, resume_, stop_, keep_, discard_, cancel_}) top_->addWidget(w);
    stallBanner_ = new Ui::Banner(Ui::Banner::Tone::Warning, {}, this);
    stallBanner_->setObjectName("frameStallWarning");
    stallBanner_->setTinted(true);
    stallBanner_->setAccessibleName(putgd::strings::record::overlays::picture_stopped());
    stallBanner_->hide();
    rows->addWidget(stallBanner_);
    connect(record_, &QPushButton::clicked, this, &ControlBar::recordRequested);
    connect(pause_, &QPushButton::clicked, this, &ControlBar::pauseRequested);
    connect(resume_, &QPushButton::clicked, this, &ControlBar::resumeRequested);
    connect(stop_, &QPushButton::clicked, this, &ControlBar::stopRequested);
    // Before Record there is nothing to lose; after it, Discard… asks first.
    connect(cancel_, &QPushButton::clicked, this, [this] { if (state_ == "ready") emit cancelRequested(); else askDiscard(); });
    setTabOrder(keep_, discard_);
    connect(keep_, &QPushButton::clicked, this, &ControlBar::keepRecording);
    connect(discard_, &QPushButton::clicked, this, [this] { keepRecording(); emit cancelRequested(); });
    connect(audio_, &QCheckBox::toggled, this, [this](bool on) { if (audioIntent_ == on) return; audioIntent_ = on; config_.audio.system = on && options_.audioSupported && !config_.silent(); emit configChanged(config_); });
    connect(microphone_, &QCheckBox::toggled, this, [this](bool on) {
        if (microphoneIntent_ == on) return;
        microphoneIntent_ = on;
        config_.audio.microphone = on && options_.microphoneAvailable && !config_.silent();
        refresh();
        emit configChanged(config_);
    });
    connect(format_, &QComboBox::currentIndexChanged, this, [this](int index) {
        format_->setToolTip((options_.targetLabel.isEmpty() ? QString() : options_.targetLabel + QStringLiteral("\n")) + format_->itemData(index, Qt::ToolTipRole).toString());
        const auto value = format_->itemData(index).toStringList();
        if (value.size() != 2 || (value[0] == config_.format && value[1] == config_.codec)) return;
        config_.format = value[0];
        config_.codec = value[1];
        config_.audio.system = audioIntent_ && options_.audioSupported && !config_.silent();
        config_.audio.microphone = microphoneIntent_ && options_.microphoneAvailable && !config_.silent();
        refresh();
        emit configChanged(config_);
    });
    const QScreen* primary = QGuiApplication::primaryScreen();
    fitTo(primary ? primary->geometry() : QRect());
}
void ControlBar::arrange(bool twoRows) {
    twoRows_ = twoRows;
    auto* rows = static_cast<QVBoxLayout*>(layout());
    top_->removeWidget(choices_);
    rows->removeWidget(choices_);
    if (twoRows) rows->insertWidget(rows->indexOf(stallBanner_), choices_, 0, Qt::AlignLeft);
    else top_->insertWidget(top_->indexOf(time_) + 1, choices_);
}
void ControlBar::fitTo(const QRect& screen) {
    fitWidth_ = screen.width();
    refresh();
}
void ControlBar::askDiscard() {
    if (state_ != "recording" && state_ != "paused") return;
    confirming_ = true;
    refresh();
    updateEscapeWatch();
    keep_->setFocus();
}
void ControlBar::keepRecording() { confirming_ = false; refresh(); updateEscapeWatch(); }
void ControlBar::refresh() {
    const bool ready = state_ == "ready", recording = state_ == "recording", paused = state_ == "paused";
    const bool handle = handle_ && !ready;
    // The question belongs to a recording that can still be discarded.
    if (!recording && !paused) confirming_ = false;
    const bool asking = confirming_ && !handle;
    const bool stalled = !frameStall_.isEmpty() && !ready && !asking;
    const auto& tokens = Theme::current();
    setPalette(Ui::palette());
    record_->setIcon(Ui::icon("record-dot", tokens.live));
    setProperty("themeScheme", Theme::name(Theme::scheme()));
    dot_->setColor(stalled ? tokens.warning : recording ? tokens.live : paused ? tokens.textMuted : tokens.textSecondary);
    stallBanner_->setText(frameStall_);
    stallBanner_->setVisible(stalled);
    state_label_->setText(recording ? putgd::strings::record::overlays::recording() : paused ? putgd::strings::record::overlays::paused() : ready ? putgd::strings::record::overlays::ready_to_record() : putgd::strings::record::overlays::stopping());
    // Once recording starts these are information, not disabled choices.
    const bool withSound = config_.audio.system && !config_.silent();
    audio_->setEnabled(ready && options_.audioSupported && !config_.silent());
    Ui::setLocked(audio_, !audio_->isEnabled());
    audio_->blockSignals(true);
    audio_->setChecked(audioIntent_);
    audio_->blockSignals(false);
    audio_->setText(config_.silent() ? putgd::strings::record::overlays::system_audio_video_only() : putgd::strings::record::overlays::system_audio());
    audio_->setToolTip(config_.silent() ? putgd::strings::record::overlays::gif_webp_have_no_audio() : ready ? putgd::strings::record::overlays::record_system_audio() : withSound ? putgd::strings::record::overlays::recording_system_audio() : putgd::strings::record::overlays::system_audio_off());
    const bool narrated = config_.audio.microphone && !config_.silent();
    microphone_->setEnabled(ready && options_.microphoneAvailable && !config_.silent());
    // Without one the toggle says so itself; why is in its tooltip.
    microphone_->setText(options_.microphoneAvailable ? putgd::strings::record::overlays::microphone() : putgd::strings::record::overlays::no_microphone());
    Ui::setLocked(microphone_, !microphone_->isEnabled());
    microphone_->blockSignals(true);
    // Without a microphone the box is empty whatever was chosen last time; the choice is kept for when one is there.
    microphone_->setChecked(microphoneIntent_ && options_.microphoneAvailable);
    microphone_->blockSignals(false);
    microphone_->setToolTip(config_.silent() ? putgd::strings::record::overlays::gif_webp_have_no_audio()
        : !options_.microphoneAvailable ? (options_.microphoneUnavailable.isEmpty() ? putgd::strings::record::overlays::no_microphone_available() : options_.microphoneUnavailable)
        : narrated ? putgd::strings::record::overlays::recording_from_microphone_label_the(options_.microphoneLabel)
        : putgd::strings::record::overlays::record_audio_from_microphone_label(options_.microphoneLabel));
    microphone_->setAccessibleDescription(microphone_->toolTip());
    microphone_->setVisible(ready);
    // The meter stays beside the toggle before Record and beside the facts during it.
    meter_->setVisible(narrated && microphoneLost_.isEmpty() && !handle && !asking && state_ != "stopping");
    format_->setEnabled(ready);
    audio_->setVisible(ready);
    format_->setVisible(ready);
    formatAudio_->setText(config_.format == "gif" ? putgd::strings::record::overlays::gif_has_no_audio() : putgd::strings::record::overlays::webp_has_no_audio());
    formatAudio_->setVisible(ready && config_.silent());
    target_->setVisible(ready && !options_.targetLabel.isEmpty());
    choices_->setAccessibleDescription(options_.targetLabel);
    lockedFacts_->setVisible(!ready);
    lockedAudio_->hide();
    lockedFormat_->hide();
    lockedAudio_->setText(!microphoneLost_.isEmpty() ? (withSound ? putgd::strings::record::overlays::system_audio_microphone_disconnected() : putgd::strings::record::overlays::microphone_disconnected())
        : withSound && narrated ? putgd::strings::record::overlays::system_audio_microphone() : narrated ? putgd::strings::record::overlays::with_microphone() : withSound ? putgd::strings::record::overlays::with_system_audio() : putgd::strings::record::overlays::no_audio());
    lockedAudio_->setToolTip(audio_->toolTip());
    lockedAudio_->setAccessibleName(putgd::strings::record::overlays::audio_summary(lockedAudio_->text()));
    lockedFormat_->setText(format_->currentData(FormatBox::PurposeRole).toString());
    lockedFacts_->setToolTip(options_.targetLabel + " · " + lockedAudio_->text() + " · " + format_->currentText());
    QStringList facts;
    for (const auto& fact : {options_.targetLabel, lockedAudio_->text(), lockedFormat_->text()}) if (!fact.isEmpty()) facts.append(fact);
    if (options_.clickHighlights) facts.append(putgd::strings::record::overlays::click_highlights());
    lockedFacts_->setText(facts.join(QStringLiteral(" · ")));
    lockedFacts_->setAccessibleName(lockedFacts_->text());
    lockedFormat_->setAccessibleName(putgd::strings::record::overlays::recording_format_named(lockedFormat_->text()));
    lockedFormat_->setToolTip(putgd::strings::record::overlays::format_change_in_review(format_->currentText()));
    cancel_->setText(ready ? putgd::strings::record::overlays::cancel() : putgd::strings::record::overlays::discard());
    keep_->setText(paused ? putgd::strings::record::overlays::keep_paused() : putgd::strings::record::overlays::keep_recording());
    state_label_->setVisible(!handle);
    time_->setVisible(!handle && !ready);
    choices_->setVisible(!handle && !asking);
    cancel_->setVisible(!handle && !asking);
    record_->setVisible(ready);
    pause_->setVisible(recording && !handle && !asking);
    resume_->setVisible(paused && !asking);
    stop_->setVisible((recording || paused) && !asking);
    for (auto* w : std::initializer_list<QWidget*>{question_, keep_, discard_}) w->setVisible(asking);
    stop_->setEnabled(state_ != "stopping");
    cancel_->setEnabled(state_ != "stopping");
    cancel_->setToolTip(ready ? putgd::strings::record::overlays::cancel_recording() : putgd::strings::record::overlays::discard_recording_action());
    layout()->setContentsMargins(handle ? QMargins(Ui::space(Ui::Space::s), Ui::space(Ui::Space::xs), Ui::space(Ui::Space::s), Ui::space(Ui::Space::xs)) : QMargins(Ui::space(Ui::Space::m), Ui::space(Ui::Space::s), Ui::space(Ui::Space::m), Ui::space(Ui::Space::s)));
    // Measure the current full text before applying any wrapping from a prior state.
    for (auto* label : {target_, lockedFacts_}) {
        label->setWordWrap(false);
        label->setMinimumSize(0, 0);
        label->setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
    }
    arrange(false);
    layout()->invalidate();
    setMinimumSize(0, 0);
    setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
    adjustSize();
    if (!handle && fitWidth_ > 0 && sizeHint().width() > fitWidth_ * 3 / 4) {
        arrange(true);
        const int room = std::max(1, fitWidth_ * 3 / 4 - 2 * Ui::space(Ui::Space::m));
        int other = 0;
        for (auto* widget : std::initializer_list<QWidget*>{audio_, microphone_, meter_, format_, formatAudio_})
            if (!widget->isHidden()) other += widget->sizeHint().width() + Ui::space(Ui::Space::s);
        for (auto* label : {target_, lockedFacts_}) {
            if (label->isHidden()) continue;
            const int natural = label->fontMetrics().horizontalAdvance(label->text()) + Ui::space(Ui::Space::xs);
            const int minimum = label == target_ ? std::min(natural, label->fontMetrics().horizontalAdvance(options_.targetLabel.section(QStringLiteral(" · "), -1)) + Ui::space(Ui::Space::xs)) : 1;
            const int width = std::clamp(room - (label == target_ ? other : 0), minimum, natural);
            label->setWordWrap(true);
            label->setFixedWidth(width);
            label->setMinimumHeight(label->heightForWidth(width));
        }
        layout()->invalidate();
        adjustSize();
    }
    layout()->activate();
    // A window that could be resized fills half of a GNOME screen when it is dropped at its edge (#3343).
    setFixedSize(size());
    reposition();
}
void ControlBar::setState(const QString& state) {
    const qint64 now = wall_.nsecsElapsed() / 1000;
    if (state == "recording") clock_.run(now);
    else clock_.hold(now);
    state_ = state;
    refresh();
    updateTicker();
    updateEscapeWatch();
}
void ControlBar::updateTicker() {
    const bool shown = isVisible() && !handle_ && (state_ == "recording" || state_ == "paused" || state_ == "stopping");
    if (!shown || !timeSource_) { ticker_->stop(); return; }
    // While recording: 60 ticks a second on Wayland, 10 on X11 (#2158). On m74 (Cinnamon X11),
    // Muffin presents the whole screen for every bar update, and a visible ticking bar cost a
    // 60 fps recording about 4 fps at 16 ms and 1.8 fps at 33 ms (SE 0.9, 15 rounds), while
    // 100 ms measured level with a hidden bar. On Plasma Wayland 16 ms cost nothing (59.94 vs
    // 59.95). The time still shows milliseconds. The same platform test as the bar's placement.
    const bool wayland = QGuiApplication::platformName().startsWith("wayland");
    const int interval = state_ == "recording" ? (wayland ? 16 : 100) : 200;
    if (ticker_->isActive() && ticker_->interval() == interval) return;
    ticker_->start(interval);
    tick();
}
void ControlBar::tick() {
    const qint64 now = wall_.nsecsElapsed() / 1000;
    if (const qint64 retained = timeSource_ ? timeSource_() : -1; retained >= 0) clock_.sample(retained, now);
    const QString text = durationTextMs(clock_.shown(now));
    if (time_->text() == text) return;
    const bool longer = time_->text().size() != text.size();
    time_->setText(text);
    if (!longer) return;
    // 100 minutes: the bar's size is fixed and does not follow by itself. The label asks for the room, because
    // adjustSize() holds a bar on a small screen to the least its parts ask for.
    time_->setMinimumWidth(QFontMetrics(time_->font()).horizontalAdvance(text) + 4);
    refresh();
}
qint64 ControlBar::shownUs() { return clock_.shown(wall_.nsecsElapsed() / 1000); }
bool ControlBar::ticking() const { return ticker_->isActive(); }
void ControlBar::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    updateTicker();
    updateEscapeWatch();
}
void ControlBar::hideEvent(QHideEvent* event) {
    QWidget::hideEvent(event);
    endDrag();
    updateTicker();
    updateEscapeWatch();
}
QJsonObject ControlBar::microphoneState() const {
    QJsonObject state{{"requested", microphoneIntent_}, {"effective", config_.audio.microphone}, {"available", options_.microphoneAvailable}};
    if (options_.microphoneAvailable) state["device"] = options_.microphoneLabel;
    else if (!options_.microphoneUnavailable.isEmpty()) state["unavailable"] = options_.microphoneUnavailable;
    if (!microphoneLost_.isEmpty()) state["lost"] = microphoneLost_;
    return state;
}
void ControlBar::setMicrophoneLevel(float level) { if (meter_->isVisible()) static_cast<LevelBar*>(meter_)->setLevel(level); }
float ControlBar::microphoneLevel() const { return static_cast<const LevelBar*>(meter_)->level(); }
void ControlBar::setMicrophone(bool available, const QString& label, const QString& unavailable) {
    if (state_ != "ready") return;
    if (options_.microphoneAvailable == available && options_.microphoneLabel == label && options_.microphoneUnavailable == unavailable) return;
    options_.microphoneAvailable = available;
    options_.microphoneLabel = label;
    options_.microphoneUnavailable = unavailable;
    const bool effective = microphoneIntent_ && available && !config_.silent();
    const bool changed = effective != config_.audio.microphone;
    config_.audio.microphone = effective;
    refresh();
    if (changed) emit configChanged(config_);
}
void ControlBar::chooseAudio(std::optional<bool> system, std::optional<bool> microphone) {
    if (state_ != "ready") return;
    bool changed = false;
    if (system && audioIntent_ != *system) { audioIntent_ = *system; changed = true; }
    if (microphone && microphoneIntent_ != *microphone) { microphoneIntent_ = *microphone; changed = true; }
    if (!changed) return;
    config_.audio.system = audioIntent_ && options_.audioSupported && !config_.silent();
    config_.audio.microphone = microphoneIntent_ && options_.microphoneAvailable && !config_.silent();
    // refresh() draws both boxes from what was asked for.
    refresh();
    emit configChanged(config_);
}
void ControlBar::setMicrophoneLost(const QString& reason) {
    if (microphoneLost_ == reason) return;
    microphoneLost_ = reason;
    lockedFacts_->setToolTip(reason);
    refresh();
}
void ControlBar::setFrameStall(const QString& message) {
    if (frameStall_ == message) return;
    frameStall_ = message;
    refresh();
    if (!frameStall_.isEmpty()) stallBanner_->announce();
}
void ControlBar::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.fillRect(rect(), Theme::current().bg);
}
void ControlBar::setRetained(qint64 us) {
    clock_.finish(us);
    time_->setText(durationTextMs(us));
}
QSize ControlBar::widestSize() {
    const QString state = state_;
    const bool handle = handle_;
    const Placed placed = std::exchange(placed_, Placed::None);
    handle_ = false;
    QSize widest;
    const bool asking = std::exchange(confirming_, false);
    const QString stall = std::exchange(frameStall_, {});
    for (const char* each : {"ready", "recording", "paused", "stopping"}) {
        state_ = QString::fromLatin1(each);
        for (const bool question : {false, true}) { confirming_ = question; refresh(); widest = widest.expandedTo(size()); }
    }
    state_ = state;
    confirming_ = asking;
    frameStall_ = stall;
    handle_ = handle;
    refresh();
    placed_ = placed;
    return widest;
}
bool ControlBar::placeAround(const QRect& root) {
    recorded_ = fromRootSpan(root);
    if (const auto screens = screenRects(); !screens.isEmpty()) fitTo(screens.value(std::max(0, homeScreen(recorded_, screens))));
    outside_ = placeBar(widestSize(), recorded_, screenRects()).outside;
    placed_ = Placed::Root;
    dragged_ = false;
    reposition();
    return outside_;
}
bool ControlBar::placeOnLayer(const QRect& logical) {
    recorded_ = logical;
    if (const auto screens = screenRects(); !screens.isEmpty()) fitTo(screens.value(std::max(0, homeScreen(recorded_, screens))));
    outside_ = placeBar(widestSize(), recorded_, screenRects()).outside;
#ifdef PUTGD_RECORD_LAYER_SHELL
    placed_ = Placed::Layer;
#else
    placed_ = Placed::Root;
#endif
    dragged_ = false;
    reposition();
    return outside_;
}
void ControlBar::reposition() {
    if (placed_ == Placed::None) return;
    // The bar changed its size under the pointer, which no longer holds it where it did.
    if (dragging_ && placed_ == Placed::Layer && size() != spot_.size()) endDrag();
    const QList<QRect> screens = screenRects();
    if (dragged_ && screen_ >= 0 && screen_ < screens.size()) {
        // Keep the user's spot, anchored by its right edge, on the same screen.
        const QRect kept = clampToScreen(QRect(QPoint(spot_.right() + 1 - width(), spot_.top()), size()), screens[screen_]);
        if (!outside_ || !kept.intersects(recorded_)) { apply(kept, screen_); return; }
        dragged_ = false;
    }
    // A bar that had to sit inside stays in the corner even when its handle
    // would fit outside, so what prepare reported stays true.
    const BarSpot spot = placeBar(size(), recorded_, screens, outside_);
    apply(spot.rect, spot.screen);
}
void ControlBar::apply(const QRect& logical, int screen) {
    spot_ = logical;
    screen_ = screen;
#ifdef PUTGD_RECORD_LAYER_SHELL
    if (placed_ == Placed::Layer) {
        const auto screens = QGuiApplication::screens();
        // A layer surface stays on the output it was created for.
        if (layerScreen_ >= 0 && layerScreen_ < screens.size() && screen != layerScreen_) {
            screen_ = layerScreen_;
            spot_ = clampToScreen(logical, screens[layerScreen_]->geometry());
        }
        if (screen_ < 0 || screen_ >= screens.size()) return;
        layerScreen_ = screen_;
        toLayer(this, screens[screen_], spot_, true);
        return;
    }
#endif
    setGeometry(spot_);
}
void ControlBar::mousePressEvent(QMouseEvent* e) {
    // X11 bars bypass the window manager, so the bar moves itself.
    if (e->button() == Qt::LeftButton && placed_ == Placed::Root && surfaceMode() == SurfaceMode::X11) {
        dragging_ = true;
        dragOffset_ = e->globalPosition().toPoint() - spot_.topLeft();
        e->accept();
        return;
    }
    if (e->button() == Qt::LeftButton && placed_ == Placed::Layer) {
        dragging_ = true;
        dragOffset_ = e->position().toPoint();
        moveFrames_ = 0;
        late_.reset();
        windowHandle()->installEventFilter(this);
        e->accept();
        return;
    }
    // An ordinary window: the desktop moves it. That is every bar on GNOME, whose extension keeps it where it is
    // dropped, and the bar of a window recording on Plasma and Budgie.
    if (e->button() == Qt::LeftButton && placed_ == Placed::None && surfaceMode() != SurfaceMode::X11 && windowHandle() && windowHandle()->startSystemMove()) {
        e->accept();
        return;
    }
    QWidget::mousePressEvent(e);
}
// A layer surface learns where the pointer is only from its own corner. What it
// hears between asking for a new place and being drawn there is still measured
// from the old one, and following that makes the bar shake (see eventFilter).
// Only the last of those is kept, for a pointer that then rests or lets go.
void ControlBar::dragLayer(const QPoint& local) {
    const auto screens = QGuiApplication::screens();
    if (moveFrames_ > 0) {
        // Once the bar is at its new place, the pointer's own jumps back by as much as the bar went.
        const QPoint heard = late_.value_or(lastLocal_);
        if ((local + lastStep_ - heard).manhattanLength() < (local - heard).manhattanLength()) lateFromNew_ = true;
        late_ = local;
        return;
    }
    late_.reset();
    rest_.stop();
    if (local == dragOffset_ || screen_ < 0 || screen_ >= screens.size()) return;
    const QPoint before = spot_.topLeft();
    const QRect rect = clampToScreen(spot_.translated(local - dragOffset_), screens[screen_]->geometry());
    // A bar that stays out of the clip cannot be dragged into it.
    if (rect == spot_ || (outside_ && rect.intersects(recorded_))) return;
    dragged_ = true;
    apply(rect, screen_);
    lastStep_ = spot_.topLeft() - before;
    lastLocal_ = local;
    lateFromNew_ = false;
    // One frame carries the new place, the next begins once that one is on the screen.
    moveFrames_ = 2;
    windowHandle()->requestUpdate();
}
// The pointer rests, or let go, right after a move: go the rest of the way. The place it was last heard at counts
// from the bar's old corner, or already from the new one; when that wasn't seen, the shorter way is the right one.
void ControlBar::finishDragStep() {
    if (!late_) return;
    const QPoint fromNew = *late_, fromOld = *late_ - lastStep_;
    moveFrames_ = 0;
    dragLayer(!lateFromNew_ && (fromOld - dragOffset_).manhattanLength() < (fromNew - dragOffset_).manhattanLength() ? fromOld : fromNew);
}
void ControlBar::endDrag() {
    dragging_ = false;
    moveFrames_ = 0;
    late_.reset();
    rest_.stop();
}
void ControlBar::mouseMoveEvent(QMouseEvent* e) {
    // A release that went to someone else, as when the desktop's overview opened, ends the drag too.
    if (dragging_ && !(e->buttons() & Qt::LeftButton)) endDrag();
    if (!dragging_) { QWidget::mouseMoveEvent(e); return; }
    if (placed_ == Placed::Layer) { dragLayer(e->position().toPoint()); return; }
    const QPoint global = e->globalPosition().toPoint();
    const QList<QRect> screens = screenRects();
    int screen = -1;
    for (int i = 0; i < screens.size(); ++i) if (screens[i].contains(global)) screen = i;
    if (screen < 0) return;
    const QRect rect = clampToScreen(QRect(global - dragOffset_, size()), screens[screen]);
    // A bar that stays out of the clip cannot be dragged into it.
    if (outside_ && rect.intersects(recorded_)) return;
    dragged_ = true;
    apply(rect, screen);
}
void ControlBar::mouseReleaseEvent(QMouseEvent* e) {
    if (dragging_ && e->button() == Qt::LeftButton) {
        if (placed_ == Placed::Layer) finishDragStep();
        endDrag();
        return;
    }
    QWidget::mouseReleaseEvent(e);
}
void ControlBar::keyPressEvent(QKeyEvent* e) {
    // Escape is the safe answer to the discard question; before Record it cancels.
    if (e->key() == Qt::Key_Escape) { escapePressed(e->timestamp()); return; }
    QWidget::keyPressEvent(e);
}
void ControlBar::escapePressed(quint64 time) {
    if (time && time == escapeTime_) return;
    escapeTime_ = time;
    if (confirming_) keepRecording();
    else if (state_ == "ready") emit cancelRequested();
}
bool ControlBar::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::UpdateRequest && watched == windowHandle() && moveFrames_ > 0) {
        if (--moveFrames_ == 0) {
            if (dragging_) rest_.start();
            return true;  // it only told that the move is on the screen; there is nothing new to draw
        }
        QMetaObject::invokeMethod(this, [this] { if (windowHandle()) windowHandle()->requestUpdate(); }, Qt::QueuedConnection);
    }
    // Esc that closes the open format list is the list's, also when the watch reports it afterwards.
    if (event->type() == QEvent::KeyPress && QApplication::activePopupWidget()) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Escape) escapeTime_ = key->timestamp();
    }
    return QWidget::eventFilter(watched, event);
}
void ControlBar::updateEscapeWatch() {
    const bool wanted = isVisible() && (state_ == "ready" || confirming_) && QGuiApplication::platformName() == "xcb";
    if (wanted == watchingEscape_) return;
    watchingEscape_ = wanted;
    if (!wanted) {
        escape_.stop();
        qApp->removeEventFilter(this);
        return;
    }
    qApp->installEventFilter(this);
    escape_.start([this](quint32 time) {
        if (QApplication::activePopupWidget()) { escapeTime_ = time; return; }
        // Answered from the event loop: the answer can stop the watch that is calling.
        QMetaObject::invokeMethod(this, [this, time] { if (watchingEscape_) escapePressed(time); }, Qt::QueuedConnection);
    });
}
}
