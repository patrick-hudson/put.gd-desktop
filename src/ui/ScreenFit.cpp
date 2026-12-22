#include "ScreenFit.h"

#include <QElapsedTimer>
#include <QEvent>
#include <QGuiApplication>
#include <QPointer>
#include <QScreen>
#include <QWidget>
#include <QWindow>
#include <algorithm>

namespace putgd::Ui {
namespace {
QSize& roomOverride() { static QSize room; return room; }
bool onX11() { return QGuiApplication::platformName() == QLatin1String("xcb"); }

class ScreenFit final : public QObject {
public:
    explicit ScreenFit(QWidget* window) : QObject(window), window_(window) { window->installEventFilter(this); }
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
        const auto room = screenRoom(window_), now = window_->size();
        remember(window_->minimumSize(), cutMinimum_, minimum_);
        // A move to a larger screen never makes the window grow under the pointer.
        cutMinimum_ = minimum_.boundedTo(resize ? room : room.boundedTo(now));
        window_->setMinimumSize(cutMinimum_);
        // Shown again on the same screen (after a capture, say), it stays as the person left it.
        if (!resize || room == fitted_ || window_->windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen)) return;
        fitted_ = room;
        remember(now, cutSize_, size_);
        cutSize_ = size_.boundedTo(room);
        window_->resize(cutSize_);
        // A restored position can be past the edges of this screen (Wayland places windows itself).
        if (!onX11() || !window_->testAttribute(Qt::WA_Moved)) return;
        const auto area = window_->screen()->availableGeometry();
        window_->move(std::clamp(window_->x(), area.left(), std::max(area.left(), area.right() + 1 - window_->width())),
                      std::clamp(window_->y(), area.top(), std::max(area.top(), area.bottom() + 1 - window_->height())));
    }
    QWidget* window_;
    QElapsedTimer opened_;
    QPointer<QWindow> handle_;
    QSize fitted_, size_, cutSize_, minimum_, cutMinimum_;
};
}

QSize screenRoom(const QWidget* window)
{
    if (!roomOverride().isEmpty()) return roomOverride();
    const auto* display = window->screen() ? window->screen() : QGuiApplication::primaryScreen();
    return display ? display->availableGeometry().size() - QSize(24, 48) : QSize(1342, 720);
}
void fitToScreen(QWidget* window) { new ScreenFit(window); }
void setScreenRoomOverride(QSize room) { roomOverride() = room; }
}
