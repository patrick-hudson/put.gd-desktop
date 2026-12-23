#include "ScrollBar.h"
#include "core/StringsList.h"
#include "BarPlacement.h"
#include "Overlays.h"
#include "ui/Fonts.h"
#include "ui/Theme.h"
#include "ui/Ui.h"
#include <QApplication>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QTimer>
#include <utility>
#include "putgd/strings/record.h"

namespace putgd::record {
namespace {
const QStringList allStates{"ready", "waiting", "following", "lost", "scrollingToTop", "autoScrolling", "paused", "resuming", "finishing"};
const QStringList allPauses{"pointer", "pointer_unavailable", "scrolled", "no_movement", "lost"};
constexpr int pauseSignMs = 1000;
bool drivingState(const QString& state) { return state == "autoScrolling" || state == "scrollingToTop"; }
}
ScrollBar::ScrollBar(QWidget* parent) : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::X11BypassWindowManagerHint | Qt::WindowDoesNotAcceptFocus) {
    setObjectName("putgd-scroll-bar");
    setWindowTitle(controlBarTitle());
    setAttribute(Qt::WA_ShowWithoutActivating);
    Fonts::load();
    if (auto* app = qobject_cast<QApplication*>(QCoreApplication::instance())) Ui::apply(*app);
    connect(&Theme::Notifier::instance(), &Theme::Notifier::changed, this, [this] { refresh(); update(); });
    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(Ui::space(Ui::Space::m), Ui::space(Ui::Space::s), Ui::space(Ui::Space::m), Ui::space(Ui::Space::s));
    row->setSpacing(Ui::space(Ui::Space::s));
    dot_ = new Ui::Dot(this);
    dot_->setFixedSize(Ui::scaled(12), Ui::scaled(12));
    // The state is written, not only coloured.
    label_ = new QLabel(this);
    label_->setObjectName("state");
    Ui::role(label_, "strong");
    height_ = new QLabel(this);
    height_->setObjectName("height");
    Ui::setMono(height_, Ui::Type::body);
    // What to do next, in words, for as long as the capture runs.
    hint_ = new QLabel(this);
    hint_->setObjectName("hint");
    Ui::role(hint_, "secondary");
    autoScroll_ = new QPushButton(putgd::strings::record::scroll_bar::scroll(), this);
    autoScroll_->setObjectName("autoScroll");
    autoScroll_->setCheckable(true);
    autoScroll_->setIcon(Ui::icon("scroll"));
    autoScroll_->setToolTip(putgd::strings::record::scroll_bar::scroll_automatically_move_the_mouse());
    Ui::role(autoScroll_, "secondary");
    done_ = new QPushButton(putgd::strings::record::scroll_bar::done(), this);
    done_->setObjectName("done");
    done_->setToolTip(putgd::strings::record::scroll_bar::finish_capture());
    Ui::role(done_, "primary");
    cancel_ = new QPushButton(putgd::strings::record::scroll_bar::cancel(), this);
    cancel_->setObjectName("cancel");
    cancel_->setToolTip(putgd::strings::record::scroll_bar::discard_capture());
    Ui::role(cancel_, "quiet");
    auto* text = new QVBoxLayout;
    text->setContentsMargins(0, 0, 0, 0);
    text->setSpacing(0);
    auto* first = new QHBoxLayout;
    first->setContentsMargins(0, 0, 0, 0);
    first->setSpacing(Ui::space(Ui::Space::s));
    first->addWidget(label_);
    first->addWidget(height_);
    first->addStretch(1);
    text->addLayout(first);
    text->addWidget(hint_);
    row->addWidget(dot_);
    row->addLayout(text);
    row->addStretch(1);
    row->addWidget(autoScroll_);
    row->addWidget(done_);
    row->addWidget(cancel_);
    // The toggle is the session's to set: a click asks, the session answers.
    connect(autoScroll_, &QPushButton::clicked, this, [this](bool on) { dropPauseSign(); autoScroll_->setChecked(auto_); emit autoScrollRequested(on); });
    autoScroll_->installEventFilter(this);
    pauseSignTime_ = new QTimer(this);
    pauseSignTime_->setObjectName("pauseSign");
    pauseSignTime_->setSingleShot(true);
    pauseSignTime_->setInterval(pauseSignMs);
    connect(pauseSignTime_, &QTimer::timeout, this, [this] { if (!onPauseSign_) dropPauseSign(); });
    connect(done_, &QPushButton::clicked, this, &ScrollBar::doneRequested);
    connect(cancel_, &QPushButton::clicked, this, &ScrollBar::cancelRequested);
    fitSize();
    refresh();
}
QString ScrollBar::heightText(int rows) { return putgd::strings::record::scroll_bar::height_px(std::max(0, rows)); }
bool ScrollBar::autoScrollAvailable(const QString& state, bool autoOn) {
    if (state == "finishing" || state == "ready" || state == "resuming") return false;
    return state != "lost" || autoOn;
}
QStringList ScrollBar::words(const QString& state, const QString& pausedBy, const QString& finishKey, bool lostToVideo) {
    // finishKey: the keys that finish the capture, one per line (X11: Esc,
    // then the bound `scroll` hotkey where there is one).
    const QStringList keys = finishKey.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    const QString finish = keys.isEmpty()      ? putgd::strings::record::scroll_bar::select_done_to_finish()
                           : keys.size() == 1 ? putgd::strings::record::scroll_bar::select_done_or_press_key(keys[0])
                                              : putgd::strings::record::scroll_bar::select_done_or_press_keys(putgd::strings::list(keys, putgd::strings::Conjunction::Or));
    if (state == "waiting") return {putgd::strings::record::scroll_bar::scroll_the_page(), finish};
    if (state == "following") return {putgd::strings::record::scroll_bar::following(), finish};
    if (state == "lost" && lostToVideo) return {putgd::strings::record::scroll_bar::a_video_fills_the_screen(), putgd::strings::record::scroll_bar::start_again_below_it()};
    // Auto-scroll gave up: it went back five times and did not find the page
    // (a page that lays itself out anew under the viewport).
    if (state == "lost" && pausedBy == "lost") return {putgd::strings::record::scroll_bar::scroll_lost_the_page(), putgd::strings::record::scroll_bar::scroll_back_a_little()};
    if (state == "lost") return {putgd::strings::record::scroll_bar::lost_the_page(), putgd::strings::record::scroll_bar::scroll_back_a_little()};
    if (state == "scrollingToTop") return {putgd::strings::record::scroll_bar::scrolling_to_the_top(), putgd::strings::record::scroll_bar::move_the_mouse_to_pause()};
    if (state == "autoScrolling") return {putgd::strings::record::scroll_bar::scrolling(), putgd::strings::record::scroll_bar::move_the_mouse_to_pause()};
    if (state == "paused") {
        if (pausedBy == "pointer_unavailable") return {putgd::strings::record::scroll_bar::cannot_check_pointer(), putgd::strings::record::scroll_bar::scroll_the_page_yourself()};
        if (pausedBy == "no_movement") return {putgd::strings::record::scroll_bar::nothing_scrolled_here(), putgd::strings::record::scroll_bar::scroll_the_page_yourself()};
        if (pausedBy == "lost") return {putgd::strings::record::scroll_bar::found_the_page_again(), putgd::strings::record::scroll_bar::scroll_select_scroll()};
        if (pausedBy == "scrolled") return {putgd::strings::record::scroll_bar::paused_scrolled(), putgd::strings::record::scroll_bar::scroll_select_scroll()};
        return {putgd::strings::record::scroll_bar::paused_mouse_moved(), putgd::strings::record::scroll_bar::scroll_select_scroll()};
    }
    if (state == "resuming") return {putgd::strings::record::scroll_bar::scroll_in_a_moment(), putgd::strings::record::scroll_bar::let_go_of_the_mouse()};
    if (state == "finishing") return {putgd::strings::record::scroll_bar::saving(), QString()};
    return {putgd::strings::record::scroll_bar::ready(), QString()};
}
// One size for every state, so the bar never moves once it is placed and its
// buttons stay where the user is reaching for them: sized for the longest texts.
void ScrollBar::fitSize() {
    const QFontMetrics text1(label_->font()), text2(hint_->font()), mono(height_->font());
    int widest = 0, widestHint = 0;
    const auto fit = [&](const QStringList& w) {
        widest = std::max(widest, text1.horizontalAdvance(w[0]));
        widestHint = std::max(widestHint, text2.horizontalAdvance(w[1]));
    };
    for (const QString& state : allStates)
        for (const QString& by : allPauses) fit(words(state, by, finishKey_));
    fit(words(QStringLiteral("lost"), {}, finishKey_, true));
    label_->setMinimumWidth(widest + 4);
    hint_->setMinimumWidth(widestHint + 4);
    height_->setMinimumWidth(mono.horizontalAdvance(heightText(88888)) + 4);
    setMinimumSize(0, 0);
    setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
    hint_->setText(words("following", {}, finishKey_)[1]);
    adjustSize();
    setFixedSize(sizeHint());
}
void ScrollBar::setFinishKey(const QString& key) {
    if (finishKey_ == key) return;
    finishKey_ = key;
    fitSize();
    refresh();
}
void ScrollBar::setState(const QString& state, const QString& by) {
    const QString keep = state == "paused" || state == "resuming" ? (by.isEmpty() ? pausedBy_ : by) : state == "lost" ? by : QString();
    if (state_ == state && pausedBy_ == keep) return;
    state_ = state;
    pausedBy_ = keep;
    refresh();
}
void ScrollBar::setPaused(const QString& by) {
    if (state_ == "paused" && pausedBy_ == by) return;
    if (by == "pointer" && !auto_ && !pauseSign_ && drivingState(state_)) {
        pauseSign_ = true;
        onPauseSign_ = autoScroll_->underMouse();  // quicker than the pause it caused
        pauseSignTime_->start();
    }
    state_ = QStringLiteral("paused");
    pausedBy_ = by;
    refresh();
}
void ScrollBar::setLostToVideo(bool video) {
    if (lostToVideo_ == video) return;
    lostToVideo_ = video;
    refresh();
}
void ScrollBar::setHeight(int rows) {
    if (rows_ == rows) return;
    rows_ = rows;
    refresh();
}
void ScrollBar::setAutoScroll(bool on) {
    if (auto_ == on) return;
    auto_ = on;
    if (on) dropPauseSign();
    refresh();
}
void ScrollBar::setPicture(bool picture) {
    if (picture_ == picture) return;
    picture_ = picture;
    refresh();
}
void ScrollBar::refresh() {
    const auto& tokens = Theme::current();
    const auto w = words(state_, pausedBy_, finishKey_, lostToVideo_);
    const bool finishing = state_ == "finishing", ready = state_ == "ready";
    const bool driving = drivingState(state_);
    // The sign belongs to the pause by the mouse: another reason, or a page
    // lost or followed since, ends it.
    if (!driving && !(state_ == "paused" && pausedBy_ == "pointer")) {
        pauseSignTime_->stop();
        pauseSign_ = onPauseSign_ = false;
    }
    label_->setText(w[0]);
    hint_->setText(w[1]);
    const QString height = ready || state_ == "scrollingToTop" ? QString() : heightText(rows_);
    height_->setText(height);
    // The name replaces the text for a screen reader, so it has the number too (#2998).
    height_->setAccessibleName(height.isEmpty() ? QString() : putgd::strings::record::scroll_bar::height_so_far(height));
    const QColor dot = driving ? tokens.live : state_ == "lost" ? tokens.warning : ready || finishing ? tokens.textSecondary : tokens.accent;
    dot_->setColor(dot);
    // On, it shows the pause glyph: a checked secondary button differs too little in the dark theme.
    const bool on = auto_ || state_ == "resuming" || pauseSign_;
    autoScroll_->setChecked(on);
    autoScroll_->setIcon(Ui::icon(on ? "pause" : "scroll"));
    const bool available = autoScrollAvailable(state_, auto_);
    autoScroll_->setToolTip(on                                ? putgd::strings::record::scroll_bar::pause_scroll()
                            : state_ == "lost" && !available ? putgd::strings::record::scroll_bar::not_available_while_the_page_is_lost()
                                                              : putgd::strings::record::scroll_bar::scroll_automatically_move_the_mouse());
    autoScroll_->setEnabled(available);
    done_->setEnabled(picture_ && !finishing && !ready);
    cancel_->setEnabled(!finishing);
}
void ScrollBar::dropPauseSign() {
    pauseSignTime_->stop();
    onPauseSign_ = false;
    if (!std::exchange(pauseSign_, false)) return;
    refresh();
}
// The capture rests its own pointer over the bar's words, never on a button
// (ScrollCapture::placeRest), and moves it nowhere while paused: a pointer
// that comes to this button after the pause is the user's.
bool ScrollBar::eventFilter(QObject* object, QEvent* e) {
    if (object == autoScroll_ && pauseSign_) {
        if (e->type() == QEvent::Enter) onPauseSign_ = true;
        else if (e->type() == QEvent::Leave && onPauseSign_) dropPauseSign();
    }
    return QWidget::eventFilter(object, e);
}
void ScrollBar::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.fillRect(rect(), Theme::current().bg);
}
QRect ScrollBar::placedRect() const { return placed_.isEmpty() ? geometry() : placed_; }
bool ScrollBar::place(const QRect& captured) {
    const auto mode = surfaceMode();
    // The Shell places it (the resident asks the extension), or nobody can.
    if (mode == SurfaceMode::Compositor) { outside_ = false; placed_ = {}; return false; }
    const QRect area = mode == SurfaceMode::X11 ? barLogicalRect(captured) : captured;
    const QList<QRect> screens = barScreens();
    // On X11 the window manager draws a soft shadow around the bar, and at
    // 10 px it reached the rectangle: the last five rows of Cinnamon captures
    // were up to 3 levels darker under the bar's columns (acceptance of
    // 2026-11-12). Further away, the shadow stays outside the rectangle.
    // Beside the rectangle on its own screen first, on every side, so that the
    // pointer's way from its rest on the bar to the page stays short (#1514).
    const BarSpot spot = placeBar(size(), area, screens, true, mode == SurfaceMode::X11 ? 32 : 10, true);
    outside_ = spot.outside && spot.screen >= 0;
    if (!outside_) { placed_ = {}; return false; }
    placed_ = spot.rect;
    const auto native = QGuiApplication::screens();
    if (mode == SurfaceMode::LayerShell && spot.screen < native.size()) barToLayer(this, native[spot.screen], spot.rect, false);
    else setGeometry(spot.rect);
    return true;
}
// No room outside (#1519): the bottom-right corner inside, 10 px from the
// edges, as the GNOME Shell places it. The session keeps its rows out of the
// image.
bool ScrollBar::placeInside(const QRect& captured) {
    const auto mode = surfaceMode();
    outside_ = false;
    placed_ = {};
    if (mode == SurfaceMode::Compositor) return false;
    QRect area = mode == SurfaceMode::X11 ? barLogicalRect(captured) : captured;
    const int gap = 10;
    // Within the screen's available area: a panel or a dock over the
    // rectangle's corner takes the clicks meant for the bar (Cinnamon's panel
    // took Done's and Cancel's, #1515's acceptance). The Shell does the same
    // on GNOME (its work area).
    for (QScreen* screen : QGuiApplication::screens())
        if (screen->geometry().contains(area.center())) {
            const QRect usable = area.intersected(screen->availableGeometry());
            if (usable.width() >= width() + 2 * gap && usable.height() >= height() + 2 * gap) area = usable;
        }
    if (area.width() < width() + 2 * gap || area.height() < height() + 2 * gap) return false;
    const QRect spot(area.right() + 1 - gap - width(), area.bottom() + 1 - gap - height(), width(), height());
    placed_ = spot;
    QScreen* on = nullptr;
    for (QScreen* screen : QGuiApplication::screens()) if (screen->geometry().contains(spot.center())) on = screen;
    if (mode == SurfaceMode::LayerShell && on) barToLayer(this, on, spot, false);
    else setGeometry(spot);
    return true;
}
}
