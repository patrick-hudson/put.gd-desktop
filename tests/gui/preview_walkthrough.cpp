// Visible, synthetic History and Settings walkthrough. Run with a desktop
// lease for native evidence. Offscreen runs check layout and behavior only.
#include "fixtures/ControlDevice.h"
#include "fixtures/UiSessionFixture.h"
#include "fixtures/Waits.h"
#include "ui/UiApplicationController.h"
#include "ui/MainWindow.h"
#include "ui/HistoryWindow.h"
#include "ui/SettingsWindow.h"
#include "ui/Theme.h"
#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QLabel>
#include <QListView>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QStandardPaths>
#include <QUuid>
using namespace putgd;
using namespace putgd::test;

int main(int argc,char** argv){
 QApplication app(argc,argv);
 const auto args=app.arguments();
 if(args.size()!=3||(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)+"/putgd/session.sock").toUtf8().size()>107)return 2;
 QDir output(args[1]);QTemporaryDir dir;
 if(!dir.isValid()||!output.exists())return 2;
 auto doc=configuration(dir.path(),true);
 auto prefs=doc["preferences"].toObject();prefs["silverUi"]=Theme::silver();doc["preferences"]=prefs;
 SettingsService settings(dir.filePath("config.json"),[](auto,auto){return Error{};});
 if(!settings.save(doc,{}))return 2;
 ProviderRegistry providers;Source source;OperationService operations(dir.filePath("data"),settings,providers,source);
 if(!waitFor([&]{return operations.ready();}))return 2;
 HistoryService history(operations);
 HistoryStore journal(operations.databasePath());
 ArtifactStore cache(dir.filePath("data/artifacts"));
 const auto now=QDateTime::currentDateTimeUtc();
 QString missing;
 for(int i=0;i<8;++i){
  Operation op;op.id=QUuid::createUuid().toString(QUuid::WithoutBraces);op.action="region";op.restore(OperationState::Completed);
  op.settings=settings.snapshot();op.created=now.addSecs(-60*(i+1)).toString(Qt::ISODateWithMs);
  QImage image(1200,720,QImage::Format_RGB32);image.fill(QColor::fromHsv((203+i*34)%360,145,158));
  QPainter painter(&image);painter.setRenderHint(QPainter::Antialiasing);
  painter.setPen(Qt::NoPen);painter.setBrush(QColor(255,244,209));painter.drawEllipse(760-i*75,120,210,210);
  for(int j=0;j<3;++j){
   painter.setBrush(QColor::fromHsv((185+i*34)%360,152,128-25*j));
   painter.drawEllipse(-220+290*j,320+90*j,1400,790);
  }
  painter.end();
  QByteArray png;QBuffer encoded(&png);encoded.open(QIODevice::WriteOnly);if(!image.save(&encoded,"PNG"))return 2;
  OperationItem item;auto& a=item.artifact;a.id=QUuid::createUuid().toString(QUuid::WithoutBraces);
  a.name=QString("Sunset %1.png").arg(i+1);a.mime="image/png";a.category="images";a.bytes=png.size();
  a.sha256=QString::fromLatin1(QCryptographicHash::hash(png,QCryptographicHash::Sha256).toHex());
  a.path=fixture(dir.path(),a.name,png);a.previewPath=cache.preview(a,1073741824,1000000,true);if(a.previewPath.isEmpty())return 2;
  item.uploadStatus="local_only";item.local.status="saved";item.local.path=a.path;
  if(i==7){missing=a.previewPath;if(!QFile::remove(missing)||!QFile::remove(dir.filePath("data/previews/detail/"+a.id+".png")))return 2;}
  op.items={item};if(journal.saveOperation(op))return 2;
 }
 UiSessionFixture fixtureSession(settings,operations,history);ControlDevice device(1<<20);UiControl control(device);
 UiApplicationController controller(fixtureSession.session,control,{});device.send("activate",{{"view","history"}});
 MainWindow* window=nullptr;
 for(auto* top:QApplication::topLevelWidgets())if(auto* main=qobject_cast<MainWindow*>(top))window=main;
 if(!window||!waitFor([&]{return window->windowHandle()&&window->isVisible();}))return 3;
 const bool narrow=args[2]=="narrow";
 Theme::setScheme(narrow?Theme::Scheme::Dark:Theme::Scheme::Light);
 window->resize(narrow?740:1180,740);window->activateWindow();
 const auto shot=[&](const QString& name){
  settle(450);
  return window->grab().save(output.filePath(name+".png"));
 };
 auto* list=window->findChild<QListView*>("historyList");
 if(!list||!waitFor([&]{return list->model()->rowCount()==8;}))return 4;
 list->setCurrentIndex(list->model()->index(0,0));
 for(const auto& view:{"list","gallery","filmstrip"}){
  window->history()->command({{"action","setView"},{"view",view}},[](Error,QJsonObject){});
  if(!shot(view))return 5;
 }
 window->navigate("settings");window->settings()->showPage("Capture");
 auto* manage=window->findChild<QPushButton*>("manageHistoryPreviews");
 if(!manage)return 6;
 const auto reveal=[](QWidget* control){
  for(auto* parent=control->parentWidget();parent;parent=parent->parentWidget())
   if(auto* scroll=qobject_cast<QScrollArea*>(parent))scroll->ensureWidgetVisible(control,20,140);
 };
 reveal(manage);if(!shot("capture"))return 7;
 manage->click();
 auto* scan=window->findChild<QPushButton*>("scanPreviews");
 auto* usage=window->findChild<QLabel*>("previewUsage");
 auto* restore=window->findChild<QPushButton*>("restorePreviews");
 if(!scan||!restore||!usage||!waitFor([&]{return scan->isEnabled()&&!usage->text().isEmpty();}))return 8;
 scan->click();
 if(!waitFor([&]{return restore->isVisible();}))return 9;
 reveal(restore);if(!shot("scan"))return 10;
 restore->click();
 if(!waitFor([&]{return QFileInfo::exists(missing)&&scan->isEnabled()&&!restore->isVisible();}))return 11;
 if(!shot("restored"))return 12;
 return 0;
}
