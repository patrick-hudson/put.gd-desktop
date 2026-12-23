#include "fixtures/U2Fixtures.h"
#include "fixtures/Waits.h"
#include "ui/NativeTray.h"
#include "ui/TrayController.h"
#include <QTest>
using namespace putgd;using namespace putgd::test;

// A desktop whose selector needs no pixels, as on Plasma: what the picture is read from waits for the hold.
class HoldingSource final:public SourceAdapter {
public:
 bool holds=true;int started=0,read=0;
 QJsonObject capabilities()const override{return {{"region",true},{"monitor",true}};}
 bool holdsPixels()const override{return holds;}
 void acquire(const QString&,const ResourceLimits&,std::function<void(PayloadResult)> done)override{
  ++started;
  const auto picture=[this,done=std::move(done)]{++read;done({{},{"cancelled","Synthetic end",{}}});};
  if(pixelsHeld())afterHold(picture);else picture();
 }
 quint64 clipboardRevision()const override{return 0;}
 void cancelAcquisition()override{}
 void copy(const CopyPayload&,std::function<void(Error)> done)override{done({});}
};
class TrayCapture final:public QObject {
 Q_OBJECT
private slots:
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
  QElapsedTimer click;click.start();
  emit native->menuClosed();emit native->actionActivated(action,{});
  if(atOnce){PUTGD_TRY_COMPARE(source.started,1);QCOMPARE(source.read,0);}
  else QCOMPARE(source.started,0);
  PUTGD_TRY_COMPARE(source.read,1);
  QVERIFY2(click.elapsed()>=400,qPrintable(QString::number(click.elapsed())));
  QCOMPARE(source.started,1);
  operations.shutdown();
 }
};
QTEST_GUILESS_MAIN(TrayCapture)
#include "test_tray_capture.moc"
