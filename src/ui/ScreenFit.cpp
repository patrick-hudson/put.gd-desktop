#include "ScreenFit.h"
#include "Ui.h"

#include <QElapsedTimer>
#include <QEvent>
#include <QGuiApplication>
#include <QPointer>
#include <QScreen>
#include <QTimer>
#include <QWidget>
#include <QWindow>
#include <algorithm>

namespace putgd::Ui {
namespace {
QSize& roomOverride() { static QSize room; return room; }
// Space beside and under the window: a desktop's title bar, or a panel Qt can't see on Wayland.
constexpr QSize spare{24, 48};
QScreen* screenOf(const QWidget* window) { return window->screen() ? window->screen() : QGuiApplication::primaryScreen(); }
// The free area of the window's screen; null without a screen.
QRect freeArea(const QWidget* window)
{
    if (!roomOverride().isEmpty()) return {{}, roomOverride() + spare};
    const auto* display = screenOf(window);
    return display ? display->availableGeometry() : QRect();
}
bool onX11() { return QGuiApplication::platformName() == QLatin1String("xcb"); }

class ScreenFit final : public QObject {
public:
    explicit ScreenFit(QWidget* window) : QObject(window), window_(window) {
        window->installEventFilter(this);
        answer_.setSingleShot(true);
        answer_.setInterval(500);
        connect(&answer_, &QTimer::timeout, this, [this] { refit(); });
    }
    bool eventFilter(QObject*, QEvent* event) override {
        // The show itself, before the window is on screen; a spontaneous one is a restore from minimized.
        if (event->type() != QEvent::Show || event->spontaneous()) return false;
        if (auto* handle = window_->windowHandle(); handle != handle_) {
            handle_ = handle;
            if (handle) connect(handle, &QWindow::screenChanged, this, [this] { fit(opened_.elapsed() < opening); });
        }
        opened_.start();
        fit(true);
        return false;
    }
private:
    // The desktop places the window after the show, which may be on another screen than Qt expected. Later moves
    // are the person's, so the window keeps its size then.
    static constexpr int opening = 1000;
    // CUT is what the last fit left; anything else is a size the window or the person chose since.
    static void remember(QSize now, QSize cut, QSize& wanted) { if (now != cut) wanted = now; }
    void fit(bool resize) {
        if (roomOverride().isEmpty() && !onX11() && !QGuiApplication::platformName().startsWith(QLatin1String("wayland"))) return;
        watch(screenOf(window_));
        const auto area = freeArea(window_);
        if (area.isEmpty()) return; // between screens: the next change has one
        const auto room = screenRoom(window_), now = window_->size();
        remember(window_->minimumSize(), cutMinimum_, minimum_);
        // A move to a larger screen never makes the window grow under the pointer.
        cutMinimum_ = minimum_.boundedTo(resize ? room : room.boundedTo(now));
        window_->setMinimumSize(cutMinimum_);
        // Moved to another screen: it is fitted again wherever it is shown next, also back on the first one.
        if (!resize && area != fitted_) fitted_ = {};
        // Shown again on the same screen (after a capture, say), it stays as the person left it.
        if (!resize || area == fitted_ || filled()) return;
        fitted_ = area;
        remember(now, cutSize_, size_);
        cutSize_ = size_.boundedTo(room);
        window_->resize(cutSize_);
        // A restored position can be past the edges of this screen (Wayland places windows itself).
        if (!onX11() || !window_->testAttribute(Qt::WA_Moved)) return;
        const int titleBar = WindowHeader::customFrame() ? 0 : spare.height();
        window_->move(std::clamp(window_->x(), area.left(), std::max(area.left(), area.right() + 1 - window_->width())),
                      std::clamp(window_->y(), area.top(), std::max(area.top(), area.bottom() + 1 - titleBar - window_->height())));
    }
    // The screen itself can get smaller or larger under an open window: another scaling or resolution (#3444).
    // A panel that comes or goes, or a screen that only changes its place, doesn't resize the window.
    void watch(QScreen* screen) {
        if (screen == screen_) return;
        disconnect(resized_);
        screen_ = screen;
        if (!screen) return;
        resized_ = connect(screen, &QScreen::geometryChanged, this, [this, size = screen->size()](const QRect& now) mutable {
            if (now.size() == size) return;
            size = now.size();
            if (!window_->isVisible()) return;
            if (!answer_.isActive() && !filled()) remember(window_->size(), cutSize_, size_);
            refit();
            answer_.start();
        });
    }
    // Fits the window to its own size again, not to the one it has now: that can be the desktop's answer to the new
    // screen. KWin cuts the window with the smallest size it knew, and on X11 the panels' room follows a moment later.
    void refit() {
        if (!window_->isVisible()) return;
        if (!filled()) {
            cutSize_ = window_->size();
            if (size_.isEmpty()) size_ = cutSize_; // only ever maximized until now
        }
        fitted_ = {};
        fit(true);
    }
    bool filled() const { return window_->windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen); }
    QWidget* window_;
    QPointer<QScreen> screen_;
    QMetaObject::Connection resized_;
    QTimer answer_; // runs while a new size of the window is the desktop's answer to the new screen
    QElapsedTimer opened_;
    QPointer<QWindow> handle_;
    QRect fitted_; // the free area of the last fit
    QSize size_, cutSize_, minimum_, cutMinimum_;
};
}

QSize screenRoom(const QWidget* window)
{
    const auto area = freeArea(window);
    return area.isEmpty() ? QSize(1342, 720) : area.size() - spare;
}
void fitToScreen(QWidget* window) { new ScreenFit(window); }
void setScreenRoomOverride(QSize room) { roomOverride() = room; }
}
