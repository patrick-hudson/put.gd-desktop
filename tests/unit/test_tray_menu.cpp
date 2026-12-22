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

using namespace putgd;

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
 // Omarchy replaces the theme's folder. Any other Hyprland bar keeps the icon for dark panels.
 void iconFollowsOmarchysBar() {
  QTemporaryDir home;
  const auto oldHome = qgetenv("HOME"), oldDesktop = qgetenv("XDG_CURRENT_DESKTOP");
  const auto restore = qScopeGuard([&] {qputenv("HOME", oldHome); qputenv("XDG_CURRENT_DESKTOP", oldDesktop);});
  qputenv("HOME", home.path().toUtf8());
  qputenv("XDG_CURRENT_DESKTOP", "Hyprland");
  QVERIFY(!PanelTone().light());
  QVERIFY(QDir().mkpath(home.filePath(".config/omarchy")));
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
};

QTEST_GUILESS_MAIN(TrayMenuTest)
#include "test_tray_menu.moc"
