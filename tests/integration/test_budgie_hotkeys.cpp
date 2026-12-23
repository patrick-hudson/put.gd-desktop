// Hotkeys on Budgie while a field in Settings waits for a new chord (#3389): put.gd empties its own
// keys then, and has to tell that from a removal in Budgie Control Center. A stand-in for gsettings
// on PATH also writes rc.xml the way Budgie's labwc bridge does; no labwc, dconf or Budgie needed.
#include "platform/budgie/LabwcBridgeBackend.h"
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>
#include <memory>
#include "fixtures/Waits.h"

using namespace putgd;
class BudgieHotkeysTest:public QObject {
 Q_OBJECT
 std::unique_ptr<QTemporaryDir> dir_;QString rcPath_;const QByteArray path_=qgetenv("PATH");
 static QString shown(const LabwcBridgeBackend& backend,const QString& action){const auto entry=backend.status()[action].toObject();return entry["state"].toString()+' '+entry["actual"].toArray().first().toString();}
 // While a field waits, no key of put.gd's may be left in rc.xml, or it wouldn't reach the field.
 bool noKeyLeft()const{for(const auto& keybind:LabwcBridgeBackend::readKeybinds(rcPath_))if(keybind.key!="undefined")return false;return true;}
private slots:
 void init(){
  dir_=std::make_unique<QTemporaryDir>();QVERIFY(dir_->isValid());
  QVERIFY(QDir().mkpath(dir_->filePath("budgie-desktop/labwc"))&&QDir().mkpath(dir_->filePath("bin")));
  QVERIFY(QFile::copy(PUTGD_BUDGIE_GSETTINGS,dir_->filePath("bin/gsettings")));
  QVERIFY(QFile::setPermissions(dir_->filePath("bin/gsettings"),QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner));
  rcPath_=dir_->filePath("budgie-desktop/labwc/rc.xml");
  QFile rc(rcPath_);QVERIFY(rc.open(QIODevice::WriteOnly));rc.write("<labwc_config/>");
  qputenv("PATH",dir_->filePath("bin").toUtf8()+':'+path_);
  qputenv("FAKE_GSETTINGS_STORE",dir_->filePath("store").toUtf8());qputenv("FAKE_RC",rcPath_.toUtf8());
 }
 void cleanup(){qputenv("PATH",path_);qunsetenv("FAKE_GSETTINGS_DELAY");}
 void aWaitingFieldLosesNoHotkey_data(){
  QTest::addColumn<QString>("chord");QTest::addColumn<bool>("savedWhileWaiting");
  QTest::newRow("left as it was")<<QString()<<false;
  QTest::newRow("new chord, saved while the field waits")<<"Ctrl+Alt+Shift+F4"<<true;
  QTest::newRow("new chord, saved afterwards")<<"Ctrl+Alt+Shift+F4"<<false;
 }
 void aWaitingFieldLosesNoHotkey(){
  QFETCH(QString,chord);QFETCH(bool,savedWhileWaiting);
  LabwcBridgeBackend backend(nullptr,dir_->path());
  QHash<QString,QString> hotkeys{{"region","Ctrl+Alt+Shift+F2"},{"window","Ctrl+Alt+Shift+F3"}};
  backend.bind(hotkeys);
  PUTGD_TRY_COMPARE(shown(backend,"region"),QString("bound Ctrl+Alt+Shift+F2"));
  PUTGD_TRY_COMPARE(shown(backend,"window"),QString("bound Ctrl+Alt+Shift+F3"));
  PUTGD_TRY_VERIFY(!backend.busy());

  bool waiting=false;backend.setPaused(true,[&](Error error){waiting=!error;});
  PUTGD_TRY_VERIFY(waiting);
  QVERIFY(noKeyLeft());
  const auto save=[&]{if(!chord.isEmpty()){hotkeys["region"]=chord;backend.bind(hotkeys);}};
  if(savedWhileWaiting)save();
  backend.setPaused(false,{});
  if(!savedWhileWaiting)save();
  const QString region="bound "+hotkeys.value("region");
  PUTGD_TRY_VERIFY(!backend.busy());
  PUTGD_TRY_COMPARE(shown(backend,"region"),region);
  PUTGD_TRY_COMPARE(shown(backend,"window"),QString("bound Ctrl+Alt+Shift+F3"));

  // A key taken away in Budgie Control Center still counts as removed, and stays so after another wait.
  const auto gsettings=[](const QStringList& arguments){return QProcess::execute("gsettings",arguments)==0;};
  QVERIFY(gsettings({"set","org.buddiesofbudgie.settings-daemon.plugins.media-keys","custom-keybindings",LabwcBridgeBackend::strv({LabwcBridgeBackend::pathFor("region")})}));
  PUTGD_TRY_COMPARE(shown(backend,"window"),QString("removed "));
  waiting=false;backend.setPaused(true,[&](Error error){waiting=!error;});
  PUTGD_TRY_VERIFY(waiting);
  backend.setPaused(false,{});
  PUTGD_TRY_VERIFY(!backend.busy());
  PUTGD_TRY_COMPARE(shown(backend,"region"),region);
  QCOMPARE(shown(backend,"window"),QString("removed "));
 }
 // Someone who sets one hotkey after the other clicks the next field while the last one is still being written.
 void aFieldClickedWhileHotkeysAreWrittenLosesNone(){
  qputenv("FAKE_GSETTINGS_DELAY","0.05");
  LabwcBridgeBackend backend(nullptr,dir_->path());
  backend.bind({{"region","Ctrl+Alt+Shift+F2"},{"window","Ctrl+Alt+Shift+F3"}});
  // The first key is written; the second one and the list of both, which brings them into rc.xml, are still to come.
  const auto firstWritten=[&]{QFile store(dir_->filePath("store"));return store.open(QIODevice::ReadOnly)&&store.readAll().contains("F2");};
  PUTGD_TRY_VERIFY(firstWritten());
  backend.setPaused(true,{});
  PUTGD_TRY_VERIFY(!backend.busy());
  QVERIFY(noKeyLeft());
  backend.setPaused(false,{});
  PUTGD_TRY_COMPARE(shown(backend,"region"),QString("bound Ctrl+Alt+Shift+F2"));
  PUTGD_TRY_COMPARE(shown(backend,"window"),QString("bound Ctrl+Alt+Shift+F3"));
 }
};
QTEST_GUILESS_MAIN(BudgieHotkeysTest)
#include "test_budgie_hotkeys.moc"
