#include "PopupBlank.h"
#include <QApplication>
#include <QDeadlineTimer>
#include <QEvent>
#include <QEventLoop>
#include <QMenu>
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <QWindow>

namespace putgd {
namespace {
// While its empty frame is on the way nothing of the popup is drawn; only a frame the compositor has shown counts.
constexpr char state[] = "putgdEmptied";
enum State { Drawn, Emptying, Emptied };
State stateOf(const QWidget* popup) { return State(popup->property(state).toInt()); }
// A frame takes 17 ms at 60 Hz. A compositor slower than this gets the longer wait instead.
constexpr int frameWaitMs = 100;
int& forcedChoice() { static int forced = 0; return forced; }
bool isTooltip(const QWidget* widget) { return widget->windowType() == Qt::ToolTip; }
struct FrameWatch final : QObject {
    explicit FrameWatch(QEventLoop& loop) : loop(loop) {}
    bool eventFilter(QObject*, QEvent* event) override {
        if (event->type() == QEvent::UpdateRequest) { shown = true; loop.quit(); }
        return false;
    }
    QEventLoop& loop;
    bool shown = false;
};
}
PopupBlank::PopupBlank(QElapsedTimer& fading) : fading_(fading) { qApp->installEventFilter(this); }
void PopupBlank::setOverride(int forced) { forcedChoice() = forced; }
bool PopupBlank::wanted() {
    if (forcedChoice()) return forcedChoice() > 0;
    static const bool plasma = QGuiApplication::platformName().startsWith(QLatin1String("wayland"))
        && qEnvironmentVariable("XDG_CURRENT_DESKTOP").split(':').contains(QLatin1String("KDE"), Qt::CaseInsensitive);
    return plasma;
}
bool PopupBlank::eventFilter(QObject* object, QEvent* event) {
    const auto type = event->type();
    if (type != QEvent::Polish && type != QEvent::Paint && type != QEvent::Close && type != QEvent::Show && type != QEvent::Hide) return false;
    if (!object->isWidgetType()) return false;
    auto* widget = static_cast<QWidget*>(object);
    // Whatever sits in an emptied menu stays undrawn with it.
    if (type == QEvent::Paint) return wanted() && stateOf(widget->window()) != Drawn;
    if (type == QEvent::Hide) {
        if ((widget->windowType() == Qt::Popup || (wanted() && isTooltip(widget))) && stateOf(widget) != Emptied) fading_.start();
        return false;
    }
    if (!wanted() || (!qobject_cast<QMenu*>(widget) && !widget->inherits("QTipLabel"))) return false;
    // Only a window made with an alpha channel can be drawn empty. Until then it keeps its own background, corners included.
    if (type == QEvent::Polish) { widget->setAttribute(Qt::WA_TranslucentBackground); widget->setAutoFillBackground(true); }
    else if (type == QEvent::Show) { widget->setProperty(state, Drawn); widget->setAutoFillBackground(true); }
    // A spontaneous close comes from the compositor, which is fading the popup already. One popup at a time: timers run while it waits.
    else if (type == QEvent::Close && !event->spontaneous() && !emptying_ && widget->isVisible() && stateOf(widget) == Drawn) {
        const QPointer<QWidget> guard(widget);
        emptying_ = true;
        const bool shown = empty(widget);
        emptying_ = false;
        if (!guard) return true;
        widget->setProperty(state, shown && widget->isVisible() ? Emptied : Drawn);
        if (!shown) widget->setAutoFillBackground(true);
    }
    return false;
}
bool PopupBlank::empty(QWidget* popup) {
    const QPointer<QWindow> window = popup->windowHandle();
    if (!window || !window->isExposed() || !window->requestedFormat().hasAlpha() || popup->paintingActive() || !popup->updatesEnabled()) return false;
    const QPointer<QWidget> guard(popup);
    popup->setProperty(state, Emptying);
    popup->setAutoFillBackground(false);
    // Qt Wayland holds requestUpdate() back until the compositor has shown the frame just
    // drawn, as the capture countdown relies on too. The first answer can still be for a frame
    // from before, so the second one counts. Input and the resident's messages wait meanwhile.
    const QDeadlineTimer deadline(frameWaitMs);
    for (int frame = 0; frame < 2; ++frame) {
        if (!guard || !window || !popup->isVisible()) return false;
        QEventLoop loop;
        FrameWatch watch(loop);
        window->installEventFilter(&watch);
        popup->repaint();
        window->requestUpdate();
        QTimer::singleShot(int(deadline.remainingTime()), &loop, &QEventLoop::quit);
        loop.exec(QEventLoop::ExcludeUserInputEvents | QEventLoop::ExcludeSocketNotifiers);
        if (!watch.shown) return false;
    }
    return true;
}
}
