#include "app/VersionCountService.h"
#include "core/Settings.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include "fixtures/Waits.h"
using namespace putgd;
// Records its arguments, prints the canned reply and exits with the canned code.
constexpr auto fakeScript=R"sh(printf '%s\n' "$*" >> "$0.calls"; cat "$0.out"; exit "$(cat "$0.code")")sh";
// The resident's side of the anonymous version count: every switch that must
// stop it, once per UTC day, and only an accepted send recorded. A shell
// script stands in for `putgd-cli --send-version-count`.
class VersionCountServiceTest:public QObject {
 Q_OBJECT
 QTemporaryDir dir;
 QDateTime now=QDateTime::fromString("2026-12-10T12:00:00Z",Qt::ISODate);
 QString fake() const {return dir.filePath("fake");}
 void answer(bool ok){
  QFile out(fake()+".out");QVERIFY(out.open(QIODevice::WriteOnly));
  out.write(QJsonDocument(QJsonObject{{"schemaVersion",1},{"ok",ok},{"result",QJsonObject{}},{"error",ok?QJsonObject{}:QJsonObject{{"code","version_count_unavailable"}}}}).toJson(QJsonDocument::Compact)+"\n");out.close();
  QFile exit(fake()+".code");QVERIFY(exit.open(QIODevice::WriteOnly));exit.write(ok?"0":"1");
 }
 QStringList calls() const {QFile file(fake()+".calls");if(!file.open(QIODevice::ReadOnly))return {};return QString::fromUtf8(file.readAll()).split('\n',Qt::SkipEmptyParts);}
 static update::Build build(const QString& version="26.1209.8533"){
  return update::build(QJsonObject{{"version",version},{"gitCommit","528fe444b0cb0123456789abcdef0123456789ab"},{"dirty",false},{"sourceProvenance","git"}},"appimage",true);
 }
 std::unique_ptr<VersionCountService> service(SettingsService& settings,const update::Build& b=build(),bool built=true){
  auto result=std::make_unique<VersionCountService>(settings,dir.path(),"/bin/sh",true);
  result->setProgram("/bin/sh",{"-c",fakeScript,fake()});result->setBuild(b,built);result->setMachineSwitch(dir.filePath("version-count-off"));result->setClock([this]{return now;});
  return result;
 }
 void configure(SettingsService& settings,bool on){
  auto document=Settings::defaults();auto preferences=document["preferences"].toObject();
  preferences["updates"]=QJsonObject{{"versionCount",on}};document["preferences"]=preferences;
  QVERIFY(settings.save(document,settings.revision()));
 }
private slots:
 void init(){
  QVERIFY(dir.isValid());for(const auto& name:QDir(dir.path()).entryList(QDir::Files))QFile::remove(dir.filePath(name));
  qunsetenv("PUTGD_VERSION_COUNT");answer(true);now=QDateTime::fromString("2026-12-10T12:00:00Z",Qt::ISODate);
 }
 void sendsOncePerUtcDayAndRecordsIt(){
  SettingsService settings(dir.filePath("config.json"));configure(settings,true);
  auto count=service(settings);QSignalSpy sent(count.get(),&VersionCountService::sent);
  count->attempt();PUTGD_TRY_COMPARE(sent.size(),1);
  QCOMPARE(calls().size(),1);QVERIFY(calls().first().startsWith("--send-version-count {"));
  QCOMPARE(count->status()["lastSentDay"].toString(),QString("2026-12-10"));
  count->attempt();PUTGD_COMPARE_STEADY(calls().size(),1,200);
  // A restart the same day reads the record and sends nothing.
  auto again=service(settings);again->start();again->attempt();PUTGD_COMPARE_STEADY(calls().size(),1,200);
  now=now.addDays(1);again->attempt();PUTGD_TRY_COMPARE(calls().size(),2);
 }
 void aRefusedSendIsNotRecorded(){
  SettingsService settings(dir.filePath("config.json"));configure(settings,true);answer(false);
  auto count=service(settings);count->attempt();PUTGD_TRY_COMPARE(calls().size(),1);
  PUTGD_VERIFY_STEADY(count->status()["lastSentDay"].isNull(),100);QVERIFY(!QFile::exists(dir.filePath("version-count.json")));
  answer(true);count->attempt();PUTGD_TRY_COMPARE(calls().size(),2);PUTGD_TRY_COMPARE(count->status()["lastSentDay"].toString(),QString("2026-12-10"));
 }
 void everySwitchStopsIt_data(){
  QTest::addColumn<QString>("reason");
  QTest::newRow("setting")<<"disabled_in_settings";QTest::newRow("environment")<<"disabled_by_environment";
  QTest::newRow("machine switch")<<"disabled_on_this_computer";
  QTest::newRow("build option")<<"disabled_at_build";QTest::newRow("rejected settings")<<"settings_unavailable";QTest::newRow("development build")<<"development_build";
 }
 void everySwitchStopsIt(){
  QFETCH(QString,reason);
  SettingsService settings(dir.filePath("config.json"));configure(settings,reason!="disabled_in_settings");
  if(reason=="disabled_by_environment")qputenv("PUTGD_VERSION_COUNT","0");
  if(reason=="disabled_on_this_computer"){QFile off(dir.filePath("version-count-off"));QVERIFY(off.open(QIODevice::WriteOnly));}
  // An opted-out file that no longer validates must not fall back to the default (on).
  if(reason=="settings_unavailable"){QFile file(dir.filePath("config.json"));QVERIFY(file.open(QIODevice::WriteOnly));file.write("{\"schemaVersion\":1,\"broken\":");file.close();settings.reload();}
  auto count=service(settings,reason=="development_build"?build("26.1209.8533-dev"):build(),reason!="disabled_at_build");
  QVERIFY(!count->enabled());QCOMPARE(count->status()["reason"].toString(),reason);
  count->attempt();PUTGD_VERIFY_STEADY(calls().isEmpty(),200);
 }
};
QTEST_GUILESS_MAIN(VersionCountServiceTest)
#include "test_version_count_service.moc"
