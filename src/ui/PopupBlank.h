#pragma once
#include <QElapsedTimer>
#include <QObject>
class QWidget;
namespace putgd {
// Plasma keeps showing a closed menu or tooltip for half a second while it fades out, and a
// capture taken meanwhile contains it (#3076). It fades what was drawn last, so on Plasma's
// Wayland session put.gd draws its menus and tooltips empty and waits for that frame before
// they close: nothing is left to fade, or to wait for (#3293). Every other popup, one whose
// empty frame was never confirmed, and every other desktop start the clock the capture waits by.
class PopupBlank final : public QObject {
public:
    explicit PopupBlank(QElapsedTimer& fading);
    // Whether this session's menus and tooltips are emptied first; tests choose with -1 or 1, and 0 asks the session.
    static bool wanted();
    static void setOverride(int forced);
    bool eventFilter(QObject*, QEvent*) override;
private:
    // Draws `popup` empty; true once the compositor has shown that frame.
    bool empty(QWidget* popup);
    QElapsedTimer& fading_;
    bool emptying_ = false;
};
}
