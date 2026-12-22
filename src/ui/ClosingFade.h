#pragma once
#include <QString>
#include <optional>

// A menu or window of ours that has closed stays on the screen while the desktop's
// compositor fades it out, and a capture taken meanwhile contains it. Shared by the
// tray menu (#2081) and the interface's own windows and menus (#3076).
namespace putgd::closingfade {
// How long a closed popup stays visible on this desktop, and what said so.
struct Fade { int ms = 0; QString source; };
// The desktop settings fade() decides from. Empty strings and nullopt mean unset.
struct FadeInputs {
 QString desktop;                       // XDG_CURRENT_DESKTOP
 QString kwinFadingPopups;              // kwinrc [Plugins] fadingpopupsEnabled
 QString kdeAnimationFactor;            // kdeglobals [KDE] AnimationDurationFactor
 QString kwinScale;                     // kwinrc [Plugins] scaleEnabled: how a window closes unless another is chosen
 QString kwinScaleMs;                   // kwinrc [Effect-scale] Duration
 QString kwinFade;                      // kwinrc [Plugins] fadeEnabled: the other choice
 QString kwinFadeOutMs;                 // kwinrc [Effect-fade] FadeOutTime
 std::optional<bool> gnomeAnimations;   // org.gnome.desktop.interface enable-animations
};
// One frame at 30 Hz: the compositor's next frame after the popup's last one.
constexpr int frameMarginMs = 34;
// Desktops put.gd has not measured.
constexpr int unknownFadeMs = 250;
// No capture waits longer, whatever the settings say: a menu at Plasma's slowest speed takes 3.4 s.
constexpr int longestFadeMs = 3500;
Fade fade(const FadeInputs&);
// The same for a closed window. Only KWin's closing animation outlasts the wait every desktop gets anyway.
Fade windowFade(const FadeInputs&);
// What is left of the fade `sinceCloseMs` after the menu closed (never negative).
int remainingMs(const Fade&, qint64 sinceCloseMs);
// The settings of this session, without GNOME's, which only the desktop portal knows.
FadeInputs readInputs();
}
