// The tray menu Tier 1's lane expects (#2795 follow-up). ui/TrayMenu builds the
// menu both trays serve; tests/fixtures/tray/lane-menu.txt holds it as text for the
// state the lane's tray_menu recipe sees: idle, no update, and an S3 destination that
// shows Upload encrypted files…. tests/desktop/test_surface_recipes_outcomes.py checks
// the lab oracle (outcomes.TRAY_LAYOUT and TRAY_SUBMENUS) against the same file, so a
// row added to the app fails PR CI here until the file, and then the oracle, follow it.
#include "ui/PanelTone.h"
#include "ui/TrayController.h"
#include "ui/TrayMenu.h"
#include <QDir>
#include <QFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include "fixtures/Waits.h"
#include "putgd/strings/tray.h"
#include <cstdio>
#include <sys/stat.h>

using namespace putgd;

// Hyprland with HOME there and no other configuration folder, until the result goes out of scope.
static auto hyprlandAt(const QString& home) {
 const auto oldHome = qgetenv("HOME"), oldDesktop = qgetenv("XDG_CURRENT_DESKTOP"), oldConfig = qgetenv("XDG_CONFIG_HOME");
 qputenv("HOME", home.toUtf8()); qputenv("XDG_CURRENT_DESKTOP", "Hyprland"); qunsetenv("XDG_CONFIG_HOME");
 return qScopeGuard([=] {
  qputenv("HOME", oldHome); qputenv("XDG_CURRENT_DESKTOP", oldDesktop);
  if (!oldConfig.isNull()) qputenv("XDG_CONFIG_HOME", oldConfig);
 });
}

