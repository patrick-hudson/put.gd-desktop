#pragma once
#include <QByteArray>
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
 std::optional<int> hyprlandMenuMs;     // Hyprland's own fade of a closed menu
 std::optional<int> hyprlandWindowMs;   // until a closed window is gone and its neighbours stand in its place
 std::optional<int> hyprlandLayerMs;    // Hyprland's closing animation for a notification layer surface (#3857)
};
// One frame at 30 Hz: the compositor's next frame after the popup's last one.
constexpr int frameMarginMs = 34;
// Desktops put.gd has not measured.
constexpr int unknownFadeMs = 250;
// No capture waits longer, whatever the settings say: a menu at Plasma's slowest speed takes 3.8 s.
constexpr int longestFadeMs = 3900;
// Firm upper limit for waiting on a closed notification banner's fade-out (#3856, #3857).
constexpr int maxBannerFadeMs = 600;
// Plasma's plasmashell QML NotificationPopup teardown latency after emitting NotificationClosed (#3856).
constexpr int plasmaPopupCloseMs = 50;
Fade fade(const FadeInputs&);
// The same for a closed window, where the desktop's closing animation can outlast the wait every desktop gets anyway.
Fade windowFade(const FadeInputs&);
// How long a closed notification banner stays visibly on screen before a screen capture (#3856, #3857).
Fade notificationFade(const FadeInputs&, const QString& notificationServer = {});
// What is left of the fade `sinceCloseMs` after the menu closed (never negative).
int remainingMs(const Fade&, qint64 sinceCloseMs);
// Hyprland's fades out of its replies to j/animations and j/getoption animations:enabled. A reply that
// can't be read leaves them unset.
void readHyprland(FadeInputs&, const QByteArray& animations, const QByteArray& enabled);
// The settings of this session, without GNOME's, which only the desktop portal knows.
FadeInputs readInputs();
}
