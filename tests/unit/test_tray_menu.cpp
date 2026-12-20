// The tray menu Tier 1's lane expects (#2795 follow-up). ui/TrayMenu builds the
// menu both trays serve; tests/fixtures/tray/lane-menu.txt holds it as text for the
// state the lane's tray_menu recipe sees: idle, no update, and an S3 destination that
// shows Upload encrypted files…. tests/desktop/test_surface_recipes_outcomes.py checks
// the lab oracle (outcomes.TRAY_LAYOUT and TRAY_SUBMENUS) against the same file, so a
// row added to the app fails PR CI here until the file, and then the oracle, follow it.
#include "ui/TrayMenu.h"
#include <QFile>
#include <QTest>

using namespace putgd;

class TrayMenuTest : public QObject {
 Q_OBJECT
private slots:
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
};

QTEST_GUILESS_MAIN(TrayMenuTest)
#include "test_tray_menu.moc"
