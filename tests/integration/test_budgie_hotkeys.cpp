// Hotkeys on Budgie while a field in Settings waits for a new chord (#3389): put.gd empties its own
// keys then, and has to tell that from a removal in Budgie Control Center. A stand-in for gsettings
// on PATH also writes rc.xml the way Budgie's labwc bridge does; no labwc, dconf or Budgie needed.
#include "platform/budgie/LabwcBridgeBackend.h"
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>
#include "fixtures/Waits.h"

using namespace putgd;
class BudgieHotkeysTest:public QObject {
 Q_OBJECT
private slots:
 void aWaitingFieldLosesNoHotkey_data(){
  QTest::addColumn<QString>("chord");QTest::addColumn<bool>("savedWhileWaiting");
  QTest::newRow("left as it was")<<QString()<<false;
  QTest::newRow("new chord, saved while the field waits")<<"Ctrl+Alt+Shift+F4"<<true;
  QTest::newRow("new chord, saved afterwards")<<"Ctrl+Alt+Shift+F4"<<false;
 }
 void aWaitingFieldLosesNoHotkey(){
  QFETCH(QString,chord);QFETCH(bool,savedWhileWaiting);
  QTemporaryDir dir;QVERIFY(dir.isValid());
  QVERIFY(QDir().mkpath(dir.filePath("budgie-desktop/labwc"))&&QDir().mkpath(dir.filePath("bin")));
  QVERIFY(QFile::copy(PUTGD_BUDGIE_GSETTINGS,dir.filePath("bin/gsettings")));
  QVERIFY(QFile::setPermissions(dir.filePath("bin/gsettings"),QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner));
  const QString rcPath=dir.filePath("budgie-desktop/labwc/rc.xml");
  QFile rc(rcPath);QVERIFY(rc.open(QIODevice::WriteOnly));rc.write("<labwc_config/>");rc.close();
  const auto path=qgetenv("PATH");const auto restore=qScopeGuard([&]{qputenv("PATH",path);});
  qputenv("PATH",dir.filePath("bin").toUtf8()+':'+path);
  qputenv("FAKE_GSETTINGS_STORE",dir.filePath("store").toUtf8());qputenv("FAKE_RC",rcPath.toUtf8());

  LabwcBridgeBackend backend(nullptr,dir.path());
  const auto shown=[&](const QString& action){const auto entry=backend.status()[action].toObject();return entry["state"].toString()+' '+entry["actual"].toArray().first().toString();};
  QHash<QString,QString> hotkeys{{"region","Ctrl+Alt+Shift+F2"},{"window","Ctrl+Alt+Shift+F3"}};
  backend.bind(hotkeys);
  PUTGD_TRY_COMPARE(shown("region"),QString("bound Ctrl+Alt+Shift+F2"));
  PUTGD_TRY_COMPARE(shown("window"),QString("bound Ctrl+Alt+Shift+F3"));
  PUTGD_TRY_VERIFY(!backend.busy());

  // Click the field of Capture region: no key of put.gd's may be left in rc.xml, or it wouldn't reach the field.
  bool waiting=false;backend.setPaused(true,[&](Error error){waiting=!error;});
  PUTGD_TRY_VERIFY(waiting);
  for(const auto& keybind:LabwcBridgeBackend::readKeybinds(rcPath))QCOMPARE(keybind.key,QString("undefined"));
  const auto save=[&]{if(!chord.isEmpty()){hotkeys["region"]=chord;backend.bind(hotkeys);}};
  if(savedWhileWaiting)save();
  backend.setPaused(false,{});
  if(!savedWhileWaiting)save();
  const QString region="bound "+hotkeys.value("region");
  PUTGD_TRY_VERIFY(!backend.busy());
  PUTGD_TRY_COMPARE(shown("region"),region);
  PUTGD_TRY_COMPARE(shown("window"),QString("bound Ctrl+Alt+Shift+F3"));

  // A key taken away in Budgie Control Center still counts as removed, and stays so after another wait.
  const auto gsettings=[](const QStringList& arguments){return QProcess::execute("gsettings",arguments)==0;};
  QVERIFY(gsettings({"set","org.buddiesofbudgie.settings-daemon.plugins.media-keys","custom-keybindings",LabwcBridgeBackend::strv({LabwcBridgeBackend::pathFor("region")})}));
  PUTGD_TRY_COMPARE(shown("window"),QString("removed "));
  waiting=false;backend.setPaused(true,[&](Error error){waiting=!error;});
  PUTGD_TRY_VERIFY(waiting);
  backend.setPaused(false,{});
  PUTGD_TRY_VERIFY(!backend.busy());
  PUTGD_TRY_COMPARE(shown("region"),region);
  QCOMPARE(shown("window"),QString("removed "));
 }
};
QTEST_GUILESS_MAIN(BudgieHotkeysTest)
#include "test_budgie_hotkeys.moc"
