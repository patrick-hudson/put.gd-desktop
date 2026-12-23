#pragma once
class QWidget;

namespace putgd {
// Brings `window` back if the desktop has it minimised, by the window list that labwc (Budgie) offers for taskbars (#3570).
// labwc refuses an activation request without a permission from a click, and Budgie's tray hands none over. Only for a
// window a person asked for. Does nothing for a window that isn't minimised, and nothing on a desktop without that list
// (GNOME, Plasma, X11). Two minimised windows with the same title can't be told apart, so then neither comes back.
void restoreMinimized(QWidget* window);
}
