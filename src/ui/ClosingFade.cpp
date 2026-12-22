#include "ClosingFade.h"
#include "PanelTone.h"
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
 return {unknownFadeMs, "unmeasured-desktop"};
}
Fade windowFade(const FadeInputs& in) {
 if (!desktops(in.desktop).contains("kde")) return {0, "not-kwin"};
 const double factor = animationFactor(in.kdeAnimationFactor);
 const auto time = [](const QString& value, int otherwise) { bool ok = false; const int ms = value.trimmed().toInt(&ok); return ok && ms > 0 ? qMin(ms, 10000) : otherwise; };
 // KWin's fade keeps a closing window four times its FadeOutTime, as its popups above.
 double ms = 0;
 if (kdeBool(in.kwinFade) == true) ms = 4.0 * time(in.kwinFadeOutMs, 150);
 if (kdeBool(in.kwinScale) != false) ms = qMax(ms, double(time(in.kwinScaleMs, 200)));
 return {qMin(int(std::ceil(ms * factor)) + frameMarginMs, longestFadeMs), "kwin-window-close"};
}
int remainingMs(const Fade& fade, qint64 sinceCloseMs) { return int(qBound<qint64>(0, qint64(fade.ms) - qMax<qint64>(0, sinceCloseMs), qint64(fade.ms))); }
FadeInputs readInputs() {
 FadeInputs in; in.desktop = qEnvironmentVariable("XDG_CURRENT_DESKTOP");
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
