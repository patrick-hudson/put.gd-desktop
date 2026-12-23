#pragma once
#include "core/ActivationToken.h"
#include <QString>
#include <functional>
class QWidget;

namespace putgd {
// Bringing a top-level window forward (#657, #911). On Wayland only the
// compositor decides: GNOME and KWin activate a window for an xdg-activation
// token that came from user input (a tray click hands one over), and otherwise
// leave it where it is and show "… is ready" or flag it for attention. A
// minimised window cannot come back there without that activation. labwc
// (Budgie) gives no token with a tray click, but lets a minimised window be
// brought back by its window list (#3570).
//
// Shows (or restores) `window`, raises it and asks the desktop to activate it,
// with `token` when one is given. Qt's Wayland plugin reads the token from
// XDG_ACTIVATION_TOKEN; this sets it only around the request and clears it.
// On X11 a token carries the time of the press, and the request goes out with it (#3536).
// On Hyprland, where misc:focus_on_activate is off by default, a click or hotkey's
// token also asks Hyprland over its IPC to focus this process's own window (#3550).
void activateWindow(QWidget* window, const QString& token = {});
// Whether one of this process's windows is the one in use, by the desktop's own word where X11 has it.
bool hasActiveWindow();
// Calls `done(true)` once `window` is the active window, or `done(false)` after
// `timeoutMs`: the desktop's actual answer. Nothing is called if `window` is
// destroyed first.
void whenActivated(QWidget* window, int timeoutMs, std::function<void(bool)> done);
// Only the part for labwc's minimised window, where Qt's own request has just been made. activateWindow() does both.
void restoreIfMinimized(QWidget* window);
}