class TrayMenuTest : public QObject {
 Q_OBJECT
private slots:
 // #3057, #3058: a locked keyring or login is named as locked, with what unlocks it. Only a login that has
 // to be entered again is called one.
 void lockedLoginIsNotCalledLost() {
  const auto notice = [](const QString& code, const QJsonObject& details) {
   const QJsonObject error{{"code", code}, {"message", "synthetic"}, {"details", details}};
   return TrayController::completionMessage({{"state", "failed"}, {"items", QJsonArray{QJsonObject{{"uploadStatus", "failed"}, {"error", error}}}}}, false);
  };
  const auto keyring = notice("keychain_unavailable", {{"locked", true}});
  QVERIFY2(keyring.contains(strings::tray::reason::keyring_locked()), qPrintable(keyring));
  const auto login = notice("credential_setup_required", {{"reason", "unlock_required"}});
  QVERIFY2(login.contains(strings::tray::reason::credentials_locked()), qPrintable(login));
  const auto lost = notice("credential_setup_required", {});
  QVERIFY2(lost.contains(strings::tray::reason::setup_again()), qPrintable(lost));
 }
 // #3663: when an outdated GNOME extension just needs a re-login, the notice title
 // names the updated extension instead of the generic "Finished with errors".
 void gnomeExtensionUpdatedTitle() {
  const auto title = [](const QJsonObject& details) {
   return TrayController::completionTitle({{"state", "failed"}, {"error", QJsonObject{{"code", "helper_outdated"}, {"message", "synthetic"}, {"details", details}}}});
  };
  QCOMPARE(title({{"loginRequired", true}}), strings::tray::completion::gnome_extension_updated());
  QCOMPARE(title({}), strings::tray::completion::finished_with_errors());
 }
 void laneMenuMatchesTheOracleFixture() {
  traymenu::State lane;
  lane.encryptedUpload = true;
  const auto actual = traymenu::text(lane);
  QFile file(QStringLiteral(PUTGD_SOURCE_DIR "/tests/fixtures/tray/lane-menu.txt"));
  const auto expected = file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString{};
  if (actual != expected)
   qWarning().noquote() << "ui/TrayMenu now builds this lane menu; update tests/fixtures/tray/lane-menu.txt and "
                           "outcomes.TRAY_LAYOUT/TRAY_SUBMENUS together:\n" + actual;
  QCOMPARE(actual, expected);
 }
 // #2928: on Omarchy the tray icon follows the bar's colour, also when the user picks another theme, for which
 // Omarchy replaces the theme's folder. Hyprland without a bar that put.gd can read keeps the icon for dark panels.
 void iconFollowsOmarchysBar() {
  QTemporaryDir home;
  const auto restore = hyprlandAt(home.path());
  // Found before the style sheet of a Waybar that is installed on the machine that runs this.
  QVERIFY(QDir().mkpath(home.filePath(".config/omarchy")) && QDir().mkpath(home.filePath(".config/waybar")));
  QVERIFY(QFile(home.filePath(".config/waybar/style.css")).open(QIODevice::WriteOnly));
  QVERIFY(!PanelTone().light());
  const auto current = home.filePath(".local/state/omarchy/current/");
  const auto choose = [&](const char* background, const char* bar) {
   QDir(current + "theme").removeRecursively();
   const auto write = [&](const QString& name, const QByteArray& text) {
    QFile file(current + "next-theme/" + name);
    return file.open(QIODevice::WriteOnly) && file.write(text) == text.size();
   };
   return QDir().mkpath(current + "next-theme") &&
          write("colors.toml", QByteArray("mode = \"x\"\nbackground = \"") + background + "\"\nforeground = \"#404040\"\naccent = '#202020'\n") &&
          write("shell.toml", QByteArray("[menu]\nbackground = \"#808080\"\n[bar]\n# colours\nbackground       = \"") + bar + "\"\n") &&
          QDir().rename(current + "next-theme", current + "theme");
  };
  QVERIFY(choose("#1a1b26", "#1a1b26"));
  PanelTone tone;
  QVERIFY(!tone.light());
  QVERIFY(choose("#eff1f5", "#eff1f5"));
  PUTGD_TRY_VERIFY(tone.light());
  QVERIFY(choose("#eff1f5", "#101315"));
  PUTGD_TRY_VERIFY(!tone.light());
  QVERIFY(choose("#eff1f5", "background"));
  PUTGD_TRY_VERIFY(tone.light());
  // The user's own file wins, may name a colour of the theme, and is read again when it is written to in place.
  QFile own(home.filePath(".config/omarchy/shell.toml"));
  const auto choice = [&](const QByteArray& bar) {
   const bool written = own.open(QIODevice::WriteOnly) && own.write("[bar]\nbackground = " + bar + "\n") > 0;
   own.close();
   return written;
  };
  QVERIFY(choice("foreground # like the text"));
  PUTGD_TRY_VERIFY(!tone.light());
  QVERIFY(choice("\"#fff\""));
  PUTGD_TRY_VERIFY(tone.light());
  QVERIFY(choose("#eff1f5", "#101315"));
  QVERIFY(choice("\"accent\""));
  PUTGD_TRY_VERIFY(!tone.light());
  QVERIFY(choice("\"background\""));
  PUTGD_TRY_VERIFY(tone.light());
  QVERIFY(own.remove());
  PUTGD_TRY_VERIFY(!tone.light());
 }
 // #3415: any other bar on Hyprland is usually Waybar, whose colour is in its style sheet.
 void waybarsStyleSheetGivesTheBarsColour_data() {
  QTest::addColumn<QString>("style"); QTest::addColumn<bool>("light"); QTest::addColumn<QString>("source");
  const auto bar = [](const QByteArray& background) { return QString("* { color: #111; }\nwindow#waybar { color: #4c4f69; background: %1; }\n#clock { background: #000000; }\n").arg(background); };
  QTest::newRow("light") << bar("#eff1f5") << true << "waybar-style";
  QTest::newRow("dark") << bar("rgba(24, 26, 33, 0.92)") << false << "waybar-style";
  QTest::newRow("hex with opacity") << bar("#eff1f5e6") << true << "waybar-style";
  QTest::newRow("name of a colour") << bar("White") << true << "waybar-style";
  QTest::newRow("defined colour") << "@define-color base #eff1f5;\n@define-color bar @base;\n" + bar("alpha(@bar, 0.9)") << true << "waybar-style";
  QTest::newRow("the last rule wins") << bar("#eff1f5") + "window#waybar, tooltip { background-color: #1e1e2e; }" << false << "waybar-style";
  QTest::newRow("a state of the bar") << bar("#1e1e2e") + "window#waybar.empty { background: #ffffff; }" << false << "waybar-style";
  QTest::newRow("the tray's own colour") << bar("transparent") + "#network, #tray { background: #eff1f5; }" << true << "waybar-style";
  QTest::newRow("mostly wallpaper") << bar("rgba(255, 255, 255, 0.2)") << false << "default";
  QTest::newRow("gradient") << bar("linear-gradient(#fff, #eee)") << false << "default";
  QTest::newRow("a colour defined by itself") << "@define-color a @b; @define-color b @a;" + bar("@a") << false << "default";
  QTest::newRow("a statement before the bar") << bar("#1e1e2e") + "@charset \"UTF-8\";\nwindow#waybar { background: #eff1f5; }" << true << "waybar-style";
  QTest::newRow("alpha without end") << bar(QByteArray("alpha(").repeated(50000) + "#fff" + QByteArray(", 1)").repeated(50000)) << false << "default";
  QTest::newRow("no style sheet") << QString() << false << "default";
 }
 void waybarsStyleSheetGivesTheBarsColour() {
  QFETCH(QString, style); QFETCH(bool, light); QFETCH(QString, source);
  PanelTone::Inputs in; in.desktop = "Hyprland"; in.waybarStyle = style;
  QCOMPARE(PanelTone::decide(in), std::make_pair(light, source));
  in.desktop = "GNOME";
  QCOMPARE(PanelTone::decide(in).first, false);
 }
 void iconFollowsWaybarsStyleSheet() {
  QTemporaryDir home;
  const auto restore = hyprlandAt(home.path());
  const auto folder = home.filePath(".config/waybar/");
  QVERIFY(QDir().mkpath(folder));
  const auto write = [&](const QString& name, const QByteArray& text) {
   QFile file(folder + name);
   return file.open(QIODevice::WriteOnly) && file.write(text) == text.size();
  };
  QVERIFY(write("theme.css", "@define-color base #1e1e2e;"));
  QVERIFY(write("style.css", "/* @import \"no.css\"; */ @import \"theme.css\";\nwindow#waybar { background: @base; }"));
  PanelTone tone;
  QVERIFY(!tone.light()); QCOMPARE(tone.source(), "waybar-style");
  // Written to in place: the imported file, then the style sheet itself.
  QVERIFY(write("theme.css", "@define-color base #eff1f5;"));
  PUTGD_TRY_VERIFY(tone.light());
  QVERIFY(write("style.css", "window#waybar { background: #1e1e2e; }"));
  PUTGD_TRY_VERIFY(!tone.light());
  // Replaced, as an editor saves it.
  QVERIFY(write("new.css", "window#waybar { background: #eff1f5; }") && QFile::remove(folder + "style.css") && QFile::rename(folder + "new.css", folder + "style.css"));
  PUTGD_TRY_VERIFY(tone.light());
  // A theme in another folder, chosen with a link, and named by a URL. A pipe among the imports is passed over.
  const auto themes = home.filePath("themes/");
  QVERIFY(QDir().mkpath(themes) && write("../../themes/light.css", "@define-color base #eff1f5;") && write("../../themes/dark.css", "@define-color base #1e1e2e;"));
  QVERIFY(QFile::link(themes + "dark.css", themes + "current.css") && ::mkfifo(qPrintable(folder + "pipe.css"), 0600) == 0);
  QVERIFY(write("style.css", "@import \"pipe.css\"; @import url(\"file://" + themes.toUtf8() + "current.css\");\nwindow#waybar { background: @base; }"));
  PUTGD_TRY_VERIFY(!tone.light());
  QCOMPARE(tone.source(), "waybar-style");
  QVERIFY(QFile::link(themes + "light.css", themes + "next.css") && ::rename(qPrintable(themes + "next.css"), qPrintable(themes + "current.css")) == 0);
  PUTGD_TRY_VERIFY(tone.light());
 }
 // A Waybar folder of one's own, made after put.gd started, and then replaced as a whole, as a theme switcher does.
 void iconFollowsANewWaybarFolder() {
  QTemporaryDir home;
  const auto restore = hyprlandAt(home.path());
  const auto folder = home.filePath(".config/waybar");
  const auto bar = [](const QString& path, const QByteArray& colour) {
   QFile file(path + "/style.css");
   return QDir().mkpath(path) && file.open(QIODevice::WriteOnly) && file.write("window#waybar { background: " + colour + "; }") > 0;
  };
  QVERIFY(QDir().mkpath(home.filePath(".config")) && bar(home.filePath("dark"), "#1e1e2e"));
  PanelTone tone;
  QVERIFY(!tone.light());
  QVERIFY(bar(folder, "#eff1f5"));
  PUTGD_TRY_VERIFY(tone.light());
  QVERIFY(QFile::rename(folder, home.filePath("light")) && QFile::link(home.filePath("dark"), folder));
  PUTGD_TRY_VERIFY(!tone.light());
 }
 // #3891: on Budgie, the panel follows builtin-theme, dark-theme and gtk-theme; unknown stays dark.
 void budgiesPanelTone_data() {
  QTest::addColumn<QString>("desktop"); QTest::addColumn<QString>("builtin");
  QTest::addColumn<QString>("dark"); QTest::addColumn<QString>("gtkTheme");
  QTest::addColumn<bool>("light"); QTest::addColumn<QString>("source");
  QTest::newRow("builtin HighContrast") << "Budgie:GNOME" << "true" << "true" << "HighContrast" << true << "budgie-theme";
  QTest::newRow("builtin HighContrast light switch") << "Budgie" << "true" << "false" << "HighContrast" << true << "budgie-theme";
  QTest::newRow("builtin Pocillo dark") << "Budgie:GNOME" << "true" << "true" << "Pocillo-dark" << false << "budgie-theme";
  QTest::newRow("builtin light gtk stays dark") << "Budgie:GNOME" << "true" << "false" << "Adwaita" << false << "budgie-theme";
  QTest::newRow("builtin missing gtk") << "Budgie:GNOME" << "true" << "true" << "" << false << "default";
  QTest::newRow("custom light Adwaita") << "Budgie:GNOME" << "false" << "false" << "Adwaita" << true << "budgie-theme";
  QTest::newRow("custom dark switch") << "Budgie:GNOME" << "false" << "true" << "Adwaita" << false << "budgie-theme";
  QTest::newRow("custom dark gtk") << "Budgie:GNOME" << "false" << "false" << "Pocillo-dark" << false << "default";
  QTest::newRow("custom Pocillo-light stays dark") << "Budgie:GNOME" << "false" << "false" << "Pocillo-light" << false << "default";
  QTest::newRow("custom HighContrast with dark switch") << "Budgie" << "false" << "true" << "HighContrast" << true << "budgie-theme";
  QTest::newRow("custom HighContrastInverse") << "Budgie" << "false" << "false" << "HighContrastInverse" << false << "default";
  QTest::newRow("custom missing dark switch") << "Budgie:GNOME" << "false" << "" << "Adwaita" << false << "default";
  QTest::newRow("custom missing gtk") << "Budgie:GNOME" << "false" << "false" << "" << false << "default";
  QTest::newRow("missing builtin") << "Budgie:GNOME" << "" << "false" << "HighContrast" << false << "default";
 }
 void budgiesPanelTone() {
  QFETCH(QString, desktop); QFETCH(QString, builtin);
  QFETCH(QString, dark); QFETCH(QString, gtkTheme);
  QFETCH(bool, light); QFETCH(QString, source);
  PanelTone::Inputs in;
  in.desktop = desktop; in.budgieBuiltin = builtin; in.budgieDark = dark; in.gtkTheme = gtkTheme;
  QCOMPARE(PanelTone::decide(in), std::make_pair(light, source));
 }
 void budgiesDconfNoticeMatchesOnlyPanelThemeKeys() {
  QVERIFY(PanelTone::budgieThemeChanged("/com/solus-project/budgie-panel/builtin-theme", {""}));
  QVERIFY(PanelTone::budgieThemeChanged("/com/solus-project/budgie-panel/", {"dark-theme"}));
  QVERIFY(PanelTone::budgieThemeChanged("/org/gnome/desktop/interface/gtk-theme", {}));
  QVERIFY(PanelTone::budgieThemeChanged("/com/solus-project/budgie-panel/", {""}));
  QVERIFY(PanelTone::budgieThemeChanged("/", {""}));
  QVERIFY(!PanelTone::budgieThemeChanged("/com/solus-project/budgie-panel/panels", {""}));
  QVERIFY(!PanelTone::budgieThemeChanged("/com/solus-project/budgie-panel/builtin-theme-other", {""}));
  QVERIFY(!PanelTone::budgieThemeChanged("/org/gnome/desktop/interface/icon-theme", {""}));
 }
};

QTEST_GUILESS_MAIN(TrayMenuTest)
#include "test_tray_menu.moc"
