// Settings edits survive quit and close, and a capture started from Settings
// never photographs a credential the user is typing.
#include "ui/UiApplicationController.h"
#include "ui/ClosingFade.h"
#include "ui/PopupBlank.h"
#include "ui/MainWindow.h"
#include "ui/SettingsWindow.h"
#include "core/CommandText.h"
#include <QCheckBox>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFile>
#include <QMenu>
#include <QRadioButton>
#include <optional>
#include "ui/AboutWindow.h"
#include "fixtures/ControlDevice.h"
#include "fixtures/UiSessionFixture.h"
#include <QAction>
#include <QApplication>
#include <QJsonDocument>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include "ui/Theme.h"
#include <QToolButton>
#include <QStyleOptionToolButton>
#include "ui/Ui.h"
#include "ui/ScreenFit.h"
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QWindow>
#include "fixtures/Waits.h"
using namespace putgd;using namespace putgd::test;
static MainWindow* mainWindow(){MainWindow* window=nullptr;for(auto* widget:QApplication::topLevelWidgets())if(auto* candidate=qobject_cast<MainWindow*>(widget))window=candidate;return window;}
static QToolButton* railButton(MainWindow* window,const QString& action){for(auto* candidate:window->findChildren<QToolButton*>("captureActionButton"))if(candidate->property("captureAction")==action)return candidate;return nullptr;}
class UiApplicationTest:public QObject {
 Q_OBJECT
private slots:
 void trayUploadStartsVisibleAndKeepsRising(){
  // Some hosts take the first IconPixmap. The replay checks for an exact
  // opaque upload pixel in every size, even at the 10% starting level.
  QCOMPARE(IconArt::trayPixelSizes[0],24);
  for(bool light:{false,true}){
   const auto& t=Theme::trayTints(light);
   for(int recording:{0,1,2})for(int size:IconArt::trayPixelSizes){
    QImage previous;
    int filled=0;
    for(int percent:{10,20,30,40,50,75,100}){
     const auto frame=IconArt::liftTrayAtSize({t.process,percent,recording},size);
     int pixels=0;
     for(int y=0;y<size;++y)for(int x=0;x<size;++x)
      if(frame.pixel(x,y)==t.upload.rgba())++pixels;
     QVERIFY(pixels>0);
     QVERIFY(pixels>=filled);
     QVERIFY(frame!=previous);
     previous=frame;filled=pixels;
    }
   }
  }
 }
 void traySuppliesNativePanelFrames(){
  const auto& t=Theme::trayTints(false);
  using G=IconArt::TrayGlyph;
  QList<IconArt::TrayIcon> states{{t.idle,-1,1},{t.idle,-1,2},{t.error,-2}};
  for(auto glyph:{G::Mark,G::Turkey,G::Tree}){
   states.append({t.idle,-1,0,glyph});
   states.append({t.process,50,0,glyph});
   states.append({t.upload,-1,0,glyph,true});
  }
  for(const auto& state:states){
   const auto icon=Ui::trayIcon(state);
   for(int size:{16,22,24,48,72}){
    const QSize frame(size,size);
    QVERIFY(icon.availableSizes().contains(frame));
    const auto expected=QPixmap::fromImage(IconArt::liftTrayAtSize(state,size));
    QCOMPARE(icon.pixmap(frame,1.0).toImage(),expected.toImage());
   }
  }
 }
 // #3183: where Return presses the focused button, it still closes About, also when the window opens again.
 void aboutOpensWithCloseFocused(){
  AboutWindow about(QJsonObject{});about.show();QVERIFY(about.focusWidget());QCOMPARE(about.focusWidget()->objectName(),QString("closeAbout"));
  about.findChild<QToolButton*>("buildDetails")->setFocus();about.close();about.show();QCOMPARE(about.focusWidget()->objectName(),QString("closeAbout"));
 }
 // A capture started from the rail saves the open edits first and hides every
 // put.gd window for a screen action, so none of them lands in the image.
 void railActionsFlushSettingsAndHideScreenWindowsBeforeDispatch_data(){QTest::addColumn<QString>("action");for(const auto& name:Settings::actionNames())QTest::newRow(qPrintable(name))<<name;}
 void railActionsFlushSettingsAndHideScreenWindowsBeforeDispatch(){
  QFETCH(QString,action);QTemporaryDir dir;SettingsService settings(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(settings.save(Settings::developmentTemplate(),{}));CredentialStore secrets;UiSessionFixture fixture(settings,secrets);fixture.client.replyDelayMs["settings.save"]=300;
  ControlDevice device;UiControl control(device);UiApplicationController controller(fixture.session,control,{});device.send("activate",{{"view","settings"}});device.send("activate",{{"view","about"}});MainWindow* window=mainWindow();AboutWindow* about=nullptr;for(auto* widget:QApplication::topLevelWidgets())if(auto* candidate=dynamic_cast<AboutWindow*>(widget))about=candidate;QVERIFY(window&&about);
  const auto output=dir.filePath("saved-before-rail");window->findChild<QLineEdit*>("archiveRoot")->setText(output);int invoked=0;bool mainVisible=false,aboutVisible=false;double mainOpacity=1,aboutOpacity=1;QString savedAtInvocation;
  // The synthetic rejection keeps the fixture from capturing anything.
  fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject&){if(method!="action.invoke")return;++invoked;mainVisible=window->isVisible();aboutVisible=about->isVisible();mainOpacity=window->windowOpacity();aboutOpacity=about->windowOpacity();savedAtInvocation=settings.document()["archive"].toObject()["root"].toString();fixture.client.failOnce[method]={"fixture_capture_rejected","Synthetic rejection",{}};};
  auto* button=railButton(window,action);QVERIFY(button);button->click();PUTGD_TRY_COMPARE(invoked,1);QCOMPARE(savedAtInvocation,output);QCOMPARE(mainVisible,action=="clipboard");QCOMPARE(aboutVisible,action=="clipboard");
  // Transparent before they hide: a desktop that fades a closed window has nothing to show (#3076).
  QCOMPARE(mainOpacity,action=="clipboard"?1.0:0.0);QCOMPARE(aboutOpacity,action=="clipboard"?1.0:0.0);
  PUTGD_TRY_VERIFY(window->isVisible()&&about->isVisible());QCOMPARE(window->windowOpacity(),1.0);QCOMPARE(about->windowOpacity(),1.0);
 }
 // Plasma fades a closed window, and a closed menu for longer, at the speed set in its settings (#3076).
 void plasmaCapturesWaitForTheClosedWindowAndMenu_data(){
  QTest::addColumn<QString>("speed");QTest::addColumn<QString>("menu");QTest::addColumn<int>("least");QTest::addColumn<int>("most");
  QTest::newRow("window")<<"1"<<QString()<<225<<5000;
  QTest::newRow("window, slower animations")<<"2"<<QString()<<400<<5000;
  QTest::newRow("menu, until nothing of it is left")<<"1"<<QString("fades")<<500<<5000;
  // Drawn empty before it closes, it leaves nothing to wait for: only the window's 434 ms (#3293).
  QTest::newRow("menu drawn empty first, slower animations")<<"2"<<QString("empty")<<400<<900;
  // One that went away without its empty frame keeps the whole wait.
  QTest::newRow("menu never drawn empty, slower animations")<<"2"<<QString("hidden")<<950<<5000;
 }
 void plasmaCapturesWaitForTheClosedWindowAndMenu(){
  QFETCH(QString,speed);QFETCH(QString,menu);QFETCH(int,least);QFETCH(int,most);
  PopupBlank::setOverride(menu=="fades"||menu.isEmpty()?-1:1);const auto ask=qScopeGuard([]{PopupBlank::setOverride(0);});
  QTemporaryDir dir;QFile kde(dir.filePath("kdeglobals"));QVERIFY(kde.open(QIODevice::WriteOnly));kde.write("[KDE]\nAnimationDurationFactor="+speed.toUtf8()+"\n");kde.close();
  // Only these settings, not the ones of the machine it runs on.
  const QList<QPair<const char*,QByteArray>> environment{{"XDG_CURRENT_DESKTOP","KDE"},{"XDG_CONFIG_HOME",dir.path().toUtf8()},{"XDG_CONFIG_DIRS",dir.path().toUtf8()}};
  QList<QPair<const char*,std::optional<QByteArray>>> before;for(const auto& [name,value]:environment){before.append({name,qEnvironmentVariableIsSet(name)?std::optional(qgetenv(name)):std::nullopt});qputenv(name,value);}
  const auto restore=qScopeGuard([&]{for(const auto& [name,value]:before)if(value)qputenv(name,*value);else qunsetenv(name);});
  SettingsService settings(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(settings.save(Settings::developmentTemplate(),{}));CredentialStore secrets;UiSessionFixture fixture(settings,secrets);
  ControlDevice device;UiControl control(device);UiApplicationController controller(fixture.session,control,{});device.send("activate",{{"view","history"}});
  auto* window=mainWindow();QVERIFY(window);
  QElapsedTimer closed;qint64 waited=-1;
  fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject&){if(method!="action.invoke")return;waited=closed.elapsed();fixture.client.failOnce[method]={"fixture_capture_rejected","Synthetic rejection",{}};};
  // A menu made on demand, as History's row menu is.
  QMenu rows(window);rows.addAction("Synthetic row");
  if(!menu.isEmpty()){rows.popup(window->mapToGlobal(QPoint(40,40)));QVERIFY(putgd::test::waitForWindowExposed(&rows));}
  const auto drawn=[&]{return rows.grab().toImage().pixelColor(rows.width()/2,2).alpha();};
  if(menu=="empty"){
   QCOMPARE(drawn(),255);rows.close();QCOMPARE(drawn(),0);
   // The same menu opened again is drawn as before.
   rows.popup(window->mapToGlobal(QPoint(40,40)));QVERIFY(putgd::test::waitForWindowExposed(&rows));QCOMPARE(drawn(),255);
  }
  closed.start();if(menu=="hidden")rows.hide();else rows.close();
  emit window->actionRequested("monitor");
  PUTGD_TRY_VERIFY(waited>=0);QVERIFY2(waited>=least&&waited<=most,qPrintable(QString("captured %1 ms after closing").arg(waited)));
 }
 // Hyprland says how long it fades a closed menu and window; what has no time of its own takes its parent's (#3076).
 void hyprlandCapturesWaitForItsOwnFades_data(){
  QTest::addColumn<QByteArray>("animations");QTest::addColumn<QByteArray>("enabled");QTest::addColumn<int>("menu");QTest::addColumn<int>("window");
  const auto one=[](const char* name,double speed,bool on=true){return QJsonObject{{"name",name},{"overridden",speed>0},{"enabled",on},{"speed",speed}};};
  const auto list=[](const QJsonArray& animations){return QJsonDocument(QJsonArray{animations,QJsonArray{}}).toJson(QJsonDocument::Compact);};
  const QJsonArray omarchy{one("global",8),one("fade",2.42),one("fadeOut",1.17),one("fadePopups",0),one("fadePopupsOut",0),one("windows",3.03),one("windowsOut",1.19)};
  const int frame=closingfade::frameMarginMs;
  QTest::newRow("Omarchy")<<list(omarchy)<<QByteArray(R"({"option":"animations:enabled","bool":true})")<<242+frame<<303+frame;
  QTest::newRow("nothing configured")<<list({one("global",0),one("fade",0),one("fadeOut",0),one("windowsOut",0)})<<QByteArray(R"({"int":1})")<<800+frame<<800+frame;
  QTest::newRow("menus without a fade")<<list({one("global",8),one("fadePopupsOut",1,false),one("fadeOut",3),one("windowsOut",1),one("windowsMove",2)})<<QByteArray(R"({"bool":true})")<<frame<<300+frame;
  // The others move into a closed window's place for as long as "windows" says when "windowsMove" says nothing (#3396).
  const QJsonArray timed{one("global",10),one("fade",3.03),one("fadeOut",1.46),one("windows",4.79),one("windowsOut",1.49),one("windowsMove",0)};
  QTest::newRow("neighbours that move for as long as windows do")<<list(timed)<<QByteArray(R"({"bool":true})")<<303+frame<<479+frame;
  QTest::newRow("neighbours with a time of their own")<<list({one("global",10),one("fade",3.03),one("fadeOut",1.46),one("windows",4.79),one("windowsOut",1.49),one("windowsMove",6)})<<QByteArray(R"({"bool":true})")<<303+frame<<600+frame;
  // Hyprland 0.57's example configuration: a spring doesn't move for as long as its speed says.
  auto spring=one("windows",4.79);spring["bezier"]="spring:easy";
  QTest::newRow("neighbours on a spring")<<list({one("global",10),one("fade",3.03),one("fadeOut",1.46),spring,one("windowsOut",1.49),one("windowsMove",0)})<<QByteArray(R"({"bool":true})")<<303+frame<<800+frame;
  QTest::newRow("neighbours that jump")<<list({one("global",10),one("fade",3.03),one("fadeOut",1.46),one("windows",4.79),one("windowsOut",1.49),one("windowsMove",6,false)})<<QByteArray(R"({"bool":true})")<<303+frame<<149+frame;
  QTest::newRow("animations off")<<list(omarchy)<<QByteArray(R"({"bool":false})")<<frame<<frame;
  QTest::newRow("slower than any wait")<<list({one("global",1e9)})<<QByteArray(R"({"bool":true})")<<closingfade::longestFadeMs<<closingfade::longestFadeMs;
  QTest::newRow("no answer")<<QByteArray()<<QByteArray()<<closingfade::unknownFadeMs<<0;
  QTest::newRow("an option it doesn't know")<<list(omarchy)<<QByteArray("no such option")<<closingfade::unknownFadeMs<<0;
  QTest::newRow("no time given")<<list({QJsonObject{{"name","global"},{"overridden",true},{"enabled",true}}})<<QByteArray(R"({"bool":true})")<<closingfade::unknownFadeMs<<0;
 }
 void hyprlandCapturesWaitForItsOwnFades(){
  QFETCH(QByteArray,animations);QFETCH(QByteArray,enabled);
  closingfade::FadeInputs in;in.desktop="Hyprland";closingfade::readHyprland(in,animations,enabled);
  QTEST(closingfade::fade(in).ms,"menu");QTEST(closingfade::windowFade(in).ms,"window");
 }
 // #3856, #3857: closed notification banners wait for each desktop's actual popup/layer fade,
 // follow animation speed settings, and stay within the 600 ms firm upper limit.
 void notificationBannerFadeFollowsDesktopAnimations(){
  const int frame=closingfade::frameMarginMs;
  const int plasmaMin=closingfade::plasmaPopupCloseMs+frame;
  // KDE Plasma: default KWin fadingpopups OutQuart visible threshold + plasmashell teardown, capped at 600 ms.
  {
   closingfade::FadeInputs kde;kde.desktop="KDE";
   const auto normal=closingfade::notificationFade(kde,"Plasma");
   QCOMPARE(normal.source,QString("kwin-fadingpopups"));
   QVERIFY2(normal.ms>=500&&normal.ms<=closingfade::maxBannerFadeMs,qPrintable(QString::number(normal.ms)));
   kde.kdeAnimationFactor="0.5";
   const auto fast=closingfade::notificationFade(kde,"Plasma");
   QVERIFY2(fast.ms>plasmaMin&&fast.ms<normal.ms,qPrintable(QString::number(fast.ms)));
   kde.kdeAnimationFactor="4";
   QCOMPARE(closingfade::notificationFade(kde,"Plasma").ms,closingfade::maxBannerFadeMs);
   kde.kdeAnimationFactor="0";
   QCOMPARE(closingfade::notificationFade(kde,"Plasma").ms,plasmaMin);
   kde.kdeAnimationFactor="1";kde.kwinFadingPopups="false";
   QCOMPARE(closingfade::notificationFade(kde,"Plasma").ms,plasmaMin);
  }
  // Hyprland: layersOut / fadeLayersOut on mako, quickshell card fade, animations off, slow capped at 600 ms.
  {
   const auto one=[](const char* name,double speed,bool on=true){return QJsonObject{{"name",name},{"overridden",speed>0},{"enabled",on},{"speed",speed}};};
   const auto list=[](const QJsonArray& a){return QJsonDocument(QJsonArray{a,QJsonArray{}}).toJson(QJsonDocument::Compact);};
   const QJsonArray nixos{one("global",10),one("fade",3.03),one("layers",3.81),one("layersOut",1.5),one("fadeLayersOut",1.39)};
   closingfade::FadeInputs hypr;hypr.desktop="Hyprland";
   closingfade::readHyprland(hypr,list(nixos),QByteArray(R"({"bool":true})"));
   QCOMPARE(closingfade::notificationFade(hypr,"mako").ms,150+frame);
   QCOMPARE(closingfade::notificationFade(hypr,"quickshell").ms,200+frame);
   closingfade::FadeInputs off;off.desktop="Hyprland";
   closingfade::readHyprland(off,list(nixos),QByteArray(R"({"bool":false})"));
   QCOMPARE(closingfade::notificationFade(off,"mako").ms,frame);
   closingfade::FadeInputs slow;slow.desktop="Hyprland";
   closingfade::readHyprland(slow,list({one("global",10),one("layersOut",12)}),QByteArray(R"({"bool":true})"));
   QCOMPARE(closingfade::notificationFade(slow,"mako").ms,closingfade::maxBannerFadeMs);
   closingfade::FadeInputs silent;silent.desktop="Hyprland";
   QCOMPARE(closingfade::notificationFade(silent,"mako").ms,closingfade::unknownFadeMs);
  }
  // GNOME fallback keeps the 1-frame settle from #3763.
  {
   closingfade::FadeInputs gnome;gnome.desktop="GNOME";
   QCOMPARE(closingfade::notificationFade(gnome,"gnome-shell").ms,frame);
  }
 }
 void silverMainCaptureFollowsTheSavedChoice(){
  QTemporaryDir dir;
  SettingsService settings(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=Settings::developmentTemplate();
  auto archive=doc["archive"].toObject();archive["keepUploads"]=true;doc["archive"]=archive;
  auto actions=doc["actions"].toObject();
  auto edit=actions["edit"].toObject();edit["destination"]="local";edit["profileId"]=QJsonValue::Null;
  actions["edit"]=edit;doc["actions"]=actions;
  QVERIFY(settings.save(doc,{}));
  CredentialStore secrets;UiSessionFixture fixture(settings,secrets);
  MainWindow window(fixture.session);window.navigate("settings");window.show();
  QVERIFY(window.settings()->showPage("Capture"));
  auto* combo=window.findChild<QComboBox*>("mainCaptureAction");
  QVERIFY(combo);QCOMPARE(combo->currentData().toString(),QString("region"));
  QSignalSpy requests(&window,&MainWindow::actionRequested);
  for(const QString id:{"edit","window","monitor","desktop","scroll","region"}){
   combo->setCurrentIndex(combo->findData(id));
   PUTGD_TRY_COMPARE(Settings::fromValidated(settings.document()).mainCaptureAction,id);
   auto* lead=railButton(&window,id);QVERIFY(lead);
   PUTGD_TRY_VERIFY(lead->isVisible()&&lead->property("inlineOutput").isValid());
   QCOMPARE(lead->property("inlineOutput").toString(),commandtext::outputName(settings.document(),Settings::effectiveAction(settings.document(),id)));
   lead->click();QCOMPARE(requests.size(),1);QCOMPARE(requests.takeFirst().first().toString(),id);
   QVERIFY(lead->menu());
   auto* sources=window.findChild<QMenu*>("editSourceMenu");QVERIFY(sources);
   bool inMenu=false;
   for(auto* row:lead->menu()->actions())if(row->menu()==sources&&row->isVisible())inMenu=true;
   QCOMPARE(inMenu,id=="edit");
   if(id!="edit"){
    auto* secondary=railButton(&window,"edit");
    QCOMPARE(secondary->menu(),sources);
    QVERIFY(secondary->property("uiAttachedChevron").toBool());
   }
   int alternatives=0;
   for(auto* row:lead->menu()->actions()){
    if(!row->isVisible()||!Settings::mainCaptureChoices().contains(row->data().toString()))continue;
    QVERIFY(row->data()!=id);++alternatives;
    row->trigger();QCOMPARE(requests.size(),1);QCOMPARE(requests.takeFirst().first().toString(),row->data().toString());
   }
   QCOMPARE(alternatives,5);
   QCOMPARE(combo->currentData().toString(),id);
  }
 }
 void silverKeepsTheMenuTargetsBesideTheirActions(){
  QTemporaryDir dir;
  SettingsService settings(dir.filePath("config.json"),[](auto,auto){return Error{};});
  QVERIFY(settings.save(Settings::developmentTemplate(),{}));
  CredentialStore secrets;UiSessionFixture fixture(settings,secrets);
  MainWindow window(fixture.session);window.show();
  auto* capture=railButton(&window,"region");auto* edit=railButton(&window,"edit");
  QVERIFY(capture&&edit);
  for(int width:{1440,1060,1440}){
   window.resize(width,800);
   PUTGD_TRY_VERIFY(edit->geometry().left()-capture->geometry().right()-1>=Ui::space(Ui::Space::m));
   for(const auto& id:{"edit","text","clipboard","album"}){
    auto* button=railButton(&window,id);
    QVERIFY(button&&button->isVisible()&&button->menu());
    QStyleOptionToolButton option;
    option.initFrom(button);
    option.features=QStyleOptionToolButton::MenuButtonPopup|QStyleOptionToolButton::HasMenu;
    option.subControls=QStyle::SC_ToolButton|QStyle::SC_ToolButtonMenu;
    auto* style=button->style();
    const auto arrow=style->subControlRect(QStyle::CC_ToolButton,&option,QStyle::SC_ToolButtonMenu,button);
    QVERIFY(arrow.width()>=Ui::scaled(24));
    QCOMPARE(style->hitTestComplexControl(QStyle::CC_ToolButton,&option,arrow.center(),button),QStyle::SC_ToolButtonMenu);
    QCOMPARE(style->hitTestComplexControl(QStyle::CC_ToolButton,&option,QPoint(arrow.left()-1,arrow.center().y()),button),QStyle::SC_ToolButton);
   }
  }
 }
 // #3042: opened wider than a small screen, the window's close button was on the next monitor or nowhere. It opens
 // within the screen's room (1280x720, 1366x768 and 1280x720 at 125% and 150%), with every command inside it.
 void openingSizeFitsASmallScreen_data(){
  QTest::addColumn<QSize>("room");
  for(const auto& room:{QSize(1256,632),QSize(1342,680),QSize(1000,488),QSize(829,392)})QTest::addRow("%dx%d",room.width(),room.height())<<room;
 }
 void openingSizeFitsASmallScreen(){
  QFETCH(QSize,room);QTemporaryDir dir;SettingsService settings(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(settings.save(Settings::developmentTemplate(),{}));CredentialStore secrets;UiSessionFixture fixture(settings,secrets);
  const auto anyScreen=qScopeGuard([]{Ui::setScreenRoomOverride({});});
  Ui::setScreenRoomOverride(room);MainWindow window(fixture.session);window.show();QCOMPARE(window.size(),room);
  for(auto* button:window.findChildren<QToolButton*>("captureActionButton"))PUTGD_TRY_VERIFY(window.rect().contains(QRect(button->mapTo(&window,QPoint()),button->size())));
  // Shown again on the same screen, after a capture say, it keeps the size the person gave it.
  const QSize chosen(room.width()+40,room.height());window.resize(chosen);window.hide();window.show();QCOMPARE(window.size(),chosen);
  // A size saved on a larger screen fits this one; on a larger screen it is whole again.
  Ui::setScreenRoomOverride({1896,1032});MainWindow large(fixture.session);large.resize(1700,1000);large.show();QCOMPARE(large.size(),QSize(1700,1000));const auto saved=large.saveViewState();large.hide();
  Ui::setScreenRoomOverride(room);MainWindow restored(fixture.session);QVERIFY(restored.restoreViewState(saved));restored.show();QCOMPARE(restored.size(),room);large.show();QCOMPARE(large.size(),room);
  large.hide();Ui::setScreenRoomOverride({1896,1032});large.show();QCOMPARE(large.size(),QSize(1700,1000));QCOMPARE(large.minimumSize(),QSize(620,560));
  // The desktop put it on the smaller screen after all.
  Ui::setScreenRoomOverride(room);emit large.windowHandle()->screenChanged(large.screen());QCOMPARE(large.size(),room);
 }
 // #3042: opened on a laptop, moved to a large monitor and closed there, it fits the laptop once that monitor is gone.
 void aWindowFromAnUnpluggedMonitorFitsTheFirstScreenAgain(){
  QTemporaryDir dir;SettingsService settings(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(settings.save(Settings::developmentTemplate(),{}));CredentialStore secrets;UiSessionFixture fixture(settings,secrets);
  const auto anyScreen=qScopeGuard([]{Ui::setScreenRoomOverride({});});const QSize laptop(1256,632);
  Ui::setScreenRoomOverride(laptop);MainWindow window(fixture.session);window.show();QCOMPARE(window.size(),laptop);
  // Past the second in which a change of screen is still the desktop placing the window.
  settle(1050);const auto moved=[&](QSize room){Ui::setScreenRoomOverride(room);emit window.windowHandle()->screenChanged(window.screen());};
  moved({1896,1032});QCOMPARE(window.size(),laptop);window.resize(1700,1000);window.hide();
  moved(laptop);window.show();QCOMPARE(window.size(),laptop);
 }
 // Council 2026-12-02 (amendment 2): Make an album carries the unfinished album's item count, "•" for typed text
 // only, and nothing for an empty draft. A wrong count hides an album someone left unshared, or invents one.
 void albumBadgeCountsTheUnfinishedAlbum(){
  QTemporaryDir dir;SettingsService settings(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(settings.save(Settings::developmentTemplate(),{}));CredentialStore secrets;UiSessionFixture fixture(settings,secrets);
  MainWindow window(fixture.session);auto* album=railButton(&window,"album");QVERIFY(album);
  const auto draft=[&](int rows,bool typed){fixture.session.applySnapshot(QJsonObject{{"pageDraft",QJsonObject{{"revision",double(10+rows*2+typed)},{"rows",rows},{"typed",typed}}}});};
  const auto badge=[&]{return album->property("countBadge").toString();};
  QCOMPARE(badge(),QString());
  draft(4,true);QCOMPARE(badge(),QString("4"));QVERIFY(album->toolTip().contains("4 items"));QVERIFY(album->accessibleDescription().contains("4 items"));
  draft(1,false);QCOMPARE(badge(),QString("1"));QVERIFY(album->toolTip().contains("Unfinished album: 1 item,"));
  draft(0,true);QCOMPARE(badge(),QString("•"));QVERIFY(album->toolTip().contains("Unfinished album"));
  draft(0,false);QCOMPARE(badge(),QString());QVERIFY(!album->toolTip().contains("Unfinished"));
 }
 // A credential typed but not stored yet stays in its window: the screen
 // capture does not start while it could show it.
 void screenRailActionKeepsUnstoredCredentialsInTheirWindow_data(){QTest::addColumn<bool>("cached");QTest::newRow("active-destination")<<false;QTest::newRow("other-destination")<<true;}
 void screenRailActionKeepsUnstoredCredentialsInTheirWindow(){
  QFETCH(bool,cached);QTemporaryDir dir;SettingsService settings(dir.filePath("config.json"),[](auto,auto){return Error{};});auto document=Settings::developmentTemplate();auto profiles=document["profiles"].toArray();auto other=profiles.first().toObject();other["id"]="synthetic-alternate";other["label"]="Synthetic alternate";profiles.append(other);document["profiles"]=profiles;QVERIFY(settings.save(document,{}));CredentialStore secrets;UiSessionFixture fixture(settings,secrets);ControlDevice device;UiControl control(device);UiApplicationController controller(fixture.session,control,{});device.send("activate",{{"view","destinations"}});MainWindow* window=mainWindow();QVERIFY(window);
  auto* secret=window->findChild<QLineEdit*>("credentialSecretKey");secret->setText("synthetic-unfinished-input");if(cached)window->findChild<QListWidget*>("destinationList")->setCurrentRow(1);int invoked=0;fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject&){if(method=="action.invoke")++invoked;};
  auto* button=railButton(window,"region");QVERIFY(button);button->click();PUTGD_COMPARE_STEADY(invoked,0,300);if(cached)window->findChild<QListWidget*>("destinationList")->setCurrentRow(0);QCOMPARE(secret->text(),QString("synthetic-unfinished-input"));
 }
 // Quit saves the finished edits before the resident stops, also while a
 // destination test holds the save back.
 void explicitQuitFlushesFinishedEditsBeforeStoppingTheResident_data(){QTest::addColumn<bool>("setupPending");QTest::newRow("debounce")<<false;QTest::newRow("accepted-setup")<<true;}
 void explicitQuitFlushesFinishedEditsBeforeStoppingTheResident(){
  QFETCH(bool,setupPending);QTemporaryDir dir;SettingsService settings(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(settings.save(Settings::developmentTemplate(),{}));CredentialStore secrets;std::function<void(Error)> complete;UiSessionFixture fixture(settings,secrets,[&](auto,auto,auto reply){complete=reply;});ControlDevice device;UiControl control(device);UiApplicationController controller(fixture.session,control,{});device.send("activate",{{"view","settings"}});MainWindow* window=mainWindow();QVERIFY(window);
  if(setupPending){window->findChild<QPushButton*>("testDestination")->click();PUTGD_TRY_VERIFY(bool(complete));}const auto output=dir.filePath("saved-before-quit");fixture.client.replyDelayMs["settings.save"]=350;bool quit=false;QString savedAtQuit;fixture.server.setUiQuit([&]{quit=true;savedAtQuit=settings.document()["archive"].toObject()["root"].toString();});window->findChild<QLineEdit*>("archiveRoot")->setText(output);window->findChild<QAction*>("quitApplication")->trigger();
  if(setupPending){PUTGD_VERIFY_STEADY(!quit,500);complete({});}PUTGD_TRY_VERIFY(quit);QCOMPARE(savedAtQuit,output);
 }
 // Closing the last window during a destination test waits for its save.
 void finalCloseWaitsForPendingAutosaveDuringAcceptedSetup(){
  QTemporaryDir dir;SettingsService settings(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(settings.save(Settings::developmentTemplate(),{}));CredentialStore secrets;std::function<void(Error)> complete;UiSessionFixture fixture(settings,secrets,[&](auto,auto,auto reply){complete=reply;});ControlDevice device;UiControl control(device);UiApplicationController controller(fixture.session,control,{});device.send("activate",{{"view","settings"}});MainWindow* window=mainWindow();QVERIFY(window);
  window->findChild<QPushButton*>("testDestination")->click();PUTGD_TRY_VERIFY(bool(complete));const auto output=dir.filePath("saved-before-close");window->findChild<QLineEdit*>("archiveRoot")->setText(output);window->close();
  PUTGD_VERIFY_STEADY(device.last("closeRequested").isEmpty(),500);complete({});PUTGD_TRY_COMPARE(settings.document()["archive"].toObject()["root"].toString(),output);
 }
 // #1704: the sequence an agent drives through the resident. A move sent while a label save is
 // held reports saving, quitting waits for the whole queue, and the resident's document has both.
 void agentMoveAndQuitSaveTheWholeQueue(){
  QTemporaryDir dir;SettingsService settings(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto document=Settings::developmentTemplate();auto profiles=document["profiles"].toArray();
  for(const auto* id:{"second","third"}){auto profile=profiles.first().toObject();profile["id"]=id;profile["label"]=QString(id)+" destination";profile["credentials"]=QJsonObject{{"mode","keychain"},{"reference",QString("putgd/")+id}};profiles.append(profile);}
  document["profiles"]=profiles;QVERIFY(settings.save(document,{}));
  CredentialStore secrets;UiSessionFixture fixture(settings,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  ControlDevice device;UiControl control(device);UiApplicationController controller(fixture.session,control,{});device.send("activate",{{"view","settings"}});MainWindow* window=mainWindow();QVERIFY(window);window->navigate("destinations");
  auto* label=window->findChild<QLineEdit*>("destinationLabel");QVERIFY(label);label->setText("Renamed first");QMetaObject::invokeMethod(label,"editingFinished");
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  device.send("command",{{"version",1},{"command","moveDestination"},{"params",QJsonObject{{"direction","up"},{"profileId","third"}}}});
  PUTGD_TRY_VERIFY(!device.last("commandResult").isEmpty());
  const auto moved=device.last("commandResult")["payload"].toObject();
  QVERIFY2(moved["error"].toObject().isEmpty()||moved["error"].toObject()["code"].toString().isEmpty(),qPrintable(QJsonDocument(moved).toJson()));
  QCOMPARE(moved["result"].toObject()["saving"].toBool(),true);
  bool quit=false;QJsonObject atQuit;fixture.server.setUiQuit([&]{quit=true;atQuit=settings.document();});
  emit window->quitRequested();
  PUTGD_VERIFY_STEADY(!quit,500);
  PUTGD_TRY_VERIFY((fixture.client.release(),quit));
  QStringList ids;for(const auto& value:atQuit["profiles"].toArray())ids.append(value.toObject()["id"].toString());
  QCOMPARE(ids,QStringList({"development-s3","third","second"}));
  QCOMPARE(atQuit["profiles"].toArray()[0].toObject()["label"].toString(),QString("Renamed first"));
 }
 // A refused close keeps the window and its draft, sends no unsaved secret
 // to the resident, and a second close can still succeed.
 void closeRejectionRetainsTheDraftAndAllowsRetry(){
  QTemporaryDir dir;SettingsService settings(dir.filePath("config.json"));CredentialStore secrets;UiSessionFixture fixture(settings,secrets);
  ControlDevice device;UiControl control(device);UiApplicationController controller(fixture.session,control,{});
  int exits=0;connect(&controller,&UiApplicationController::exitRequested,this,[&]{++exits;});device.send("activate",{{"view","settings"}});
  MainWindow* window=mainWindow();QVERIFY(window);window->findChild<QLineEdit*>("archiveRoot")->setText("/tmp/retained-draft");
  window->findChild<QLineEdit*>("credentialSecretKey")->setText("synthetic-secret-never-checkpointed");window->close();
  PUTGD_TRY_VERIFY(!device.last("closeRequested").isEmpty());const auto request=device.last("closeRequested");QVERIFY(!device.output.contains("synthetic-secret"));
  device.send("closeRejected",{{"replyTo",request["sequence"]},{"error",QJsonObject{{"code","test_reject"},{"message","Try again"}}}});
  QVERIFY(window->isVisible());QCOMPARE(exits,0);
  QCOMPARE(window->findChild<QLineEdit*>("archiveRoot")->text(),QString("/tmp/retained-draft"));
  for(auto* widget:QApplication::topLevelWidgets())if(auto* message=qobject_cast<QMessageBox*>(widget))message->close();
  QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
  window->close();QVERIFY(device.last("closeRequested")["sequence"]!=request["sequence"]);
  device.send("closeAccepted",{{"replyTo",device.last("closeRequested")["sequence"]}});QCOMPARE(exits,1);
 }
 // #3768: half-tiling put.gd on a laptop display (1280x800 -> 640 wide, 1366x768 -> 683 wide,
 // 1920x1080 -> 960 wide) fits inside the tile with every toolbar button, navigation tab, and
 // window control inside the window rectangle.
 void halfTiledWindowFitsLaptopWidthsWithAllControlsInside_data(){
  QTest::addColumn<QSize>("tile");
  QTest::newRow("half-1280x800")<<QSize(640,760);
  QTest::newRow("half-1366x768")<<QSize(683,720);
  QTest::newRow("half-1920x1080")<<QSize(960,1040);
 }
 void halfTiledWindowFitsLaptopWidthsWithAllControlsInside(){
  QFETCH(QSize,tile);
  QTemporaryDir dir;SettingsService settings(dir.filePath("config.json"),[](auto,auto){return Error{};});
  QVERIFY(settings.save(Settings::developmentTemplate(),{}));
  CredentialStore secrets;UiSessionFixture fixture(settings,secrets);
  MainWindow window(fixture.session);window.show();
  QVERIFY(window.minimumWidth()<=tile.width());
  QVERIFY(window.minimumHeight()<=tile.height());
  for(const QString page:{"history","destinations","settings"}){
   window.navigate(page);
   window.resize(tile);
   PUTGD_TRY_COMPARE(window.size(),tile);
   auto* header=window.findChild<QWidget*>("windowHeader");
   auto* nav=window.findChild<QWidget*>("mainNavigation");
   QVERIFY(header&&nav);
   PUTGD_TRY_VERIFY(window.rect().contains(QRect(header->mapTo(&window,QPoint(0,0)),header->size())));
   PUTGD_TRY_VERIFY(window.rect().contains(QRect(nav->mapTo(&window,QPoint(0,0)),nav->size())));
   for(auto* tool:header->findChildren<QToolButton*>())
    if(tool->isVisibleTo(&window))
     PUTGD_TRY_VERIFY2(window.rect().contains(QRect(tool->mapTo(&window,QPoint(0,0)),tool->size())),
                       qPrintable(QString("%1 on %2 overflowed %3x%4").arg(tool->objectName(),page).arg(tile.width()).arg(tile.height())));
   for(auto* button:window.findChildren<QToolButton*>("captureActionButton"))
    if(button->isVisibleTo(&window))
     PUTGD_TRY_VERIFY2(window.rect().contains(QRect(button->mapTo(&window,QPoint(0,0)),button->size())),
                       qPrintable(QString("capture %1 on %2 overflowed %3x%4").arg(button->property("captureAction").toString(),page).arg(tile.width()).arg(tile.height())));
  }
  // Check page contents at the tile width: History search/filters/details, Destinations title,
  // Settings appearance cards, and Error log search bar must remain readable with no overlap.
  window.navigate("history");
  window.resize(tile);
  PUTGD_TRY_COMPARE(window.size(),tile);
  auto* historySearch=window.findChild<QLineEdit*>("historySearch");
  auto* historyFilter=window.findChild<QToolButton*>("historyFiltersExpanded");
  auto* historyDetails=window.findChild<QToolButton*>("historyDetailsToggle");
  QVERIFY(historySearch&&historyFilter&&historyDetails);
  PUTGD_TRY_VERIFY(historySearch->isVisibleTo(&window)&&historySearch->width()>=120);
  PUTGD_TRY_VERIFY(window.rect().contains(QRect(historySearch->mapTo(&window,QPoint(0,0)),historySearch->size())));
  PUTGD_TRY_VERIFY(window.rect().contains(QRect(historyFilter->mapTo(&window,QPoint(0,0)),historyFilter->size())));
  PUTGD_TRY_VERIFY(window.rect().contains(QRect(historyDetails->mapTo(&window,QPoint(0,0)),historyDetails->size())));

  window.navigate("destinations");
  window.resize(tile);
  PUTGD_TRY_COMPARE(window.size(),tile);
  auto* destLabel=window.findChild<QLineEdit*>("destinationLabel");
  auto* destActions=window.findChild<QWidget*>("destinationHeaderActions");
  auto* destStatus=window.findChild<QWidget*>("destinationHeaderStatus");
  QVERIFY(destLabel&&destActions&&destStatus);
  PUTGD_TRY_VERIFY2(destLabel->width()>=destLabel->fontMetrics().horizontalAdvance(destLabel->text()),
                    qPrintable(QString("destination title '%1' squeezed to %2px at %3x%4").arg(destLabel->text()).arg(destLabel->width()).arg(tile.width()).arg(tile.height())));
  const QRect labelRect(destLabel->mapTo(&window,QPoint(0,0)),destLabel->size());
  const QRect actionsRect(destActions->mapTo(&window,QPoint(0,0)),destActions->size());
  QVERIFY(!labelRect.intersects(actionsRect));
  if(destStatus->isVisibleTo(&window)){
   const QRect statusRect(destStatus->mapTo(&window,QPoint(0,0)),destStatus->size());
   QVERIFY(!labelRect.intersects(statusRect));
   QVERIFY(!statusRect.intersects(actionsRect));
  }

  window.navigate("settings");
  window.resize(tile);
  PUTGD_TRY_COMPARE(window.size(),tile);
  auto* sysCard=window.findChild<QRadioButton*>("schemeCard_system");
  auto* darkCard=window.findChild<QRadioButton*>("schemeCard_dark");
  auto* lightCard=window.findChild<QRadioButton*>("schemeCard_light");
  QVERIFY(sysCard&&darkCard&&lightCard);
  const int cardOverhead=2*Ui::space(Ui::Space::s)+2+Ui::scaled(15)+6;
  for(auto* card:{sysCard,darkCard,lightCard}){
   PUTGD_TRY_VERIFY2(card->width()>=card->fontMetrics().horizontalAdvance(card->text())+cardOverhead,
                     qPrintable(QString("appearance card '%1' elided at %2px (%3x%4)").arg(card->text()).arg(card->width()).arg(tile.width()).arg(tile.height())));
   PUTGD_TRY_VERIFY(window.rect().contains(QRect(card->mapTo(&window,QPoint(0,0)),card->size())));
  }
  const QRect sysRect(sysCard->mapTo(&window,QPoint(0,0)),sysCard->size());
  const QRect darkRect(darkCard->mapTo(&window,QPoint(0,0)),darkCard->size());
  const QRect lightRect(lightCard->mapTo(&window,QPoint(0,0)),lightCard->size());
  QVERIFY(!sysRect.intersects(darkRect)&&!sysRect.intersects(lightRect)&&!darkRect.intersects(lightRect));
  if(tile.width()>=960){
   QCOMPARE(sysRect.top(),darkRect.top());
   QCOMPARE(darkRect.top(),lightRect.top());
  }

  window.showErrorLog({});
  window.resize(tile);
  PUTGD_TRY_COMPARE(window.size(),tile);
  auto* errSearch=window.findChild<QLineEdit*>("errorLogSearch");
  auto* errKind=window.findChild<QComboBox*>("errorLogKind");
  auto* errOpen=window.findChild<QCheckBox*>("errorLogOpenOnly");
  QVERIFY(errSearch&&errKind&&errOpen);
  PUTGD_TRY_VERIFY2(errSearch->width()>=Ui::scaled(180),
                    qPrintable(QString("error log search squeezed to %1px at %2x%3").arg(errSearch->width()).arg(tile.width()).arg(tile.height())));
  const QRect errSearchRect(errSearch->mapTo(&window,QPoint(0,0)),errSearch->size());
  const QRect errKindRect(errKind->mapTo(&window,QPoint(0,0)),errKind->size());
  const QRect errOpenRect(errOpen->mapTo(&window,QPoint(0,0)),errOpen->size());
  QVERIFY(window.rect().contains(errSearchRect)&&window.rect().contains(errKindRect)&&window.rect().contains(errOpenRect));
  QVERIFY(!errSearchRect.intersects(errKindRect)&&!errSearchRect.intersects(errOpenRect)&&!errKindRect.intersects(errOpenRect));
  if(tile.width()>=960){
   QCOMPARE(errKindRect.top(),errSearchRect.top());
  }
 }
 // #3767: on GNOME before the first post-install re-login, put.gd shows the re-login notice
 // inside the main window, and clicking Capture region keeps the window open instead of
 // hiding and closing it onto an empty desktop.
 void gnomeLoginRequiredShowsInWindowBannerAndKeepsMainWindowOpen(){
  struct LoginRequiredSource final:SourceAdapter {
   bool helperReady=false;
   quint64 clipboardRevision()const override{return 1;}
   QJsonObject capabilities()const override{
    const QJsonObject error{{"code","gnome_login_required"},{"message","Log out and back in once to finish setting up put.gd."},{"details",QJsonObject{}}};
    const QJsonObject cap{{"available",helperReady},{"error",helperReady?QJsonValue{}:QJsonValue(error)}};
    return {{"adapter","gnome-wayland"},
            {"helper",QJsonObject{{"available",helperReady},{"error",helperReady?QJsonValue{}:QJsonValue(error)},{"setup",desktopSetup()}}},
            {"capture",QJsonObject{{"region",cap},{"window",cap},{"desktop",cap},{"monitor",cap},{"text",cap},{"copyimage",cap},{"repeat",cap}}}};
   }
   void acquire(const QString&,const ResourceLimits&,std::function<void(PayloadResult)> reply)override{
    reply({{},{"gnome_login_required","Log out and back in once to finish setting up put.gd.",{}}});
   }
   void cancelAcquisition()override{}
   void copy(const CopyPayload&,std::function<void(Error)> reply)override{reply({});}
   QJsonObject desktopSetup()const override{
    if(helperReady)return {{"state","ready"},{"code",""},{"message",""},{"details",QJsonObject{}}};
    return {{"state","login_required"},{"code","gnome_login_required"},{"message","Log out and back in once to finish setting up put.gd."},{"details",QJsonObject{}}};
   }
  };
  QTemporaryDir dir;SettingsService settings(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=Settings::defaults();auto archive=doc["archive"].toObject();archive["keepUploads"]=true;doc["archive"]=archive;
  QVERIFY(settings.save(doc,{}));
  ProviderRegistry registry;LoginRequiredSource source;
  OperationService operations(dir.filePath("data"),settings,registry,source);
  PUTGD_TRY_VERIFY(operations.ready());
  HistoryService history(operations);
  UiSessionFixture fixture(settings,operations,history);
  ControlDevice device;UiControl control(device);UiApplicationController controller(fixture.session,control,{});
  device.send("activate",{{"view","history"}});
  MainWindow* window=mainWindow();QVERIFY(window);
  PUTGD_TRY_VERIFY(window->isVisible());

  // 1. In-window warning banner is shown immediately before clicking anything.
  auto* notice=window->findChild<QWidget*>("desktopSetupNotice");
  auto* noticeText=window->findChild<QLabel*>("desktopSetupNoticeText");
  auto* dismiss=window->findChild<QToolButton*>("dismissDesktopSetupNotice");
  QVERIFY(notice&&noticeText&&dismiss);
  PUTGD_TRY_VERIFY(!notice->isHidden());
  QVERIFY(noticeText->text().contains("Log out and back in once"));

  // 2. Dismissing hides the banner, and clicking Capture region brings it back without hiding/closing MainWindow.
  dismiss->click();
  QVERIFY(notice->isHidden());
  int invoked=0;
  fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject&){if(method=="action.invoke")++invoked;};
  auto* region=railButton(window,"region");QVERIFY(region);
  region->click();
  PUTGD_TRY_VERIFY(!notice->isHidden());
  PUTGD_COMPARE_STEADY(invoked,0,300);
  QVERIFY(window->isVisible());
  QCOMPARE(window->windowOpacity(),1.0);

  // 3. Even if action.invoke is dispatched directly (e.g., race before diagnostics arrived),
  // OperationService refuses synchronously and UiApplicationController restores MainWindow instead of closing it.
  fixture.client.beforeDispatch={};
  int exits=0;connect(&controller,&UiApplicationController::exitRequested,this,[&]{++exits;});
  emit window->actionRequested("region");
  PUTGD_TRY_VERIFY(window->isVisible()&&window->windowOpacity()==1.0);
  QMessageBox* errBox=nullptr;
  PUTGD_TRY_VERIFY([&]{for(auto* w:QApplication::topLevelWidgets())if(auto* m=qobject_cast<QMessageBox*>(w);m&&m->isVisible()){errBox=m;return true;}return false;}());
  QVERIFY(errBox->text().contains("Log out and back in once"));
  errBox->close();
  PUTGD_COMPARE_STEADY(exits,0,300);
  QVERIFY(window->isVisible());
  QVERIFY(device.last("closeRequested").isEmpty());

  // 4. Once GNOME helper becomes ready (after re-login), the banner disappears automatically.
  source.helperReady=true;
  fixture.session.invalidate();
  PUTGD_TRY_VERIFY(notice->isHidden());
 }
 // #3921: closing the main window marks closeRequested with mainClosed, whereas a screen capture closing it does not.
 void mainWindowCloseMarksUserCloseButNotScreenCapture(){
  QTemporaryDir dir;SettingsService settings(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=Settings::defaults();auto archive=doc["archive"].toObject();archive["keepUploads"]=true;doc["archive"]=archive;
  QVERIFY(settings.save(doc,{}));
  CredentialStore secrets;UiSessionFixture fixture(settings,secrets);
  PUTGD_TRY_VERIFY(fixture.operations().ready());
  {
   ControlDevice device;UiControl control(device);UiApplicationController controller(fixture.session,control,{});
   device.send("activate",{{"view","settings"}});
   MainWindow* window=mainWindow();QVERIFY(window);
   PUTGD_TRY_VERIFY(window->isVisible());
   window->close();
   PUTGD_TRY_VERIFY(!device.last("closeRequested").isEmpty());
   QVERIFY(device.last("closeRequested")["payload"].toObject()["mainClosed"].toBool());
   device.send("closeAccepted",{{"replyTo",device.last("closeRequested")["sequence"]}});
  }
  {
   ControlDevice device;UiControl control(device);UiApplicationController controller(fixture.session,control,{});
   device.send("activate",{{"view","settings"}});
   MainWindow* window=mainWindow();QVERIFY(window);
   PUTGD_TRY_VERIFY(window->isVisible());
   emit window->actionRequested("region");
   PUTGD_TRY_VERIFY(!device.last("closeRequested").isEmpty());
   QVERIFY(!device.last("closeRequested")["payload"].toObject()["mainClosed"].toBool());
   device.send("closeAccepted",{{"replyTo",device.last("closeRequested")["sequence"]}});
  }
 }
};
QTEST_MAIN(UiApplicationTest)
#include "test_ui_application.moc"
