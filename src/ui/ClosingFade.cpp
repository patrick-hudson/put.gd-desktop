#include "ClosingFade.h"
#include "PanelTone.h"
#ifdef Q_OS_LINUX
#include "platform/hyprland/HyprlandIpc.h"
#endif
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <cmath>
namespace putgd::closingfade {
namespace {
QStringList desktops(const QString& desktop) { return desktop.toLower().split(':', Qt::SkipEmptyParts); }
std::optional<bool> kdeBool(const QString& value) {
 const auto v = value.trimmed().toLower();
 if (v == "true" || v == "1" || v == "yes" || v == "on") return true;
 if (v == "false" || v == "0" || v == "no" || v == "off") return false;
 return {};
}
double animationFactor(const QString& value) {
 bool ok = false; const double factor = value.trimmed().toDouble(&ok);
 return !ok || !std::isfinite(factor) || factor < 0 ? 1.0 : qMin(factor, 8.0);
}
// An animation without values of its own takes its parent's: `path` goes from it up to "global".
std::optional<int> hyprlandMs(const QJsonArray& animations, const QStringList& path) {
 for (const auto& name : path)
  for (const auto& value : animations) {
   const auto animation = value.toObject();
   if (animation["name"] != name || !animation["overridden"].toBool()) continue;
   if (!animation["enabled"].isBool() || !animation["speed"].isDouble()) return {};
   // A spring takes no notice of the speed, and Hyprland doesn't tell its stiffness. The one in its example
   // configuration leaves a window two pixels off after 500 ms and moves it by parts of one until 800 (#3396).
   if (animation["enabled"].toBool() && animation["bezier"].toString().startsWith("spring:")) return 800;
   return animation["enabled"].toBool() ? int(qBound(0.0, std::ceil(animation["speed"].toDouble() * 100), double(longestFadeMs))) : 0;
  }
 return 800;     // Hyprland's own default for all of them
}
}
Fade fade(const FadeInputs& in) {
 const auto names = desktops(in.desktop);
 if (names.contains("kde")) {
  // KWin's fadingpopups effect (on by default) fades a closed popup out over
  // animationTime(150) * 4 ms with an OutQuart curve, so (1 - t)^4 of it is
  // left at t. Under half a step of 255 none of it reaches a picture; one or two steps can't
  // be seen, but more contrast makes the menu readable: at t = 1 - (0.5/255)^(1/4) (#3076).
  // AnimationDurationFactor scales every KWin animation; 0 is "Instant".
  if (kdeBool(in.kwinFadingPopups) == false) return {frameMarginMs, "kwin-fadingpopups-off"};
  const double factor = animationFactor(in.kdeAnimationFactor);
  if (factor == 0) return {frameMarginMs, "kwin-animations-instant"};
  const double visible = 1.0 - std::pow(0.5 / 255.0, 0.25);
  return {int(std::ceil(600.0 * factor * visible)) + frameMarginMs, "kwin-fadingpopups"};
 }
 if (names.contains("gnome") || names.contains("ubuntu")) {
  // GNOME Shell's popup menus close with a 150 ms BoxPointer animation, none when animations are off.
  if (in.gnomeAnimations == false) return {frameMarginMs, "gnome-animations-off"};
  return {150 + frameMarginMs, "gnome-popup-animation"};
 }
 if (names.contains("x-cinnamon") || names.contains("cinnamon")) {
  // Cinnamon takes the tray menu off the screen 15-26 ms after the click, with no
  // visible fade even with "effects on menus" on (Mint 22.3, #2081): one frame.
  return {frameMarginMs, "cinnamon-menu"};
 }
 if (names.contains("hyprland") && in.hyprlandMenuMs) return {qMin(*in.hyprlandMenuMs + frameMarginMs, longestFadeMs), "hyprland-animations"};
 return {unknownFadeMs, "unmeasured-desktop"};
}
Fade windowFade(const FadeInputs& in) {
 const auto names = desktops(in.desktop);
 if (names.contains("hyprland") && in.hyprlandWindowMs) return {qMin(*in.hyprlandWindowMs + frameMarginMs, longestFadeMs), "hyprland-animations"};
 if (!names.contains("kde")) return {0, "no-window-animation"};
 const double factor = animationFactor(in.kdeAnimationFactor);
 const auto time = [](const QString& value, int otherwise) { bool ok = false; const int ms = value.trimmed().toInt(&ok); return ok && ms > 0 ? qMin(ms, 10000) : otherwise; };
 // KWin's fade keeps a closing window four times its FadeOutTime, as its popups above.
 double ms = 0;
 if (kdeBool(in.kwinFade) == true) ms = 4.0 * time(in.kwinFadeOutMs, 150);
 if (kdeBool(in.kwinScale) != false) ms = qMax(ms, double(time(in.kwinScaleMs, 200)));
 return {qMin(int(std::ceil(ms * factor)) + frameMarginMs, longestFadeMs), "kwin-window-close"};
}
Fade notificationFade(const FadeInputs& in, const QString& notificationServer) {
 const auto names = desktops(in.desktop);
 if (names.contains("kde")) {
  // KWin's fadingpopups uses an OutQuart curve ((1 - t)^4) over 600 * factor ms: fast at first,
  // then an invisible tail. Waiting until <= 1.5/255 (< 0.6% contrast) plus plasmashell's popup
  // teardown clears the banner visibly without paying the full nominal duration (#3856).
  if (kdeBool(in.kwinFadingPopups) == false)
   return {qMin(plasmaPopupCloseMs + frameMarginMs, maxBannerFadeMs), "kwin-fadingpopups-off"};
  const double factor = animationFactor(in.kdeAnimationFactor);
  if (factor == 0)
   return {qMin(plasmaPopupCloseMs + frameMarginMs, maxBannerFadeMs), "kwin-animations-instant"};
  const double visible = 1.0 - std::pow(1.5 / 255.0, 0.25);
  return {qMin(int(std::ceil(600.0 * factor * visible)) + plasmaPopupCloseMs + frameMarginMs, maxBannerFadeMs), "kwin-fadingpopups"};
 }
 if (names.contains("hyprland")) {
  if (notificationServer == QLatin1String("quickshell")) {
   const int base = in.hyprlandLayerMs ? qMax(*in.hyprlandLayerMs, 200) : qMax(unknownFadeMs, 200);
   return {qMin(base + frameMarginMs, maxBannerFadeMs), "hyprland-quickshell-fade"};
  }
  if (in.hyprlandLayerMs)
   return {qMin(*in.hyprlandLayerMs + frameMarginMs, maxBannerFadeMs), "hyprland-layer-animations"};
  return {qMin(unknownFadeMs, maxBannerFadeMs), "unmeasured-desktop"};
 }
 return {frameMarginMs, "banner-close"};
}
int remainingMs(const Fade& fade, qint64 sinceCloseMs) { return int(qBound<qint64>(0, qint64(fade.ms) - qMax<qint64>(0, sinceCloseMs), qint64(fade.ms))); }
void readHyprland(FadeInputs& in, const QByteArray& animations, const QByteArray& enabled) {
 // [[{"name":"fadePopupsOut","overridden":false,"enabled":true,"speed":0.0},...],[curves]]
 const auto list = QJsonDocument::fromJson(animations).array().first().toArray();
 if (list.isEmpty()) return;
 const auto option = QJsonDocument::fromJson(enabled).object();     // {"int":0} or, from 0.55, {"bool":false}
 if (!option["int"].isDouble() && !option["bool"].isBool()) return;
 if (option["int"] == 0 || option["bool"] == false) { in.hyprlandMenuMs = in.hyprlandWindowMs = in.hyprlandLayerMs = 0; return; }
 in.hyprlandMenuMs = hyprlandMs(list, {"fadePopupsOut", "fadePopups", "fade", "global"});
 const auto moves = hyprlandMs(list, {"windowsOut", "windows", "global"}), fades = hyprlandMs(list, {"fadeOut", "fade", "global"});
 // A tiled window's neighbours take its place meanwhile, usually for longer than it needs to disappear (#3396).
 const auto neighbours = hyprlandMs(list, {"windowsMove", "windows", "global"});
 if (moves && fades && neighbours) in.hyprlandWindowMs = qMax(qMax(*moves, *fades), *neighbours);
 // Notification daemons (mako, dunst, swaync) draw as layer surfaces (#3857).
 const auto layersOut = hyprlandMs(list, {"layersOut", "layers", "global"});
 const auto fadeLayersOut = hyprlandMs(list, {"fadeLayersOut", "fadeLayers", "fade", "global"});
 if (layersOut && fadeLayersOut) in.hyprlandLayerMs = qMax(*layersOut, *fadeLayersOut);
}
FadeInputs readInputs() {
 FadeInputs in; in.desktop = qEnvironmentVariable("XDG_CURRENT_DESKTOP");
#ifdef Q_OS_LINUX
 if (desktops(in.desktop).contains("hyprland")) {
  // It answers in a millisecond or two; a silent one is not worth more than the wait for an unknown desktop.
  QByteArray animations, enabled;
  if (!HyprlandIpc::requestBlocking("j/animations", &animations, 100) && !HyprlandIpc::requestBlocking("j/getoption animations:enabled", &enabled, 100)) readHyprland(in, animations, enabled);
 }
#endif
 if (desktops(in.desktop).contains("kde")) {
  in.kwinFadingPopups = PanelTone::kdeSetting("kwinrc", "Plugins", "fadingpopupsEnabled");
  in.kwinScale = PanelTone::kdeSetting("kwinrc", "Plugins", "scaleEnabled");
  in.kwinScaleMs = PanelTone::kdeSetting("kwinrc", "Effect-scale", "Duration");
  in.kwinFade = PanelTone::kdeSetting("kwinrc", "Plugins", "fadeEnabled");
  in.kwinFadeOutMs = PanelTone::kdeSetting("kwinrc", "Effect-fade", "FadeOutTime");
  in.kdeAnimationFactor = PanelTone::kdeSetting("kdeglobals", "KDE", "AnimationDurationFactor");
 }
 return in;
}
}
