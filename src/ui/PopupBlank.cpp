#include "PopupBlank.h"
#include <QApplication>
#include <QEvent>
#include <QEventLoop>
#include <QMenu>
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <QWindow>

namespace putgd {
namespace {
constexpr char emptied[] = "putgdEmptied";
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
    if (type == QEvent::Paint) return widget->window()->property(emptied).toBool();
    if (type == QEvent::Hide) {
        if ((widget->windowType() == Qt::Popup || (wanted() && isTooltip(widget))) && !widget->property(emptied).toBool()) fading_.start();
        return false;
    }
    if (!wanted() || (!qobject_cast<QMenu*>(widget) && !widget->inherits("QTipLabel"))) return false;
    // Only a window made with an alpha channel can be drawn empty. Until then it keeps its own background, corners included.
    if (type == QEvent::Polish) { widget->setAttribute(Qt::WA_TranslucentBackground); widget->setAutoFillBackground(true); }
    else if (type == QEvent::Show) { widget->setProperty(emptied, false); widget->setAutoFillBackground(true); }
    else if (type == QEvent::Close && widget->isVisible() && !widget->property(emptied).toBool()) {
        const QPointer<QWidget> guard(widget);
        const bool shown = empty(widget);
        if (guard && !shown) widget->setProperty(emptied, false);
    }
    return false;
}
bool PopupBlank::empty(QWidget* popup) {
    auto* window = popup->windowHandle();
    if (!window || !window->isExposed() || !window->format().hasAlpha()) return false;
    popup->setProperty(emptied, true);
    popup->setAutoFillBackground(false);
    popup->repaint();
    // Qt Wayland holds requestUpdate() back until the compositor has shown the frame just
    // drawn, as the capture countdown relies on too. Input and the resident's messages wait meanwhile.
    QEventLoop loop;
    FrameWatch watch(loop);
    window->installEventFilter(&watch);
    window->requestUpdate();
    QTimer::singleShot(frameWaitMs, &loop, &QEventLoop::quit);
    loop.exec(QEventLoop::ExcludeUserInputEvents | QEventLoop::ExcludeSocketNotifiers);
    return watch.shown;
}
}
