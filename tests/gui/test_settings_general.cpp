#include "SettingsGuiFixture.h"
#include "ui/Theme.h"
#include <algorithm>
class SettingsGui:public SettingsGuiFixture {
 Q_OBJECT
private slots:
 void appearanceControlsFollowOneBoundChoice(){
  QTemporaryDir dir;
  SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  MainWindow window(fixture.session);window.navigate("settings");window.show();
  auto* setting=window.findChild<QComboBox*>("appearanceTheme");
  QVERIFY(setting);
  const auto checkThemeRow=[&]{
   QJsonObject page,theme;
   window.settings()->settingsPageCommand({{"action","inspect"},{"page","General"}},[&](Error e,QJsonObject result){QVERIFY(!e);page=result;});
   for(const auto& card:page["cards"].toArray())
    for(const auto& row:card.toObject()["rows"].toArray())
     if(row.toObject()["control"]=="appearanceTheme")theme=row.toObject();
   QCOMPARE(theme["kind"].toString(),QString("choice"));
   QCOMPARE(theme["label"].toString(),QString("Theme"));
   QCOMPARE(theme["value"].toString(),setting->currentText());
   QVERIFY(theme["enabled"].toBool());
  };
  checkThemeRow();
  if(!Theme::silver()){QVERIFY(!setting->isHidden());return;}
  QVERIFY(setting->isHidden());
  auto* dark=window.findChild<QRadioButton*>("schemeCard_dark");
  auto* light=window.findChild<QRadioButton*>("schemeCard_light");
  QVERIFY(dark&&light&&dark->isVisible()&&light->isVisible());
  dark->setFocus();QTest::keyClick(dark,Qt::Key_Space);
  QCOMPARE(setting->currentData().toString(),QString("dark"));
  setting->setCurrentIndex(setting->findData("light"));
  QVERIFY(light->isChecked()&&!dark->isChecked());
  checkThemeRow();
  PUTGD_TRY_COMPARE(service.document()["preferences"].toObject()["appearance"].toObject()["theme"].toString(),QString("light"));
 }
 // Opening Settings on an existing configuration (mixed providers, an action
 // routed to a non-default destination) rewrites nothing: routes stay as saved.
 void openingExistingConfigurationPreservesExactFileAndRoutes(){
  QTemporaryDir dir;
  SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=threeDestinations();auto profiles=doc["profiles"].toArray();
  auto proton=profiles[1].toObject();proton["provider"]="proton-drive";proton["settings"]=ProtonProvider::defaults();profiles[1]=proton;
  auto backblaze=profiles[2].toObject();backblaze["provider"]="backblaze-b2";auto settings=b2::defaults();settings["bucket"]="synthetic-bucket";backblaze["settings"]=settings;profiles[2]=backblaze;
  doc["profiles"]=profiles;
  QVERIFY(service.save(doc,{}));
  QFile file(service.path());QVERIFY(file.open(QIODevice::ReadOnly));const auto bytes=file.readAll();file.close();
  const auto revision=service.revision();
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  int writes=0;
  fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject&){if(method=="settings.save"||method=="settings.patch")++writes;};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  QCOMPARE(window.findChild<QListWidget*>("destinationList")->count(),doc["profiles"].toArray().size());
  const auto state=window.settings()->saveViewState();QVERIFY(!state.contains("stateError"));
  MainWindow reopened(fixture.session);QVERIFY(reopened.settings()->restoreViewState(state));
  fixture.session.invalidate();PUTGD_COMPARE_STEADY(writes,0,650);
  QCOMPARE(writes,0);QCOMPARE(service.document(),doc);QCOMPARE(service.revision(),revision);
  QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),bytes);
 }
 // A configuration written before scroll capture has neither of its preferences. Settings shows
 // their defaults without adding them, so after a saved edit nothing reads as unsaved and an
 // explicit action still runs (f44, nightly 26.1120.5780: Upload clipboard was refused).
 // The status band ends in the same state whether the window opened at a width
 // or was resized to it, either way, and gives way in order: the delay control
 // stays whole, "Settings save automatically" goes before the version, then
 // the output summary shortens (W7 of #1532: with the delay control, a long
 // destination and a full-length version, 1,060 px dropped the version and
 // showed the explanation).
 // Pages are found by their stable key, never by tab or rail text: with every page's tab and
 // rail text changed, showPage, currentPage and ui.settingsPage still find each page by the
 // same key agents send today, so rewording a page can't lose it.
 // Responsive layout (visual-language.md): Settings content follows the window up to one readable
 // column, or two where both fit; a caption never wraps while its row has room; nothing clips or
 // scrolls sideways at the minimum window; in two columns the sections, Tab order and agents read
 // down the left column, then the right. CTest also runs this at 1.5x text.

};
QTEST_MAIN(SettingsGui)
#include "test_settings_general.moc"
