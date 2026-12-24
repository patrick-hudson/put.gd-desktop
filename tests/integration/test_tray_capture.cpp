#include "fixtures/U2Fixtures.h"
#include "fixtures/Waits.h"
#include "ui/NativeTray.h"
#include "ui/TrayController.h"
#include <QTest>
using namespace putgd;using namespace putgd::test;

// A desktop whose selector needs no pixels, as on Plasma: what the picture is read from waits for the hold.
class HoldingSource final:public SourceAdapter {
public:
 bool holds=true,hidesBanners=false;int started=0,read=0;QElapsedTimer click;qint64 startedAt=-1;
 QJsonObject capabilities()const override{return {{"region",true},{"monitor",true},{"desktop",true}};}
 bool holdsPixels()const override{return holds;}
 bool hidesOwnBanners()const override{return hidesBanners;}
 void acquire(const QString&,const ResourceLimits&,std::function<void(PayloadResult)> done)override{
  ++started;startedAt=click.elapsed();
  const auto picture=[this,done=std::move(done)]{++read;done({{},{"cancelled","Synthetic end",{}}});};
  if(pixelsHeld())afterHold(picture);else picture();
 }
 quint64 clipboardRevision()const override{return 0;}
 void cancelAcquisition()override{runHeldReads();}
 void copy(const CopyPayload&,std::function<void(Error)> done)override{done({});}
};
class TrayCapture final:public QObject {
 Q_OBJECT
private slots:
 // Plasma's own animation settings, not those of the machine that runs this.
 void initTestCase(){
  QVERIFY(home_.isValid());
  for(const char* name:{"HOME","XDG_CONFIG_HOME","XDG_CONFIG_DIRS"})qputenv(name,home_.path().toLocal8Bit());
 }
 void aCancelledCaptureDoesNotWaitForTheMenu(){
  HoldingSource source;source.click.start();source.holdPixels();QString code;
  source.acquire("region",{},[&code](PayloadResult result){code=result.error.code;});
  QCOMPARE(source.read,0);
  source.cancelAcquisition();QCOMPARE(code,QString("cancelled"));
  source.releasePixels();QCOMPARE(source.read,1);
 }
 // #3331: Plasma draws the tray menu and fades it out for half a second. The menu may not be in the picture, but
 // the selector doesn't have to wait for that.
 void aLiveRegionOpensBeforeTheMenuIsGone_data(){
  QTest::addColumn<QString>("action");QTest::addColumn<QString>("mode");QTest::addColumn<bool>("holds");QTest::addColumn<bool>("atOnce");
  QTest::newRow("live region")<<"region"<<"live"<<true<<true;
  QTest::newRow("screenshot first")<<"region"<<"screenshot_first"<<true<<false;
  QTest::newRow("whole monitor")<<"monitor"<<"live"<<true<<false;
  QTest::newRow("a desktop that cannot hold")<<"region"<<"live"<<false<<false;
 }
 void aLiveRegionOpensBeforeTheMenuIsGone(){
  QFETCH(QString,action);QFETCH(QString,mode);QFETCH(bool,holds);QFETCH(bool,atOnce);
  qputenv("XDG_CURRENT_DESKTOP","KDE");
  QTemporaryDir dir;ProviderRegistry registry;SettingsService settings(dir.filePath("config.json"),[&registry](auto id,auto value){return registry.validate(id,value);});
  auto document=configuration(dir.path(),true);auto preferences=document["preferences"].toObject();preferences["regionSelectionMode"]=mode;document["preferences"]=preferences;
  QVERIFY(settings.save(document,{}));
  HoldingSource source;source.holds=holds;
  OperationService operations(dir.filePath("data"),settings,registry,source);
  TrayController tray(operations,[](const QString&){},[]{});
  PUTGD_TRY_VERIFY(operations.ready());
  auto* native=tray.findChild<NativeTray*>();QVERIFY(native);
  emit native->menuShown(true);
  source.click.start();
  emit native->menuClosed();emit native->actionActivated(action,{});
  if(atOnce){PUTGD_TRY_COMPARE(source.started,1);QCOMPARE(source.read,0);}
  PUTGD_TRY_COMPARE(source.read,1);
  QVERIFY2(source.click.elapsed()>=400,qPrintable(QString::number(source.click.elapsed())));
  QVERIFY2(atOnce||source.startedAt>=400,qPrintable(QString::number(source.startedAt)));
  QCOMPARE(source.started,1);
  operations.shutdown();
 }
 // #3763: OperationService's banner gate runs only when the adapter does not hide banners itself,
 // and is skipped immediately when no recent routine banner is open or hidesOwnBanners is true.
 void captureBannerGateRespectsAdapterCapability(){
  QTemporaryDir dir;ProviderRegistry registry;SettingsService settings(dir.filePath("config.json"),[&registry](auto id,auto value){return registry.validate(id,value);});
  QVERIFY(settings.save(configuration(dir.path(),true),{}));
  HoldingSource source;source.holds=false;
  OperationService operations(dir.filePath("data"),settings,registry,source);
  PUTGD_TRY_VERIFY(operations.ready());
  int gateCalls=0;
  std::function<void()> pendingGate;
  operations.setBannerGate([&](const QString& src,std::function<void()> ready){
   ++gateCalls;
   if(src=="desktop"){pendingGate=std::move(ready);return true;}
   return false;
  });

  // Adapter does NOT hide banners -> gate runs and holds acquisition until ready().
  source.hidesBanners=false;
  QString opId;
  operations.invoke("desktop",[&](Error err,QJsonObject res){QVERIFY(!err);opId=res["operationId"].toString();});
  PUTGD_TRY_COMPARE(gateCalls,1);
  QCOMPARE(source.started,0);
  QVERIFY(bool(pendingGate));
  std::exchange(pendingGate,{})();
  PUTGD_TRY_COMPARE(source.started,1);
  PUTGD_TRY_VERIFY(!operations.hasActiveCaptureOrSelection());

  // Adapter DOES hide banners -> gate is bypassed completely.
  source.hidesBanners=true;
  operations.invoke("desktop",[&](Error err,QJsonObject){QVERIFY(!err);});
  PUTGD_TRY_COMPARE(source.started,2);
  QCOMPARE(gateCalls,1);
  operations.shutdown();
 }
private:
 QTemporaryDir home_;
};
QTEST_GUILESS_MAIN(TrayCapture)
#include "test_tray_capture.moc"
