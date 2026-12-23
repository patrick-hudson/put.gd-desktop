#pragma once
#include <QRect>
#include <QString>
#include <QWidget>

class QLabel;
class QPushButton;
class QTimer;
namespace putgd::Ui { class Dot; }

namespace putgd::record {
// The scroll capture's bar (#1515): what the capture is doing in words, the
// height of the image so far, a line that says what to do next, and Auto-scroll
// (a toggle: put.gd turns the page, or you do), Done (keeps the image, from the
// first frame on) and Cancel. It carries the recording bar's window title so the
// GNOME Shell extension moves it the same way. It goes beside the rectangle on
// its own screen where it can (BarPlacement), else inside the rectangle's
// bottom-right corner, where its rows are kept out of the image (#1519). It
// never takes the keyboard. One size for every state, so its buttons never move.
class ScrollBar final : public QWidget {
    Q_OBJECT
public:
    explicit ScrollBar(QWidget* parent = nullptr);
    // Finds a spot outside `captured` (X11 root pixels, or logical desktop
    // pixels on Wayland) and moves there; false when there is none.
    bool place(const QRect& captured);
    // Inside the rectangle's bottom-right corner; false when it does not fit.
    bool placeInside(const QRect& captured);
    bool outside() const { return outside_; }
    // The desktop logical rectangle where place() or placeInside() put the bar
    // (or geometry() when unplaced): Qt 6.8 / LayerShellQt 6.3 resets geometry()
    // to 0,0 after Wayland configure (#3662).
    QRect placedRect() const;
    // ready | waiting | following | lost | scrollingToTop | autoScrolling | paused | resuming | finishing.
    // lost with by "lost": auto-scroll gave up there and handed the page back.
    void setState(const QString& state, const QString& by = QString());
    // paused, and why: "pointer" (the user moved the mouse), "scrolled" (the
    // user scrolled), "pointer_unavailable" (position unknown),
    // "no_movement" (nothing scrolled under the wheel), "lost"
    // (auto-scroll gave up lost, and the user has found the page again).
    // Paused by the mouse, the button keeps its pause sign for a second, and
    // for as long as the pointer that has come to it by then stays on it:
    // on its way to the sign the mouse has paused auto-scroll already, and the
    // click must not start it again (#2937).
    void setPaused(const QString& by);
    // Lost on a screen that a playing video fills (#3674): scrolling back does
    // not help there, so the bar says where to start instead.
    void setLostToVideo(bool video);
    QString state() const { return state_; }
    void setHeight(int rows);
    // Auto-scroll's toggle, as the session has it.
    void setAutoScroll(bool on);
    // Done keeps something: the first frame is in.
    void setPicture(bool picture);
    // The key that finishes the capture here ("Esc", a hotkey), named in the hint; empty: none.
    void setFinishKey(const QString& key);
    // The height as the bar writes it: "12,340 px".
    static QString heightText(int rows);
    // Whether Auto-scroll can be turned on or off in this state. Lost with
    // auto-scroll off, turning it on does nothing (the session refuses to
    // scroll away from a page it lost), so the button is off until the page
    // is found (#2708).
    static bool autoScrollAvailable(const QString& state, bool autoOn);
    // The words the bar shows for a state: {label, hint}.
    static QStringList words(const QString& state, const QString& pausedBy, const QString& finishKey, bool lostToVideo = false);
signals:
    void autoScrollRequested(bool on);
    void doneRequested();
    void cancelRequested();
protected:
    void paintEvent(QPaintEvent*) override;
    bool eventFilter(QObject*, QEvent*) override;
private:
    void dropPauseSign();
    void refresh();
    void fitSize();
    QString state_ = QStringLiteral("ready"), pausedBy_, finishKey_;
    int rows_ = 0;
    bool outside_ = false, auto_ = false, picture_ = false, lostToVideo_ = false;
    QRect placed_;
    // The pause sign kept after a pause by the mouse, the second it is kept
    // for, and the pointer that has come to the button by then.
    bool pauseSign_ = false, onPauseSign_ = false;
    QTimer* pauseSignTime_ = nullptr;
    Ui::Dot* dot_ = nullptr;
    QLabel *label_ = nullptr, *height_ = nullptr, *hint_ = nullptr;
    QPushButton *autoScroll_ = nullptr, *done_ = nullptr, *cancel_ = nullptr;
};
}
