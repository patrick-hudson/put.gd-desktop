#include "core/VersionCount.h"
#include <QJsonDocument>
#include <QTest>
using namespace putgd;
using namespace putgd::version_count;
// The anonymous version count's body: the booleans derived from the local
// record, and the server's rules for them. A wrong flag silently skews the
// public totals, and an extra field would send more than the docs promise.
class VersionCountTest:public QObject {
 Q_OBJECT
 static QJsonObject body(const std::optional<Ping>& ping) {return QJsonDocument::fromJson(ping->body).object();}
 static QJsonObject flags(bool week,bool month,bool isNew,bool updated,bool kept) {return {{"week",week},{"month",month},{"new",isNew},{"updated",updated},{"kept",kept}};}
 static void compareFlags(const QJsonObject& actual,const QJsonObject& expected) {
  for(auto it=expected.begin();it!=expected.end();++it)QVERIFY2(actual[it.key()]==it.value(),qPrintable(it.key()));
 }
 static State sent(const QString& day,const QString& version) {
  const auto date=QDate::fromString(day,Qt::ISODate);return {date,isoWeek(date),month(date),version,true};
 }
private slots:
 void bodyHoldsOnlyTheVersionAndFiveFlags() {
  const auto ping=due({},QDate(2026,12,10),"26.1209.8533-nightly",false);QVERIFY(ping);
  QCOMPARE(body(ping).keys(),QStringList({"kept","month","new","updated","version","week"}));
  QCOMPARE(body(ping)["version"].toString(),QString("26.1209.8533-nightly"));
  QVERIFY(validBody(ping->body));QVERIFY(ping->body.size()<=160);
 }
 void firstEverOnlyWithoutOlderSettings() {
  compareFlags(body(due({},QDate(2026,12,10),"26.1209.8533",false)),flags(true,true,true,false,false));
  // put.gd ran here before this build counted: not a new install.
  compareFlags(body(due({},QDate(2026,12,10),"26.1209.8533",true)),flags(true,true,false,false,false));
 }
 void oncePerUtcDay() {
  QVERIFY(!due(sent("2026-12-10","26.1209.8533"),QDate(2026,12,10),"26.1210.8540",true));
  // Thursday after Wednesday: same week and month, a new version.
  compareFlags(body(due(sent("2026-12-09","26.1209.8533"),QDate(2026,12,10),"26.1210.8540",true)),flags(false,false,false,true,false));
  compareFlags(body(due(sent("2026-12-09","26.1209.8533"),QDate(2026,12,10),"26.1209.8533",true)),flags(false,false,false,false,false));
 }
 void aClockMovedBackSendsNothingAgain() {
  QVERIFY(!due(sent("2026-12-10","26.1209.8533"),QDate(2026,12,9),"26.1209.8533",true));
  QVERIFY(!due(sent("2026-12-10","26.1209.8533"),QDate(2026,11,30),"26.1209.8533",true));
  // A record far in the future came from a wrong clock.
  QVERIFY(due(sent("2027-06-01","26.1209.8533"),QDate(2026,12,10),"26.1209.8533",true));
 }
 void weekAndMonthAreIndependent() {
  // Tuesday 1 December 2026 after Monday 30 November: new month, same ISO week; kept.
  compareFlags(body(due(sent("2026-11-30","26.1129.8000"),QDate(2026,12,1),"26.1129.8000",true)),flags(false,true,false,false,true));
  // Monday 7 December after Sunday 6 December: new week, same month.
  compareFlags(body(due(sent("2026-12-06","26.1129.8000"),QDate(2026,12,7),"26.1129.8000",true)),flags(true,false,false,false,false));
  // Back in February after October: new week and month, not kept.
  compareFlags(body(due(sent("2026-10-20","26.1019.7000"),QDate(2027,2,3),"27.202.9000",true)),flags(true,true,false,true,false));
 }
 void isoWeekCrossesTheYear() {
  QCOMPARE(isoWeek(QDate(2027,1,1)),QString("2026-W53"));QCOMPARE(isoWeek(QDate(2026,12,10)),QString("2026-W50"));
  QCOMPARE(month(QDate(2027,1,1)),QString("2027-01"));
 }
 void developmentVersionsSendNothing() {
  QVERIFY(!due({},QDate(2026,12,10),"26.1209.8533-dev",true));QVERIFY(!due({},QDate(2026,12,10),"0.1.1-nightly.588",true));QVERIFY(!due({},QDate(2026,12,10),"",true));
 }
 void validBodyEnforcesTheRules() {
  const auto make=[](const QJsonObject& extra){QJsonObject value{{"version","26.1209.8533"},{"week",true},{"month",true},{"new",false},{"updated",false},{"kept",false}};
   for(auto it=extra.begin();it!=extra.end();++it)value[it.key()]=it.value();return QJsonDocument(value).toJson(QJsonDocument::Compact);};
  QVERIFY(validBody(make({})));
  QVERIFY(!validBody(make({{"os","linux"}})));
  QVERIFY(!validBody(make({{"version","26.1209.8533; drop"}})));
  QVERIFY(!validBody(make({{"week","yes"}})));
  QVERIFY(!validBody(make({{"new",true},{"updated",true}})));
  QVERIFY(!validBody(make({{"new",true},{"week",false}})));
  QVERIFY(!validBody(make({{"kept",true},{"month",false}})));
  QVERIFY(validBody(make({{"week",false},{"kept",true}})));
 }
 void stateRoundTrips() {
  const auto state=sent("2026-12-10","26.1209.8533");const auto back=State::fromJson(state.toJson());
  QVERIFY(back.known);QCOMPARE(back.day,state.day);QCOMPARE(back.week,state.week);QCOMPARE(back.month,state.month);QCOMPARE(back.version,state.version);
  QVERIFY(!State::fromJson({{"schemaVersion",2}}).known);QVERIFY(!State::fromJson({{"schemaVersion",1},{"day","nonsense"}}).known);
 }
};
QTEST_APPLESS_MAIN(VersionCountTest)
#include "test_version_count.moc"
