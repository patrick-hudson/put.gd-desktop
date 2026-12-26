#include "putgd/strings/ui.h"
#include "putgd/strings/history.h"
// Synthetic visual verification only. This does not establish desktop support.
#include "fixtures/UiSessionFixture.h"
#include "ui/MainWindow.h"
#include "ui/AboutWindow.h"
#include "ui/HistoryWindow.h"
#include "ui/UiApplicationController.h"
#include "ui/HistoryModel.h"
#include "ui/FileDialog.h"
#include "ui/TrayController.h"
#include "ui/TrayMenu.h"
#include "core/CommandText.h"
#include <QAccessible>
#include <QProcess>
#include <QFileDialog>
#include "fixtures/TrayCatalog.h"
#include "fixtures/CatalogLabels.h"
#include "fixtures/FakeTextBackend.h"
#include "ui/SettingsWindow.h"
#include "ui/ShortcutEditor.h"
#include "app/ErrorLog.h"
#include <QTreeWidget>
#include "platform/HostOpen.h"
#include "storage/proton/ProtonProvider.h"
#include "storage/http/HttpImport.h"
#include "ui/CustomUploaderPanel.h"
#include "ui/SftpPanel.h"
#include "ui/Ui.h"
#include "ui/ActivityStrip.h"
#include "ui/EditorWindow.h"
#include "ui/QrCodeWindow.h"
#include "ui/HistoryDrag.h"
#include "ui/SensitivePrompt.h"
#include "ui/PageComposer.h"
#include "ui/TooLargePrompt.h"
#include "core/QrImage.h"
#include "editor/EditorCommands.h"
#include "app/DiagnosticsBundle.h"
#include <QApplication>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QVBoxLayout>
#include <QContextMenuEvent>
#include <QAbstractSpinBox>
#include <QSpinBox>
#include <QStyleOptionSpinBox>
#include <QComboBox>
#include <QRadioButton>
#include <QCheckBox>
#include <QDateTime>
#include <QDialog>
#include <QPointer>
#include <QDir>
#include <QCryptographicHash>
#include <QRegularExpression>
#include <QSet>
#include <QDirIterator>
#include <QHash>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QListView>
#include <QListWidget>
#include <QPainter>
#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QLineEdit>
#include <QLabel>
#include <QPlainTextEdit>
#include <QMessageBox>
#include <QAction>
#include <memory>
#include <QMenu>
#include <QProgressBar>
#include <QPushButton>
#include <QStandardPaths>
#include <QSystemTrayIcon>
#include <QTabWidget>
#include <QToolButton>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QTimer>
#include <QTest>
#include <algorithm>
#include <atomic>
#include <optional>
#include <thread>
#include <utility>
#include <QScopeGuard>
#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QAbstractSlider>
#include <QShortcut>
#include <QTabBar>
#include <QTextEdit>
#include "fixtures/Waits.h"
#include "ui/Theme.h"
#include "ui/Fonts.h"
#include <QFile>
#include <QScreen>
#include <QWindow>
#ifdef PUTGD_CATALOG_REVIEW
#include "record/ReviewWindow.h"
#include "record/Annotation.h"
#include "record/FilmstripTimeline.h"
#include "fixtures/ReviewLayout.h"
#include "ui/RegionOverlay.h"
#include "ui/CountdownPill.h"
#include "record/Overlays.h"
#include "record/ScrollBar.h"
#endif
using namespace putgd;
using namespace putgd::test;
namespace {
// Text recognition (#1428) as an installed system reports it, whatever the host
// that renders the catalog has: the helper present, English and German data.
void installCatalogText(OperationService& operations){
 auto text=std::make_unique<FakeTextBackend>();
 text->report["languages"]=QJsonArray{QJsonObject{{"id","deu"},{"bytes",1525436},{"kind","system"}},QJsonObject{{"id","eng"},{"bytes",4113088},{"kind","system"}}};
 text->installed={{"deu","system","/usr/share/tesseract-ocr/5/tessdata/deu.traineddata",1525436},{"eng","system","/usr/share/tesseract-ocr/5/tessdata/eng.traineddata",4113088}};
 operations.setTextBackend(std::move(text));
}
// The real build this binary was compiled from (the generated build-info.json),
// not the fixed identity linked for stable renders: the surface driver's live
// gate binds a catalog to that exact commit. Empty when unreadable (refused).
QJsonObject sourceBuild(){QFile file(QStringLiteral(PUTGD_SOURCE_BUILD_INFO));if(!file.open(QIODevice::ReadOnly))return {};return QJsonDocument::fromJson(file.readAll()).object();}
bool checkSteppers(QWidget& window){
 for(auto* spin:window.findChildren<QAbstractSpinBox*>()){
  if(!spin->isVisibleTo(&window)||spin->buttonSymbols()==QAbstractSpinBox::NoButtons)continue;
  QStyleOptionSpinBox option;option.initFrom(spin);option.frame=spin->hasFrame();option.buttonSymbols=spin->buttonSymbols();
  const auto up=spin->style()->subControlRect(QStyle::CC_SpinBox,&option,QStyle::SC_SpinBoxUp,spin);
  const auto down=spin->style()->subControlRect(QStyle::CC_SpinBox,&option,QStyle::SC_SpinBoxDown,spin);
  auto* field=spin->findChild<QLineEdit*>();
  if(up.width()<32||up.height()<32||down.width()<32||down.height()<32||up.intersects(down)||!field||field->width()<field->fontMetrics().horizontalAdvance(field->displayText())+2){qCritical("Stepper does not fit: %s",qPrintable(spin->objectName()));return false;}
 }
 return true;
}
// The private inventory uses the same shards, including the two kinds of
// unsharded child. A misspelt mode or a restricted run must never fall back.
bool inventoryOnly(){
 static const bool enabled=qgetenv("PUTGD_CATALOG_INVENTORY_ONLY")=="1";
 return enabled;
}
bool inventoryRequest(bool merge){
 if(!qEnvironmentVariableIsSet("PUTGD_CATALOG_INVENTORY_ONLY"))return true;
 if(!inventoryOnly())return false;
#ifndef PUTGD_CATALOG_REVIEW
 return false;
#endif
 for(const auto* key:{"PUTGD_CATALOG_HANDSHAKE","PUTGD_CATALOG_BACKDROP","PUTGD_CATALOG_RECORD_ONLY","PUTGD_CATALOG_EDITOR_ONLY"})
  if(qEnvironmentVariableIsSet(key))return false;
 const bool child=qEnvironmentVariableIsSet("PUTGD_CATALOG_INVENTORY_CHILD");
 const bool widths=qEnvironmentVariableIsSet("PUTGD_CATALOG_WIDTHS_ONLY");
 const bool bar=qEnvironmentVariableIsSet("PUTGD_CATALOG_BAR_ONLY");
 const bool parts=qEnvironmentVariableIsSet("PUTGD_CATALOG_PARTS");
 const bool scale=qEnvironmentVariableIsSet("PUTGD_TEXT_SCALE");
 if(merge)return !child&&!parts&&!widths&&!bar&&!scale
  &&(!qEnvironmentVariableIsSet("PUTGD_CATALOG_THEME")||qgetenv("PUTGD_CATALOG_THEME")=="dark")
  &&(!qEnvironmentVariableIsSet("QT_QPA_PLATFORM")||qgetenv("QT_QPA_PLATFORM")=="offscreen");
 if(qgetenv("QT_QPA_PLATFORM")!="offscreen"||qgetenv("PUTGD_CATALOG_THEME")!="dark"
    ||qgetenv("PUTGD_CATALOG_DATA_DIR").isEmpty())return false;
 if(!widths&&!bar)return !child&&!scale&&!qgetenv("PUTGD_CATALOG_PARTS").isEmpty();
 if(parts||widths==bar||qgetenv(widths?"PUTGD_CATALOG_WIDTHS_ONLY":"PUTGD_CATALOG_BAR_ONLY")!="1")return false;
 const auto folder=QFileInfo(qEnvironmentVariable("PUTGD_CATALOG_DATA_DIR")).fileName();
 if(!child||qEnvironmentVariable("PUTGD_CATALOG_INVENTORY_CHILD")!=folder)return false;
 const auto factor=qgetenv("PUTGD_TEXT_SCALE");
 return widths?((folder=="widths"&&factor=="1")||(folder=="widths-large-text"&&factor=="1.5"))
              :(folder=="large-text"&&factor=="1.5");
}
// Sharded renders (#2162). PUTGD_CATALOG_PARTS names the parts of the catalog
// this process keeps; tools/ci/check_catalog_render.py renders the shards in
// parallel and `putgd-ui-catalog --merge` joins them into the render one process
// makes. Every shard builds the same session and main window first. A shard
// keeping any main part runs them all, since each starts from the state the
// one before leaves: a state it does not keep makes the capture's changes
// without its waits, and other files it writes go to a discarded folder. The data
// folder's path shows in some states, and only the shard keeping main-1 has
// the fixed folder, so a state showing it belongs to that shard.
class CatalogShard {
public:
 static const QStringList& order(){static const QStringList parts{"main-1","main-2","main-3","pages","editor","review","about","widths","large-text"};return parts;}
 bool load(){
  const auto value=qEnvironmentVariable("PUTGD_CATALOG_PARTS");if(value.isEmpty())return true;
  active_=true;kept_=value.split(',');
  for(const auto& part:kept_)if(!order().contains(part)||kept_.count(part)!=1){qCritical("Unknown or repeated catalog part: %s",qPrintable(part));return false;}
  root_=qEnvironmentVariable("PUTGD_CATALOG_DATA_DIR");if(root_.isEmpty()){qCritical("A sharded catalog needs PUTGD_CATALOG_DATA_DIR");return false;}
  discard_.emplace();return discard_->isValid();
 }
 bool active()const{return active_;}
 bool failed()const{return failed_;}
 QStringList kept()const{return kept_;}
 bool keeps(const QString& part)const{return !active_||kept_.contains(part);}
 // Enter PART, which starts after CAPTURES; true when this process renders it.
 bool enter(const QString& part,const QJsonArray& captures){
  current_=part;const bool runs=!active_||(part.startsWith("main-")?std::any_of(kept_.begin(),kept_.end(),[](const QString& p){return p.startsWith("main-");}):keeps(part));
  if(runs)starts_.append({part,int(captures.size())});return runs;
 }
 // Whether this process keeps the output named STEM, decided once per stem.
 bool claim(const QString& stem){
  if(!active_)return true;
  if(const auto it=claims_.constFind(stem);it!=claims_.constEnd())return *it;
  bool keep=keeps(current_);
  if(keep!=keeps("main-1")&&showsDataFolder()){
   if(!current_.startsWith("main-")){qCritical("%s shows the catalog data folder; only the shard keeping main-1 has the fixed folder",qPrintable(stem));failed_=true;}
   keep=keeps("main-1");
  }
  claims_.insert(stem,keep);return keep;
 }
 // After a kept capture: a shard without the fixed folder must not have drawn its own.
 bool verify(const QString& stem){
  if(!active_||keeps("main-1")||!showsDataFolder())return true;
  qCritical("%s showed the catalog data folder only after it was claimed; make the state wait until it is settled",qPrintable(stem));
  failed_=true;return false;
 }
 QString path(const QString& output,const QString& file){return QDir(claim(file.section('.',0,0))?output:discard_->path()).filePath(file);}
 QJsonObject tagged(QJsonObject entry)const{if(active_)entry["part"]=current_;return entry;}
 // The shard's own captures, each with its part and place in it, and every
 // part's full sequence, so the merge can order them and check each is kept once.
 void describe(QJsonObject& manifest,const QJsonArray& captures)const{
  QJsonObject sequence;QJsonArray kept;
  for(int s=0;s<starts_.size();++s){
   const auto& [part,start]=starts_[s];const int end=s+1<starts_.size()?starts_[s+1].second:int(captures.size());QJsonArray files;
   for(int i=start;i<end;++i){auto capture=captures[i].toObject();const auto file=capture["file"].toString();files.append(file);
    if(claims_.value(file.section('.',0,0),keeps(part))){capture["part"]=part;capture["index"]=i-start;kept.append(capture);}}
   sequence[part]=files;
  }
  manifest["captures"]=kept;manifest["sequence"]=sequence;
 }
private:
 // A drawn widget of a shown window whose text holds the data folder's path.
 bool showsDataFolder()const{
  for(auto* top:QApplication::topLevelWidgets()){
   if(!top->isVisible())continue;auto widgets=top->findChildren<QWidget*>();widgets.prepend(top);
   for(auto* w:widgets){
    if(!w->isVisible()||w->visibleRegion().isEmpty())continue;QStringList texts{w->windowTitle()};
    if(auto* l=qobject_cast<QLabel*>(w))texts<<l->text();
    else if(auto* e=qobject_cast<QLineEdit*>(w))texts<<e->text()<<e->placeholderText();
    else if(auto* b=qobject_cast<QAbstractButton*>(w))texts<<b->text();
    else if(auto* p=qobject_cast<QPlainTextEdit*>(w))texts<<p->toPlainText();
    else if(auto* t=qobject_cast<QTextEdit*>(w))texts<<t->toPlainText();
    else if(auto* c=qobject_cast<QComboBox*>(w))texts<<c->currentText();
    else if(auto* v=qobject_cast<QAbstractItemView*>(w);v&&v->model()){
     const auto* m=v->model();const auto shown=v->viewport()->rect();
     for(int r=0;r<std::min(m->rowCount(),500);++r)for(int c=0;c<m->columnCount();++c){const auto index=m->index(r,c);if(v->visualRect(index).intersects(shown))texts<<index.data().toString();}
    }
    for(const auto& text:texts)if(text.contains(root_))return true;
   }
  }
  return false;
 }
 bool active_=false,failed_=false;QStringList kept_;QString root_,current_="main-1";
 QList<std::pair<QString,int>> starts_;QHash<QString,bool> claims_;std::optional<QTemporaryDir> discard_;
};
CatalogShard& catalogShard(){static CatalogShard shard;return shard;}
// A shard's digest covers its ordered declarations and exact file bytes.
// The wrapper owns catalog-check.json and updates it after the process exits.
// This detects lost or changed output between processes, not producer identity.
QString inventoryDigest(const QString& dir,const QJsonObject& manifest){
 QJsonObject hashes;
 QDirIterator files(dir,QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot,QDirIterator::Subdirectories);
 while(files.hasNext()){
  const auto path=files.next();const auto info=files.fileInfo();
  const auto name=QDir(dir).relativeFilePath(path);
  if(info.isSymLink())return {};
  if(info.isDir()){
   if(name!="widths"&&name!="widths-large-text"&&name!="large-text")return {};
   continue;
  }
  if(!info.isFile()||name.endsWith(".png",Qt::CaseInsensitive))return {};
  if(name=="manifest.json"||name=="catalog-check.json")continue;
  QFile file(path);QCryptographicHash hash(QCryptographicHash::Sha256);
  if(!file.open(QIODevice::ReadOnly)||file.size()<=0||!hash.addData(&file))return {};
  hashes[name]=QString::fromLatin1(hash.result().toHex());
 }
 const auto bytes=QJsonDocument(QJsonArray{manifest,hashes}).toJson(QJsonDocument::Compact);
 return QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());
}
// Check the actual writer contract. Nested captures lose their controls key
// in the parent, but their own sidecars still live under the child directory.
bool inventoryFiles(const QString& dir,const QJsonArray& captures,const QStringList& parts){
 static const QSet<QString> menus{
  "00-tray-menu-idle","00-tray-other-captures-submenu","00-tray-edit-submenu","00-tray-copy-submenu",
  "00-tray-files-albums-submenu","00-tray-output-submenu","00-tray-menu-uploading","00-tray-menu-proton-busy",
  "84-capture-region-menu","84b-capture-edit-menu","84c-copy-text-menu","84d-upload-clipboard-menu",
  "84e-album-menu","86-capture-delay-menu"};
 static const QSet<QString> imageOnly{
  "50b-history-failure-compact","50c-history-failure-compact-inspector","history-remote-groups","49-history-delete-details",
  "57-history-management-menu","68-history-expanded-preview","settings-uploader-import-dialog","history-edit-sources-no-output",
  "main-mixed-outputs","57-output-summary-full-text","58-diagnostics-package","28b-editor-save-path-popup",
  "29a-editor-saving","30n-editor-quick-redact-menu-list-off","30o-editor-quick-redact-menu","69-history-qr-code",
  "26l-editor-dark-content","settings-proton-signed-out","settings-proton-browser-retry","settings-config-editor-failure",
  "large-text/70e-sensitive-prompt-large-text","large-text/page-composer-large-text"};
 static const QRegularExpression state(R"(\A(?:(?:widths|widths-large-text|large-text)/)?[A-Za-z0-9_-]+\.png\z)");
 QSet<QString> expected,seen;
 // This menu has always had a pair of files without a capture declaration.
 if(parts.contains("main-1"))expected<<"00-tray-upload-status.controls.json"<<"00-tray-upload-status.text.json";
 for(const auto& value:captures){
  const auto c=value.toObject();const auto file=c["file"].toString();
  if(!state.match(file).hasMatch())return false;
  const auto stem=file.chopped(4);
  if(seen.contains(stem)||c["width"].toInt()<=0||c["height"].toInt()<=0)return false;
  seen.insert(stem);
  const bool hasControls=!imageOnly.contains(stem)&&!stem.startsWith("large-text/page-composer-items-");
  if(hasControls&&!stem.contains('/')){
   if(c["controls"]!=stem+".controls.json")return false;
  }else if(c.contains("controls"))return false;
  if(hasControls){
   expected.insert(stem+".controls.json");
   if(!menus.contains(stem))expected.insert(stem+".text.json");
  }
 }
 QDirIterator files(dir,QDir::Files|QDir::Hidden,QDirIterator::Subdirectories);
 while(files.hasNext()){
  const auto path=files.next();const auto name=QDir(dir).relativeFilePath(path);
  if(!name.endsWith(".controls.json")&&!name.endsWith(".text.json"))continue;
  QFile f(path);if(!expected.remove(name)||!f.open(QIODevice::ReadOnly))return false;
  const auto object=QJsonDocument::fromJson(f.readAll()).object();
  if(object["class"].toString().isEmpty())return false;
  if(name.endsWith(".controls.json")){
   if(!object["controls"].isArray()||!object["keys"].isArray()||object["width"].toInt()<=0||object["height"].toInt()<=0)return false;
  }else if(!object["widgets"].isArray())return false;
 }
 return !captures.isEmpty()&&expected.isEmpty();
}
bool inventoryShard(const QString& dir,const QJsonObject& manifest){
 const auto scope=manifest["scope"].toObject();const auto parts=scope["parts"].toArray();
 const auto sequence=manifest["sequence"].toObject();const auto captures=manifest["captures"].toArray();
 const QJsonObject required{{"parts",parts},{"review",true},{"recordOnly",false},{"editorOnly",false},{"handshake",false}};
 if(parts.isEmpty()||scope!=required||manifest["platform"]!="offscreen"||manifest["desktopAcceptance"]!=QJsonValue(false)
    ||manifest["sourceReads"]!=QJsonValue(0)||manifest["networkActions"]!=QJsonValue(0)
    ||manifest["images"]!=QJsonValue(QJsonArray{})||manifest["skippedCaptures"]!=QJsonValue(QJsonArray{})
    ||manifest["build"].toObject().isEmpty()||manifest["build"].toObject()!=sourceBuild()
    ||manifest["qtVersion"]!=QString::fromLatin1(qVersion()))return false;
 QStringList kept;
 for(const auto& value:parts){
  const auto p=value.toString();if(!CatalogShard::order().contains(p)||kept.contains(p))return false;
  kept.append(p);
 }
 const bool main=kept.contains("main-1")||kept.contains("main-2")||kept.contains("main-3");
 for(const auto& part:CatalogShard::order()){
  const bool runs=part.startsWith("main-")?main:kept.contains(part);
  if(sequence.contains(part)!=runs||(runs&&sequence[part].toArray().isEmpty()))return false;
 }
 for(const auto& key:sequence.keys())if(!CatalogShard::order().contains(key))return false;
 for(const auto& value:captures){
  const auto c=value.toObject();const auto part=c["part"].toString();const int index=c["index"].toInt(-1);
  const auto files=sequence[part].toArray();const auto file=c["file"].toString();
  // main-1 also keeps states from the other two main parts showing the fixed data folder.
  if(!kept.contains(part)&&!(kept.contains("main-1")&&part.startsWith("main-")))return false;
  if(index<0||index>=files.size()||files.at(index)!=file)return false;
  if(part=="widths"){if(!file.startsWith("widths/")&&!file.startsWith("widths-large-text/"))return false;}
  else if(part=="large-text"){if(!file.startsWith("large-text/"))return false;}
  else if(file.contains('/'))return false;
 }
 return inventoryFiles(dir,captures,kept);
}
// `putgd-ui-catalog --merge OUTPUT SHARD...`: move the shards' files into
// OUTPUT and write the manifest one unsharded run writes.
int mergeShards(const QString& output,const QStringList& shards){
 const auto fail=[](const QString& why){qCritical("catalog merge: %s",qPrintable(why));return 2;};
 const auto common=[](QJsonObject manifest){for(const auto* key:{"captures","skippedCaptures","images","sequence","sourceReads"})manifest.remove(key);auto scope=manifest["scope"].toObject();scope.remove("parts");manifest["scope"]=scope;return manifest;};
 if(inventoryOnly()){
  const auto entries=QDir(output).entryList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot);
  for(const auto& name:entries)if(name!="catalog-check.json")return fail("inventory output is not empty");
 }
 QJsonObject first;QStringList covered,images;QHash<QString,QJsonArray> sequence,skipped;QHash<QString,QHash<int,QJsonObject>> kept;int reads=0;
 for(const auto& dir:shards){
  QFile file(QDir(dir).filePath("manifest.json"));if(!file.open(QIODevice::ReadOnly))return fail("no readable manifest.json in "+dir);
  auto manifest=QJsonDocument::fromJson(file.readAll()).object();const auto parts=manifest["scope"].toObject()["parts"].toArray();
  if(inventoryOnly()){
   const auto digest=manifest.take("inventoryShardSha256").toString();
   if(manifest["kind"]!="synthetic-ui-inventory"||digest.isEmpty()||digest!=inventoryDigest(dir,manifest)
      ||!inventoryShard(dir,manifest))return fail("invalid or incomplete inventory shard in "+dir);
  }else if(manifest["kind"]!="synthetic-ui-catalog")return fail("expected a full catalog shard in "+dir);
  if(parts.isEmpty())return fail(dir+" is not a catalog shard");
  for(const auto& part:parts){if(covered.contains(part.toString()))return fail("two shards keep "+part.toString());covered.append(part.toString());}
  if(first.isEmpty())first=manifest;else if(common(manifest)!=common(first))return fail(dir+" is from a different build or run");
  const auto own=manifest["sequence"].toObject();
  for(auto it=own.begin();it!=own.end();++it){if(sequence.contains(it.key())&&sequence[it.key()]!=it.value().toArray())return fail("shards rendered "+it.key()+" differently");sequence[it.key()]=it.value().toArray();}
  for(const auto& value:manifest["captures"].toArray()){
   auto capture=value.toObject();const auto part=capture.take("part").toString();const int index=capture.take("index").toInt(-1);
   if(kept[part].contains(index))return fail("two shards kept "+capture["file"].toString());kept[part].insert(index,capture);
  }
  for(const auto& value:manifest["skippedCaptures"].toArray()){auto entry=value.toObject();skipped[entry.take("part").toString()].append(entry);}
  for(const auto& image:manifest["images"].toArray())images.append(image.toString());
  reads+=manifest["sourceReads"].toInt();
 }
 QJsonArray captures,skippedCaptures;
 for(const auto& part:CatalogShard::order()){
  if(!covered.contains(part))return fail("no shard keeps "+part);
  if(!sequence.contains(part))return fail("no shard rendered "+part);
  const auto files=sequence[part];if(kept[part].size()!=files.size())return fail("shards kept other captures than "+part+" has");
  for(int i=0;i<files.size();++i){const auto capture=kept[part].value(i);if(capture["file"]!=files[i])return fail(files[i].toString()+" was kept by no shard");captures.append(capture);}
  for(const auto& entry:skipped.value(part))skippedCaptures.append(entry);
 }
 if(inventoryOnly()){
  // Both distinct 52-state width passes and the 19 enlarged states must survive.
  const auto widths=sequence.value("widths");
  if(widths.size()!=104||sequence.value("large-text").size()!=19)return fail("incomplete nested inventories");
  for(int i=0;i<52;++i){
   const auto file=widths.at(i).toString();
   if(!file.startsWith("widths/")||widths.at(i+52).toString()!="widths-large-text/"+file.mid(7))
    return fail("width sweeps disagree");
  }
  QSet<QString> states;
  for(const auto& entry:captures){
   const auto file=entry.toObject()["file"].toString();
   if(states.contains(file))return fail("duplicate inventory state "+file);
   states.insert(file);
  }
  // These paths in the full renderer are conditional on finding the widget.
  for(const auto* file:{"settings-add-credentials-focus.png","06c-settings-shortcuts-recording.png",
                        "46-region-entire-display.png","47-record-entire-display.png","46a-capture-countdown.png"})
   if(!states.contains(file))return fail("missing required inventory state "+QString::fromLatin1(file));
 }
 for(const auto& dir:shards){
  QStringList found;for(QDirIterator files(dir,QDir::Files|QDir::Hidden,QDirIterator::Subdirectories);files.hasNext();)found.append(files.next());
  for(const auto& from:found){
   const auto name=QDir(dir).relativeFilePath(from);if(name=="manifest.json"||name=="catalog-check.json")continue;
   const auto to=catalogShard().path(output,name);if(QFileInfo::exists(to))return fail("two shards wrote "+name);
   if(!QDir().mkpath(QFileInfo(to).path())||!QFile::rename(from,to))return fail("cannot move "+from);
  }
 }
 auto manifest=first;manifest.remove("sequence");auto scope=manifest["scope"].toObject();scope.remove("parts");manifest["scope"]=scope;
 manifest["captures"]=captures;manifest["skippedCaptures"]=skippedCaptures;manifest["sourceReads"]=reads;
 const auto written=QDir(output).entryList({"*.png"},QDir::Files,QDir::Name);images.sort();
 if(written!=images)return fail("the merged images are not the ones the shards wrote");
 manifest["images"]=QJsonArray::fromStringList(written);
 if(inventoryOnly()&&(!written.isEmpty()||!inventoryFiles(output,captures,covered)))return fail("incomplete merged inventory");
 QSaveFile merged(catalogShard().path(output,"manifest.json"));
 if(!merged.open(QIODevice::WriteOnly)||merged.write(QJsonDocument(manifest).toJson(QJsonDocument::Indented))<=0||!merged.commit())return fail("cannot write manifest.json");
 return reads==0?0:2;
}
// Surface map (tools/lab/surface_map): every visible control and key binding of
// a captured window, in the capture's pixel coordinates, so hotspots and key
// strips come from the build rather than from hand-placed rectangles.
QJsonObject inventory(QWidget& root){
 QJsonArray controls,keys;
 auto rectOf=[&](QWidget* w){const auto tl=w->mapTo(&root,QPoint());return QJsonArray{tl.x(),tl.y(),w->width(),w->height()};};
 auto add=[&](QWidget* w,const QString& kind,const QString& text,QJsonObject extra={}){QJsonObject c{{"name",w->objectName()},{"class",QString::fromLatin1(w->metaObject()->className())},{"kind",kind},{"text",text},{"rect",rectOf(w)},{"enabled",w->isEnabled()}};for(auto it=extra.begin();it!=extra.end();++it)c[it.key()]=it.value();controls.append(c);};
#ifdef PUTGD_CATALOG_REVIEW
 // CountdownPill handles cancellation on its root rather than on a child button.
 if(dynamic_cast<CountdownPill*>(&root))add(&root,"button",root.accessibleDescription());
#endif
 if(auto* menu=qobject_cast<QMenu*>(&root))for(auto* a:menu->actions()){if(a->isSeparator())continue;const auto r=menu->actionGeometry(a);controls.append(QJsonObject{{"name",a->objectName()},{"class","QAction"},{"kind","menu-item"},{"text",a->text()},{"rect",QJsonArray{r.x(),r.y(),r.width(),r.height()}},{"enabled",a->isEnabled()},{"submenu",a->menu()!=nullptr}});}
 for(auto* w:root.findChildren<QWidget*>()){
  // Same native window only: a child dialog's coordinates are not this capture's.
  if(w->window()!=root.window()||!w->isVisibleTo(&root)||w->width()<=0||w->height()<=0||w->visibleRegion().isEmpty())continue;
  if(auto* b=qobject_cast<QAbstractButton*>(w)){QJsonObject extra{{"checkable",b->isCheckable()},{"checked",b->isChecked()}};if(!b->shortcut().isEmpty())extra["shortcut"]=b->shortcut().toString(QKeySequence::PortableText);QString text=b->text();if(auto* t=qobject_cast<QToolButton*>(b);t&&t->defaultAction()&&text.isEmpty())text=t->defaultAction()->text();if(text.isEmpty())text=b->toolTip();add(w,"button",text,extra);}
  else if(auto* e=qobject_cast<QLineEdit*>(w)){if(qobject_cast<QAbstractSpinBox*>(w->parentWidget())||qobject_cast<QComboBox*>(w->parentWidget()))continue;QJsonObject extra{{"readOnly",e->isReadOnly()},{"echo",int(e->echoMode())}};
    // A masked field holds a secret whatever it is called: the surface driver's classifier reads this.
    if(e->echoMode()!=QLineEdit::Normal||w->property("putgdSensitive").toBool())extra["sensitive"]=true;
    add(w,"field",e->placeholderText().isEmpty()?e->toolTip():e->placeholderText(),extra);}
  else if(qobject_cast<QPlainTextEdit*>(w)||qobject_cast<QTextEdit*>(w))add(w,"text-area",w->toolTip(),w->property("putgdSensitive").toBool()?QJsonObject{{"sensitive",true}}:QJsonObject{});
  else if(auto* c=qobject_cast<QComboBox*>(w))add(w,"choice",c->currentText(),{{"count",c->count()}});
  else if(auto* s=qobject_cast<QAbstractSpinBox*>(w))add(w,"stepper",s->text());
  else if(auto* s=qobject_cast<QAbstractSlider*>(w)){if(qobject_cast<QScrollBar*>(w))continue;add(w,"slider",w->toolTip(),{{"value",s->value()},{"min",s->minimum()},{"max",s->maximum()}});}
  else if(auto* v=qobject_cast<QAbstractItemView*>(w))add(w,"list",w->toolTip(),{{"rows",v->model()?v->model()->rowCount():0}});
  else if(auto* t=qobject_cast<QTabBar*>(w)){QJsonArray tabs;for(int i=0;i<t->count();++i){const auto r=t->tabRect(i);const auto tl=t->mapTo(&root,r.topLeft());tabs.append(QJsonObject{{"text",t->tabText(i)},{"rect",QJsonArray{tl.x(),tl.y(),r.width(),r.height()}},{"current",i==t->currentIndex()}});}add(w,"tabs",QString(),{{"tabs",tabs}});}
  else if(auto* l=qobject_cast<QLabel*>(w)){const auto kind=catalogLabelKind(*l);if(!kind.isEmpty())add(w,kind,l->text());}
  else if(!w->objectName().isEmpty()&&w->focusPolicy()!=Qt::NoFocus&&!qobject_cast<QAbstractScrollArea*>(w)&&!qobject_cast<QMenu*>(w))add(w,"focusable",w->toolTip());
 }
 for(auto* a:root.findChildren<QAction*>()){QJsonArray s;for(const auto& k:a->shortcuts())if(!k.isEmpty())s.append(k.toString(QKeySequence::PortableText));if(s.isEmpty())continue;keys.append(QJsonObject{{"name",a->objectName()},{"text",a->text()},{"keys",s},{"enabled",a->isEnabled()},{"context",int(a->shortcutContext())}});}
 for(auto* s:root.findChildren<QShortcut*>()){if(s->key().isEmpty())continue;keys.append(QJsonObject{{"name",s->objectName()},{"text",s->whatsThis()},{"keys",QJsonArray{s->key().toString(QKeySequence::PortableText)}},{"enabled",s->isEnabled()},{"context",int(s->context())}});}
 return {{"width",root.width()},{"height",root.height()},{"class",QString::fromLatin1(root.metaObject()->className())},{"controls",controls},{"keys",keys}};
}
// Every string a capture's widgets hold, shown or not: the English string catalog's
// migration compares this dump before and after (tools/strings/compare_renders.py), so
// a moved string that changed shows by name even where no pixel does. A widget is named
// by its path from the root: objectName, else class[index among same-class siblings].
QJsonObject textDump(QWidget& root){
 QJsonArray widgets;
 auto pathOf=[&](QObject* o){QStringList parts;for(auto* at=o;at&&at!=&root;at=at->parent()){QString part=at->objectName();if(part.isEmpty()){int index=0;if(auto* parent=at->parent())for(auto* sibling:parent->children()){if(sibling==at)break;if(sibling->metaObject()==at->metaObject())++index;}part=QString::fromLatin1(at->metaObject()->className())+"["+QString::number(index)+"]";}parts.prepend(part);}return parts.join('/');};
 auto put=[](QJsonObject& entry,const char* key,const QString& value){if(!value.isEmpty())entry[key]=value;};
 auto strings=[&](QObject* o,const QString& path,bool visible){QJsonObject entry;for(const char* key:{"text","title","placeholderText","windowTitle","toolTip","statusTip","whatsThis","accessibleName","accessibleDescription","iconText"}){const auto value=o->property(key);if(value.metaType().id()==QMetaType::QString)put(entry,key,value.toString());}
  if(auto* c=qobject_cast<QComboBox*>(o)){QJsonArray items;for(int i=0;i<c->count();++i)items.append(c->itemText(i));if(!items.isEmpty())entry["items"]=items;}
  if(auto* t=qobject_cast<QTabBar*>(o)){QJsonArray tabs;for(int i=0;i<t->count();++i){QJsonObject tab;put(tab,"text",t->tabText(i));put(tab,"toolTip",t->tabToolTip(i));tabs.append(tab);}if(!tabs.isEmpty())entry["tabs"]=tabs;}
  if(entry.isEmpty())return;entry["path"]=path;entry["class"]=QString::fromLatin1(o->metaObject()->className());entry["visible"]=visible;widgets.append(entry);};
 strings(&root,QString(),root.isVisible());
 for(auto* w:root.findChildren<QWidget*>())strings(w,pathOf(w),w->isVisibleTo(&root));
 // Actions a widget shows but doesn't own (a menu's, a tool button's) count as its own.
 const auto owned=root.findChildren<QAction*>();auto actions=owned;auto holders=root.findChildren<QWidget*>();holders.prepend(&root);
 for(auto* w:holders)for(auto* a:w->actions())if(!actions.contains(a))actions.append(a);
 for(auto* a:actions)if(!a->isSeparator())strings(a,owned.contains(a)?pathOf(a):"action:"+a->text(),a->isVisible());
 return {{"class",QString::fromLatin1(root.metaObject()->className())},{"widgets",widgets}};
}
bool writeInventory(const QString& output,const QString& name,QWidget& root){
 QSaveFile f(catalogShard().path(output,name+".controls.json"));
 QSaveFile text(catalogShard().path(output,name+".text.json"));
 return f.open(QIODevice::WriteOnly)&&f.write(QJsonDocument(inventory(root)).toJson())>0&&f.commit()
  &&text.open(QIODevice::WriteOnly)&&text.write(QJsonDocument(textDump(root)).toJson())>0&&text.commit();
}
// Keep evaluating path() at each call site: it also records shard ownership.
// Inventory frames have logical dimensions only. No pixmap is allocated for them.
struct CatalogFrame {
 QSize dimensions;
 QPixmap pixels;
 explicit CatalogFrame(QSize size):dimensions(size){}
 CatalogFrame(QPixmap image):dimensions(image.size()),pixels(std::move(image)){}
 int width()const{return dimensions.width();}
 int height()const{return dimensions.height();}
 bool save(const QString& path)const{
  return inventoryOnly()?!dimensions.isEmpty():pixels.save(path);
 }
};
void layoutFrame(QWidget& root){
 root.ensurePolished();
 QApplication::sendPostedEvents(nullptr,QEvent::LayoutRequest);
 if(auto* layout=root.layout())layout->activate();
}
CatalogFrame singleFrame(QWidget& root){
 if(!inventoryOnly())return root.grab();
 // Also used from modal timer callbacks: do not dispatch unrelated events.
 layoutFrame(root);
 return CatalogFrame(root.size());
}
bool saveDialog(const QString& output,const QString& name,QWidget& dialog,QJsonArray& captures){
 const auto image=singleFrame(dialog);if(!image.save(catalogShard().path(output,name+".png"))||!writeInventory(output,name,dialog))return false;
 captures.append(QJsonObject{{"file",name+".png"},{"controls",name+".controls.json"},{"width",image.width()},{"height",image.height()}});return true;
}
// Native capture mode (2026-10-26): with
// PUTGD_CATALOG_HANDSHAKE=DIR the tool runs on the real platform under an
// owned magenta backdrop, publishes each state's window and waits for the
// workstation's RFB capture driver to write DIR/<state>.done. Still synthetic
// content; the frames are real compositor pixels of these windows.
struct Native {
 QString dir=qEnvironmentVariable("PUTGD_CATALOG_HANDSHAKE");QWidget* backdrop=nullptr;
 bool active()const{return !dir.isEmpty();}
 void cover(){
  if(!active()||qEnvironmentVariable("PUTGD_CATALOG_BACKDROP")!="1")return;
  backdrop=new QWidget;backdrop->setObjectName("putgd-catalog-backdrop");backdrop->setWindowTitle("put.gd catalog backdrop");backdrop->setWindowFlag(Qt::FramelessWindowHint);
  QPalette palette;palette.setColor(QPalette::Window,QColor(255,0,255));backdrop->setPalette(palette);backdrop->setAutoFillBackground(true);backdrop->showFullScreen();
  putgd::test::settle(800);
 }
 static QJsonObject geometry(QWidget& w){const auto f=w.frameGeometry();QJsonObject g{{"x",f.x()},{"y",f.y()},{"width",f.width()},{"height",f.height()},{"maximized",w.isMaximized()},{"minimized",w.isMinimized()},{"visible",w.isVisible()},{"platform",QGuiApplication::platformName()}};
  // The shared header's band and window-control centres, for the chrome driver.
  if(auto* header=w.findChild<QWidget*>("windowHeader");header&&header->isVisible()){g["header"]=header->height();QJsonObject controls;for(const auto* n:{"windowMinimize","windowMaximize","windowClose"})if(auto* b=header->findChild<QWidget*>(n)){const auto c=b->mapTo(&w,b->rect().center());controls[n]=QJsonArray{c.x(),c.y()};}g["controls"]=controls;}
  return g;}
 bool step(QWidget& w,const QString& name,int timeoutMs=45000){
  if(!active())return true;
  w.raise();w.activateWindow();putgd::test::settle(300);
  QSaveFile ready(dir+"/"+name+".ready");if(!ready.open(QIODevice::WriteOnly))return false;ready.write(QJsonDocument(geometry(w)).toJson(QJsonDocument::Compact));if(!ready.commit())return false;
  return putgd::test::waitFor([&]{return QFile::exists(dir+"/"+name+".done");},timeoutMs);
 }
 // The window's geometry, rewritten whenever it moves, resizes or changes state,
 // while the driver moves, maximizes, resizes and closes it with real input.
 bool chrome(QWidget& w,const QString& name){
  if(!active())return true;
  // After a minimize the harness shows the window again (a taskbar click the
  // driver cannot make portably), so the remaining steps can continue. Wayland
  // clients never learn they were minimized and cannot raise themselves, so the
  // driver may also ask for the window to be mapped again (<name>.reshow).
  class Watch final:public QObject {public:QString path;QWidget* w;bool eventFilter(QObject*,QEvent* e)override{if(e->type()==QEvent::Move||e->type()==QEvent::Resize||e->type()==QEvent::WindowStateChange||e->type()==QEvent::Close||e->type()==QEvent::Hide||e->type()==QEvent::Show){QSaveFile f(path);if(f.open(QIODevice::WriteOnly)){auto g=geometry(*w);g["event"]=int(e->type());f.write(QJsonDocument(g).toJson(QJsonDocument::Compact));f.commit();}if(e->type()==QEvent::WindowStateChange&&w->isMinimized())QTimer::singleShot(2500,w,[w=w]{w->showNormal();w->raise();w->activateWindow();});}return false;}};
  Watch watch;watch.path=dir+"/"+name+".geometry";watch.w=&w;w.installEventFilter(&watch);
  QTimer reshow;reshow.setInterval(200);QObject::connect(&reshow,&QTimer::timeout,&w,[&]{if(QFile::remove(dir+"/"+name+".reshow")){w.hide();w.show();w.raise();w.activateWindow();}});reshow.start();
  const bool done=step(w,name,180000);w.removeEventFilter(&watch);return done;
 }
};
bool waitUntil(const std::function<bool()>& condition){return putgd::test::waitFor(condition,8000);}
// #2151: a Settings page by its key (its hidden tab's text), never by index.
// It opens from its title, as the rail leaves it when the page was scrolled elsewhere before.
QScrollArea* settingsPage(QTabWidget* tabs,const QString& key){for(int i=0;i<tabs->count();++i)if(tabs->tabText(i)==key){tabs->setCurrentIndex(i);auto* scroll=qobject_cast<QScrollArea*>(tabs->widget(i));if(scroll)scroll->verticalScrollBar()->setValue(0);return scroll;}qCritical("No Settings page %s",qPrintable(key));return nullptr;}
// Scroll a control into view after pending layout (a resize, a banner) settles.
// ensureWidgetVisible moves the least distance from where the page is, so start
// from the top (as a user would scroll, which also ends any page-driven follow).
void reveal(QScrollArea* scroll,QWidget* widget,int margin){for(int pass=0;pass<2;++pass){putgd::test::settle(100);scroll->verticalScrollBar()->triggerAction(QAbstractSlider::SliderToMinimum);scroll->ensureWidgetVisible(widget,0,margin);}}
// A late layout can move the target after a one-time scroll. Reapply the same
// capture intent with current geometry before every sampled frame.
std::function<void()> scrollPose(QScrollArea* scroll,QWidget* widget,int margin,bool fromTop=false){
 const int origin=fromTop?0:scroll->verticalScrollBar()->value();
 return [=]{
  QApplication::sendPostedEvents(nullptr,QEvent::LayoutRequest);
  for(auto* parent=widget->parentWidget();parent&&parent!=scroll;parent=parent->parentWidget())if(auto* layout=parent->layout())layout->activate();
  if(fromTop)scroll->verticalScrollBar()->triggerAction(QAbstractSlider::SliderToMinimum);else scroll->verticalScrollBar()->setValue(origin);
  scroll->ensureWidgetVisible(widget,0,margin);
 };
}
// The busy indicator sweeps with time (Ui::Style); captures show it mid-sweep.
void freezeBusy(QWidget& root){for(auto* bar:root.findChildren<QProgressBar*>())if(bar->minimum()==0&&bar->maximum()==0)bar->setProperty("uiBusyPhase",0.25);}
// History loads list thumbnails in the background: true once every visible row
// with a preview file on disk has its thumbnail.
bool thumbnailsLoaded(QWidget& root){
 for(auto* rows:root.findChildren<QListView*>("historyList")){
  auto* model=qobject_cast<HistoryModel*>(rows->model());if(!model||!rows->isVisible())continue;
  for(int r=0;r<model->rowCount();++r){const auto index=model->index(r);const auto path=model->record(r)["previewPath"].toString();if(rows->viewport()->rect().intersects(rows->visualRect(index))&&!path.isEmpty()&&QFileInfo(path).isFile()&&model->data(index,HistoryModel::ThumbnailRole).isNull())return false;}
 }
 return true;
}
// In the main inventory a selected file has two independent arrivals. The
// inspector clears the old detail on selection, then installs the new detail
// before decoding the image or starting the missing-preview timer. A stable
// list thumbnail alone says nothing about either arrival.
bool mainHistoryReady(HistoryWindow& page){
 auto* list=page.findChild<QListView*>("historyList");
 auto* model=list?qobject_cast<HistoryModel*>(list->model()):nullptr;
 if(!model||model->busy())return false;
 const auto rows=list->selectionModel()->selectedRows();
 if(rows.size()!=1)return true;
 const auto files=model->record(rows.first().row()).value("records").toArray();
 if(files.isEmpty())return true; // An in-progress operation without a file.
 auto* details=page.findChild<QPlainTextEdit*>("historyDetails");
 if(!details)return false;
 const auto detail=QJsonDocument::fromJson(details->toPlainText().toUtf8()).object();
 const auto id=detail.value("id").toString();
 if(id.isEmpty()||id!=files.first().toObject().value("id").toString())return false;
 if(QFileInfo(detail.value("previewPath").toString()).isFile())
  return page.historyState().value("canExpandPreview").toBool();
 const auto category=detail.value("category").toString();
 if(category!="images"&&category!="videos")return true;
 auto* preview=page.findChild<QLabel*>("historyPreview");
 return page.historyState().value("canRetryPreview").toBool()
     ||(preview&&preview->text()==strings::history::window::local_original_unavailable());
}
bool waitForMainInventory(MainWindow& window,const QString& name){
 // Drain queued layout and focus work, including deferred widget deletion.
 putgd::test::settle(0);
 const bool afterStore=name=="s3-presigned-links"||name=="13b-save-share-compact"
  ||name=="settings-category-folders"||name=="15-capture-no-output"||name=="main-unavailable-recovery";
 if(waitUntil([&]{
  layoutFrame(window);
  for(auto* strip:window.findChildren<Ui::ActivityStrip*>())
   if(strip->isVisible()&&(!strip->active()||strip->height()!=strip->sizeHint().height()))return false;
  if(window.history()->isVisible())return mainHistoryReady(*window.history());
  // Observe pending acceptance without flushing a draft or constructing a page.
  auto* settings=window.existingSettings();
  if(!settings)return !afterStore;
  const auto state=settings->saveViewState();
  if(state.value("stateError")=="request_awaiting_acceptance")return false;
  if(!afterStore)return true;
  // A setup receipt can outlive the switch away from Destinations. Its text
  // is inventoried even when Settings itself is behind another page.
  for(const auto job:state.value("setupJobs").toArray())
   if(job.toObject().value("kind")=="storeCredentials")return false;
  auto* layer=settings->findChild<QWidget*>("feedbackLayer",Qt::FindDirectChildrenOnly);
  if(!layer||!layer->isHidden())return false;
  for(auto* dismiss:window.findChildren<QToolButton*>("dismissFeedback"))
   if(dismiss->isVisibleTo(&window))return false;
  return true;
 }))return true;
 qCritical("Main inventory did not become ready for %s",qPrintable(name));
 return false;
}
// A capture for the reference images: wait for History's thumbnails, then,
// since on a loaded machine debounced relayouts can still be landing, grab
// until two frames 150 ms apart are identical.
CatalogFrame steadyGrab(QWidget& root,const std::function<void()>& prepare={}){
 if(inventoryOnly()){
  if(!waitUntil([&]{return thumbnailsLoaded(root);}))return CatalogFrame(QSize{});
  // Allow queued relayouts to run, then sample the actual control geometry
  // and hidden text on successive event turns. Keep scroll and busy poses.
  auto sample=[&]{
   layoutFrame(root);if(prepare)prepare();freezeBusy(root);layoutFrame(root);
   return QJsonArray{inventory(root),textDump(root)};
  };
  auto last=sample();
  for(int attempt=0;attempt<12;++attempt){
   putgd::test::settle(40);const auto next=sample();
   if(last==next&&thumbnailsLoaded(root))return CatalogFrame(root.size());
   last=next;
  }
  qCritical("Inventory did not settle for %s",qPrintable(root.objectName()));
  return CatalogFrame(QSize{});
 }
 if(!waitUntil([&]{return thumbnailsLoaded(root);}))qWarning("Thumbnails of %s did not load",qPrintable(root.objectName()));
 auto grab=[&]{if(prepare)prepare();freezeBusy(root);return root.grab();};auto frame=grab();
 for(int attempt=0;attempt<12;++attempt){putgd::test::settle(150);auto next=grab();if(next.toImage()==frame.toImage())return next;frame=next;}
 qWarning("Capture of %s did not settle",qPrintable(root.objectName()));return frame;
}
CatalogFrame compositeFrame(QWidget& window,QWidget* popup){
 auto frame=steadyGrab(window);
 if(popup){
  if(inventoryOnly()){
   if(steadyGrab(*popup).dimensions.isEmpty())return CatalogFrame(QSize{});
  }else{
   QPainter painter(&frame.pixels);
   painter.drawPixmap(window.mapFromGlobal(popup->mapToGlobal(QPoint())),steadyGrab(*popup).pixels);
  }
 }
 return frame;
}
// Keep the preview debounce and deliberately pending replies on their original
// clocks. For ordinary visual transitions the inventory samples replace the hold.
void settleForFrame(const QString& name){
 // These first views follow a tab switch or autosave. Two adjacent
 // samples can agree before the deferred status or scroll update fires.
 const bool timed=name.contains("history",Qt::CaseInsensitive)||name=="61-credential-store-pending"
  ||name=="05-settings-advanced"||name=="settings-advanced-1060"||name=="s3-presigned-links"
  ||name=="settings-general-compact"||name=="54-capture-exception-override"
  ||name=="66-recording-region-inheritance"||name=="67-recording-explicit-output";
 putgd::test::settle(inventoryOnly()&&!timed?80:450);
}
// The synthetic data folders. Their paths show in Settings, so reference
// renders (tools/ci/check_catalog_render.py) name a fixed, empty parent in
// PUTGD_CATALOG_DATA_DIR; otherwise each is a new temporary directory.
class DataDir {
public:
 explicit DataDir(const QString& name){
  const auto root=qEnvironmentVariable("PUTGD_CATALOG_DATA_DIR");
  if(root.isEmpty()){temp_.emplace("/tmp/"+name+"-XXXXXX");if(temp_->isValid())path_=temp_->path();return;}
  const auto path=QDir(root).filePath(name);if(QDir().mkpath(path)&&QDir(path).isEmpty())path_=path;
 }
 bool isValid()const{return !path_.isEmpty();}
 QString path()const{return path_;}
 QString filePath(const QString& name)const{return QDir(path_).filePath(name);}
private:
 std::optional<QTemporaryDir> temp_;QString path_;
};
QImage iconSpecimen(){
 const auto& theme=Theme::current();const auto& tints=Theme::trayTints(Theme::scheme()==Theme::Scheme::Light);
 const QStringList names{"region","window","desktop","record","alert","clipboard","copy","save","history","destinations","settings","preferences","info","shortcuts","images","bucket","proton","add","upload","download","failed-uploads","edit","stop","select","cut","redact","blur","crop","capture-style","copy-text","copy-image","qr-code","lock","lock-open","page-stack","annotate-arrow","rectangle","highlight","chevron-down","text","undo","redo","refresh","zoom-fit","zoom-actual","back","forward","up","down","folder-new","view-list","view-detail","play","pause","trim-in","trim-out","trim-reset","mask-in","mask-out","remove","file","video"};
 const int rows=(names.size()+7)/8,identityY=64+rows*94;
 QImage image(1280,identityY+340,QImage::Format_RGB32);image.fill(theme.bg);QPainter p(&image);p.setPen(theme.text);p.setFont(Ui::font(Ui::Type::body));
 p.drawText(24,28,"Outline family · 40 px reference + actual 16 px and 20 px (text-scaled) · production renderer");
 auto caption=p.font();caption.setPixelSize(11);p.setFont(caption);
 for(int i=0;i<names.size();++i){const int x=24+(i%8)*156,y=52+(i/8)*94;Ui::icon(names[i]).paint(&p,QRect(x+12,y,40,40));Ui::icon(names[i]).paint(&p,QRect(x+64,y+12,16,16));const int side=Ui::scaled(names[i]=="info"?14:Ui::Metric::icon);Ui::icon(names[i]).paint(&p,QRect(x+88,y+(40-side)/2,side,side));p.drawText(QRect(x,y+48,144,22),Qt::AlignCenter,names[i]);}
 p.drawText(24,identityY,"Solid identity artwork · upload fill");Ui::icon("brand").paint(&p,QRect(24,identityY+20,64,64));
 for(int i=0;i<5;++i){const int x=155+i*125;Ui::icon("tray",tints.idle,i*25).paint(&p,QRect(x,identityY+20,64,64));p.drawText(QRect(x,identityY+94,64,24),Qt::AlignCenter,QString::number(i*25)+"%");}
 for(int i=0;i<2;++i){const int x=860+i*130;Ui::icon("tray",i?tints.idle:tints.error).paint(&p,QRect(x,identityY+20,64,64));p.drawText(QRect(x-10,identityY+94,92,24),Qt::AlignCenter,i?"Blink off":"Blink on");}
 p.drawText(24,identityY+152,"Actual tray sizes: 16 / 22 / 24 / 32 px");
 for(int row=0;row<2;++row){const int y=identityY+170+row*56;p.fillRect(QRect(24,y,1232,48),QColor(row?"#e4e5e9":"#20242d"));
  int x=44;for(int size:{16,22,24,32}){Ui::icon("tray",Theme::trayTints(row).idle).paint(&p,QRect(x,y+(48-size)/2,size,size));x+=60;}
  for(int i=0;i<5;++i)Ui::icon("tray",Theme::trayTints(row).idle,i*25).paint(&p,QRect(300+i*130,y+12,24,24));
  for(int i=0;i<2;++i)Ui::icon("tray",i?Theme::trayTints(row).idle:Theme::trayTints(row).error).paint(&p,QRect(980+i*80,y+12,24,24));
 }
 return image;
}
// The editor's glyphs in the current scheme: a 40 px reference row, then the
// real 20 px rows (the editor toolbar, and Recording review's mask tools that
// share the redact glyph) at 1:1 and magnified 3x without smoothing.
QImage editorIcons(){
 const auto& t=Theme::current();const int rowHeight=Ui::scaled(20)+16;QImage image(2400,112+3*(3*rowHeight+32),QImage::Format_RGB32);image.fill(t.surface);QPainter p(&image);
 QFont small=p.font();small.setPixelSize(11);p.setFont(small);p.setPen(t.textMuted);
 const QStringList names{"edit","select","redact","blur","crop","capture-style","annotate-arrow","line","rectangle","ellipse","pen","highlight","text","step","undo","redo","remove","save","copy","copy-text"};
 for(int i=0;i<names.size();++i){const int x=12+i*86;Ui::icon(names[i]).paint(&p,QRect(x+23,14,40,40));p.drawText(QRect(x,60,86,20),Qt::AlignCenter,names[i]);}
 auto row=[&](const QStringList& icons,int step){
  const int glyph=Ui::scaled(20);step=std::max(step,glyph+12);QImage strip(16+icons.size()*step,glyph+16,QImage::Format_RGB32);strip.fill(t.bg);QPainter q(&strip);
  for(int i=0;i<icons.size();++i){if(icons[i]=="|"){q.fillRect(QRect(8+i*step+step/2,7,1,22),t.border);continue;}Ui::icon(icons[i]).paint(&q,QRect(8+i*step+(step-glyph)/2,8,glyph,glyph));}
  return strip;
 };
 int y=112;auto show=[&](const QString& title,const QImage& strip){p.drawText(QPoint(12,y-6),title);p.drawImage(QPoint(12,y),strip);p.drawImage(QPoint(32+strip.width(),y),strip.scaled(strip.size()*3,Qt::IgnoreAspectRatio,Qt::FastTransformation));y+=3*strip.height()+32;};
 show("Editor toolbar, 20 px (1:1, then 3x)",row({"select","crop","capture-style","|","annotate-arrow","line","rectangle","ellipse","pen","highlight","text","step","|","redact","blur"},40));
 show("Editor view tools | document actions",row({"undo","redo","refresh","remove","|","copy","save","upload"},32));
 show("Recording review mask tools, 20 px",row({"blur","redact","|","mask-in","mask-out","remove"},32));
 return image;
}
QImage syntheticCapture(int index){
 const auto& c=Theme::current();QImage image(960,600,QImage::Format_RGB32);image.fill(c.bg);QPainter p(&image);p.setRenderHint(QPainter::Antialiasing);p.setPen(Qt::NoPen);p.setBrush(c.surface);p.drawRoundedRect(QRect(24,20,912,560),16,16);p.setBrush(c.border);p.drawRoundedRect(QRect(24,20,912,45),16,16);for(int i=0;i<3;++i){p.setBrush(i==0?c.danger:i==1?c.warning:c.success);p.drawEllipse(QPoint(47+20*i,43),5,5);}QFont f(Fonts::ui());f.setPixelSize(24);f.setBold(true);p.setFont(f);p.setPen(c.text);const QStringList titles{"Design review","Build summary","Project notes","Release checklist","Weekly highlights","Product research","Interface library","Upload overview"};p.drawText(QRect(61,91,830,44),titles.value(index%titles.size()));f.setBold(false);f.setPixelSize(14);p.setFont(f);p.setPen(c.textMuted);p.drawText(QRect(61,140,830,25),"Synthetic sample content for the put.gd UI catalog");
 for(int col=0;col<3;++col){const QRect card(61+col*276,194,256,130);p.setPen(QPen(c.borderStrong));p.setBrush(c.surfaceRaised);p.drawRoundedRect(card,10,10);p.setPen(c.textMuted);p.drawText(card.adjusted(18,16,-18,-80),QStringList{"CAPTURES","UPLOADED","SAVED LOCALLY"}.at(col));f.setPixelSize(31);f.setBold(true);p.setFont(f);p.setPen(col==1?c.success:c.accent);p.drawText(card.adjusted(18,53,-18,-16),QString::number((index+1)*7+col*3));f.setPixelSize(14);f.setBold(false);p.setFont(f);}
 p.setPen(c.textSecondary);p.drawText(QRect(61,355,800,24),"Latest activity");for(int row=0;row<4;++row){int y=402+row*34;p.setPen(QPen(c.border));p.drawLine(61,y+22,888,y+22);p.setPen(row==0?c.accent:c.textSecondary);p.drawText(QRect(68,y-2,580,24),QStringList{"Review capture ready to share","Notes and reference files","Updated component library","Final checks complete"}.at((row+index)%4));p.setPen(c.textMuted);p.drawText(QRect(750,y-2,130,24),Qt::AlignRight,"Just now");}return image;
}
QJsonObject catalogConfig(const QString& root){
 auto doc=Settings::developmentTemplate();
 auto s3=doc["profiles"].toArray().first().toObject();s3["id"]="synthetic-archive";s3["label"]="Project archive";auto s=s3["settings"].toObject();s["bucket"]="design-captures";s["region"]="us-east-1";s["endpoint"]="https://s3.us-east-1.amazonaws.com";s["objectPrefix"]="screenshots/";s["aclMode"]="omit";s["publicUrlBase"]="https://captures.example.invalid";s3["settings"]=s;s3["credentials"]=QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}};
 QJsonObject proton{{"id","synthetic-proton"},{"label","Proton Drive"},{"provider","proton-drive"},{"settings",QJsonObject{{"accountRootUid","synthetic-root"},{"folderUid","synthetic-folder"},{"folderName","put.gd"},{"shareByDefault",true},{"linkExpirationDays",0},{"sharePasswordReference",QJsonValue::Null},{"requestTimeoutMs",120000}}},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}};doc["profiles"]=QJsonArray{proton,s3};auto actions=doc["actions"].toObject();int index=1;for(const auto& name:Settings::actionNames()){auto a=actions[name].toObject();a["profileId"]="synthetic-proton";a["shortcut"]="Ctrl+"+QString::number(index++);actions[name]=a;}doc["actions"]=actions;auto archive=doc["archive"].toObject();archive["root"]=root+"/local-copies";archive["keepUploads"]=true;doc["archive"]=archive;auto limits=doc["limits"].toObject();limits["concurrentUploads"]=2;doc["limits"]=limits;return doc;
}
// The native (dbusmenu) tray menu as text, one state after another: what a
// tray host shows, from the table both trays read (ui/TrayMenu). Hidden rows
// are left out; "[…]" rows are disabled; "#n" is the row's native ID.
bool writeTrayLayouts(const QString& output){
 const auto document=Settings::normalized(catalogConfig(QDir::tempPath()));
 traymenu::State idle;int index=1;for(const auto& name:Settings::actionNames())idle.shortcuts.insert(name,"Ctrl+"+QString::number(index++));
 const auto summary=commandtext::outputSummary(document);idle.output=summary.tray;idle.outputRows=summary.rows;
 // Mixed outputs: two screenshots and the recording save locally, and the
 // default goes to a destination with a long name.
 auto mixed=document;{auto profiles=mixed["profiles"].toArray();auto proton=profiles[0].toObject();proton["label"]="Proton Drive — Design team quarterly review archive";profiles[0]=proton;mixed["profiles"]=profiles;auto actions=mixed["actions"].toObject();for(const auto& name:{"window","monitor","record"}){auto action=actions[name].toObject();action["destination"]="local";action["profileId"]=QJsonValue::Null;actions[name]=action;}mixed["actions"]=actions;}
 const auto mixedSummary=commandtext::outputSummary(Settings::normalized(mixed));
 QList<std::pair<QString,traymenu::State>> states;
 states.append({"idle",idle});
 {auto s=idle;s.upload="Uploading 1 file…";s.uploads=1;states.append({"uploading",s});}
 {auto s=idle;s.upload="Uploading 3 files…";s.uploads=2;states.append({"several uploads",s});}
 {auto s=idle;s.attention=true;s.attentionLabel="Failed uploads (2)";states.append({"failure",s});}
 {auto s=idle;s.recording="Recording paused";s.recordingPhase="paused";states.append({"recording",s});}
 {auto s=idle;s.update="Update: 26.1231.1";states.append({"update",s});}
 {auto s=idle;s.output=mixedSummary.tray;s.outputRows=mixedSummary.rows;states.append({"mixed outputs, long destination name",s});}
 {auto s=idle;s.delay=5;states.append({"delay set, hotkeys capture at once",s});}
 {auto s=idle;s.delay=5;s.hotkeysDelay=true;states.append({"delay set, hotkeys wait too",s});}
 // Council 2026-12-02 / #2342: the conditional rows (encrypted region and upload) and the unfinished album's count.
 {auto s=idle;s.encryptedRegion=true;s.encryptedUpload=true;states.append({"encrypted entries shown",s});}
 {auto s=idle;s.albumItems=4;s.albumTyped=true;states.append({"unfinished album, 4 items",s});}
 {auto s=idle;s.albumTyped=true;states.append({"unfinished album, typed title only",s});}
 {auto s=idle;s.recording="Recording";s.recordingPhase="recording";s.upload="Uploading 2 files…";s.uploads=2;s.attention=true;s.attentionLabel="Failed uploads (1)";s.update="Update: 26.1231.1";s.delay=3;s.output=mixedSummary.tray;s.outputRows=mixedSummary.rows;s.encryptedRegion=true;s.encryptedUpload=true;s.albumItems=1;states.append({"everything at once",s});}
 QString text;for(const auto& [name,state]:states){int topRows=0;for(const int child:traymenu::children(0))if(traymenu::shown(child,state).visible)++topRows;text+=QString("## %1 (%2 top-level rows)\n\n").arg(name).arg(topRows)+traymenu::text(state)+"\n";}
 // Omarchy's tray card (quickshell), measured on the 2026-12-03 acceptance frame: 229 px wide (420 px is its height cap), a
 // monospace font, 24 glyphs to a row ("Upload encrypted files…" fits; a longer row shows 23 characters and "…", as
 // "Continue unfinished alb…" did), and no shortcut column (hotkey hints draw only on KDE). Each row's label against
 // that: a cut row ends in "…" and is listed under cut, so a row that would lose its meaning there shows up here.
 // Catalog output only, never a failing check.
 const auto card=[](const traymenu::State& state){
  constexpr int columns=24;
  QStringList lines,cut;
  std::function<void(int,int)> walk=[&](int id,int depth){
   for(const int child:traymenu::children(id)){
    const auto s=traymenu::shown(child,state);if(!s.visible)continue;
    if(traymenu::kind(child)==traymenu::Kind::Separator){lines<<QString(depth*4,' ')+"────";continue;}
    auto label=(s.toggle==1?QStringLiteral("● "):s.toggle==0?QStringLiteral("○ "):QString())+s.label;const int need=int(label.size());
    if(need>columns){cut<<s.label;label=label.left(columns-1)+QStringLiteral("…");}
    if(traymenu::kind(child)==traymenu::Kind::Submenu)label+=QStringLiteral("  ▸");
    lines<<QString(depth*4,' ')+label+QStringLiteral("    %1/%2 chars").arg(need).arg(columns);
    if(traymenu::kind(child)==traymenu::Kind::Submenu)walk(child,depth+1);
   }
  };
  walk(0,0);
  return lines.join('\n')+"\n\ncut: "+(cut.isEmpty()?QStringLiteral("none"):cut.join(QStringLiteral(", ")))+"\n";
 };
 for(const auto& [name,state]:states)if(QStringList{"idle","recording","update","delay set, hotkeys capture at once","encrypted entries shown","everything at once"}.contains(name)||name.startsWith("unfinished album"))text+="## Omarchy tray card (24 glyphs): "+name+"\n\n"+card(state)+"\n";
 QSaveFile file(catalogShard().path(output,"tray-native-layout.txt"));
 return file.open(QIODevice::WriteOnly)&&file.write(text.toUtf8())>0&&file.commit();
}
bool captureTrayMenus(const QString& output,QJsonArray& captures){
 if(!writeTrayLayouts(output))return false;
 DataDir data("pgt");if(!data.isValid())return false;
 SettingsService settings(data.filePath("config.json"),[](const QString&,const QJsonObject&){return Error{};});
 auto config=catalogConfig(data.path());auto preferences=config["preferences"].toObject();preferences["notifications"]=false;config["preferences"]=preferences;if(!settings.save(config,{}))return false;
 ProviderRegistry registry;auto provider=std::make_shared<TrayCatalogProvider>();registry.add("proton-drive",provider);
 // Reply storage outlives the drain guard, including replies arriving after a timeout.
 Error invokeError;QString operationId;QJsonObject failed;bool inspected=false;
 Source source;source.payload=textPayload();OperationService operations(data.filePath("data"),settings,registry,source);installCatalogText(operations);
 if(!waitUntil([&]{return operations.ready();}))return false;
 // Release future callbacks too: a timed-out wait can precede upload().
 auto drain=qScopeGuard([&]{provider->release();waitUntil([&]{return operations.diagnostics()["activeOperations"].toInt()==0;});});
 TrayController controller(operations,[](const QString&){},[]{});
 auto* tray=controller.findChild<QSystemTrayIcon*>();if(!tray||!tray->contextMenu())return false;
 auto* menu=tray->contextMenu();
 controller.setUpdateStatus({{"channel","stable"},{"result",QJsonObject{{"updateAvailable",true},{"latest","26.1029.9999"}}}});
 auto shot=[&](QMenu& root,const QString& name){
  // QWidget::adjustSize caps top-level windows to two thirds of the offscreen
  // screen. Size to the real menu's hint so the taller upload state keeps every
  // row in the reference instead of cropping its About/Quit group.
  root.ensurePolished();root.resize(root.sizeHint());root.show();putgd::test::settle(40);
  // Unlike the general widget inventory, a menu inventory contains exactly its
  // visible action rows, including QWidgetAction output labels. Hidden
  // conditional actions have no click target; child QLabel geometry is not a row.
  const auto rows=catalogMenuRows(root);if(!rows)return false;
  const auto image=steadyGrab(root);QSaveFile controls(catalogShard().path(output,name+".controls.json"));
  if(!image.save(catalogShard().path(output,name+".png"))||!controls.open(QIODevice::WriteOnly)||controls.write(QJsonDocument(QJsonObject{{"width",root.width()},{"height",root.height()},{"class","QMenu"},{"controls",*rows},{"keys",QJsonArray{}}}).toJson())<=0||!controls.commit())return false;
  captures.append(QJsonObject{{"file",name+".png"},{"controls",name+".controls.json"},{"width",image.width()},{"height",image.height()}});root.close();return true;
 };
 if(!shot(*menu,"00-tray-menu-idle"))return false;
 const auto shotSubmenu=[&](const char* data,const QString& file){
  for(auto* action:menu->actions())if(action->data()==data&&action->menu())return shot(*action->menu(),file);
  return false;
 };
 if(!shotSubmenu("other-captures","00-tray-other-captures-submenu"))return false;
 if(!shotSubmenu("edit-sources","00-tray-edit-submenu"))return false;
 if(!shotSubmenu("copy-sources","00-tray-copy-submenu"))return false;
 if(!shotSubmenu("files-and-albums","00-tray-files-albums-submenu"))return false;
 auto* summary=menu->findChild<QAction*>("trayOutputSummary");if(!summary||!summary->menu()||!shot(*summary->menu(),"00-tray-output-submenu"))return false;
 auto* uploading=menu->findChild<QAction*>("trayUploadStatus");auto* attention=menu->findChild<QAction*>("trayFailedUploads");if(!uploading||!attention)return false;
 operations.invoke("clipboard",[&](Error error,QJsonObject result){invokeError=error;operationId=result["operationId"].toString();});
 if(!waitUntil([&]{return invokeError||(!operationId.isEmpty()&&provider->held()&&uploading->isVisible());})||invokeError)return false;
 if(!shot(*menu,"00-tray-menu-uploading"))return false;
 provider->release();
 if(!waitUntil([&]{return attention->isVisible()&&attention->text()=="Failed uploads (1)"&&!uploading->isVisible();}))return false;
 operations.inspect(operationId,[&](Error error,QJsonObject value){invokeError=error;failed=value;inspected=true;});
 if(!waitUntil([&]{return inspected;})||invokeError||!QStringList{"failed","partial"}.contains(failed["state"].toString())||failed["items"].toArray().isEmpty()||failed["items"].toArray().first().toObject()["error"].toObject()["code"]!="proton_account_busy")return false;
 return shot(*menu,"00-tray-menu-proton-busy");
}
}
// #2258/#2259: anything visible that ends past the side of the scroll area it sits in is cut off.
QJsonArray overflowing(QWidget& root){
 QJsonArray overflow;for(auto* widget:root.findChildren<QWidget*>()){if(!widget->isVisible()||widget->isWindow())continue;QWidget* viewport=nullptr;for(auto* up=widget->parentWidget();up&&!viewport;up=up->parentWidget())if(auto* area=qobject_cast<QAbstractScrollArea*>(up->parentWidget());area&&area->viewport()==up)viewport=up;if(!viewport)continue;const int right=widget->mapTo(viewport,QPoint(widget->width(),0)).x();if(right>viewport->width()+1)overflow.append(QJsonObject{{"name",widget->objectName()},{"class",widget->metaObject()->className()},{"right",right},{"viewport",viewport->width()}});}
 return overflow;}
// #2179 Share as one page: fixed page.draft answers for the composer's catalog states. Names, sizes and captions are
// synthetic; previews are the catalog's own synthetic captures.
namespace pagecatalog {
QJsonObject destination(const QString& id,const QString& label,const QString& provider,const QString& check,const QString& mode="off",bool deletionUrl=true){
 return QJsonObject{{"profileId",id},{"label",label},{"provider",provider},{"check",QJsonObject{{"state",check}}},{"encrypt",QJsonObject{{"available",check=="passed"},{"mode",mode},{"passphraseLoaded",mode!="passphrase"}}},{"deletionUrl",deletionUrl}};
}
QJsonObject unavailable(const QString& id,const QString& label,const QString& provider,const QString& why){auto d=destination(id,label,provider,"untested");d["pageUnavailable"]=why;return d;}
// local: an image added from this computer, whose row names put.gd's own copy (council 2026-12-02).
struct Item {QString name,type;qint64 bytes;QString caption,preview;bool available=true;QString reason;bool encryptedSource=false,protonSource=false,local=false;};
QJsonObject answer(const QString& title,const QList<Item>& items,const QJsonArray& destinations,const QString& defaultProfile,const QJsonValue& encrypt=QJsonValue::Null,const QString& profile={}){
 QJsonArray rows,resolved;int n=0;
 for(const auto& item:items){++n;
  if(item.local)rows.append(QJsonObject{{"copyId",QString("%1").arg(n,32,10,QLatin1Char('0'))},{"caption",item.caption},{"name",item.name},{"type",item.type},{"bytes",item.bytes},{"sha256",QString(64,'0')}});
  else rows.append(QJsonObject{{"historyId",QString("synthetic-page-item-%1").arg(n)},{"caption",item.caption},{"name",item.name},{"type",item.type},{"bytes",item.bytes},{"sha256",QString(64,'0')}});
  QJsonObject r{{"available",item.available},{"uploadedName",item.name},{"encryptedSource",item.encryptedSource},{"protonSource",item.protonSource},{"isVideo",item.type.startsWith("video/")}};
  if(!item.preview.isEmpty())r["previewPath"]=item.preview;if(!item.reason.isEmpty())r["reason"]=item.reason;resolved.append(r);}
 return QJsonObject{{"revision","synthetic-1"},{"draft",QJsonObject{{"title",title},{"profileId",profile},{"encrypt",encrypt},{"rows",rows},{"fromPage",""},{"editKind",""}}},{"rows",resolved},{"destinations",destinations},{"defaultProfileId",defaultProfile}};
}
// #2288: N numbered captures, one with a long name and every third captioned, for the window's opening size.
QList<Item> numbered(int n,const std::function<QString(int)>& preview){
 QList<Item> out;for(int i=0;i<n;++i)out.append({i==2?QStringLiteral("settings-destinations-encrypted-links-card.png"):QStringLiteral("capture-%1.png").arg(i+1,2,10,QLatin1Char('0')),"image/png",180000+i*7000,i%3==0?QStringLiteral("Step %1.").arg(i+1):QString(),preview(i%8)});
 return out;
}
// The free area of a 1080p screen under a 40 px panel: the catalog's composers size themselves in it, since the
// offscreen screen is 800×600.
constexpr QSize screenRoom{1920,1040};
}
int main(int argc,char** argv){
 if(!inventoryRequest(argc>=2&&qstrcmp(argv[1],"--merge")==0)){qCritical("Unsupported catalog inventory mode");return 2;}
 if(argc>=2&&qstrcmp(argv[1],"--merge")==0){
  if(argc<4){qCritical("Usage: putgd-ui-catalog --merge OUTPUT_DIRECTORY SHARD_DIRECTORY...");return 2;}
  QStringList shards;for(int i=3;i<argc;++i)shards.append(QString::fromLocal8Bit(argv[i]));
  return mergeShards(QString::fromLocal8Bit(argv[2]),shards);
 }
 if(inventoryOnly()&&argc!=2)return 2;
 QApplication app(argc,argv);app.setApplicationName("putgd-ui-catalog");
 // Settings renders the resident's disk reserve. Keep both disk inputs synthetic,
 // just like the catalog's clock and build identity, regardless of the CI volume.
 constexpr qint64 gib=1LL<<30;
 ArtifactStore::setDiskForTesting(60*gib,100*gib);
 auto resetDisk=qScopeGuard([]{ArtifactStore::setDiskForTesting(-1,-1);});
 // A steady text cursor: a blinking one would differ between otherwise identical captures.
 QApplication::setCursorFlashTime(0);
 // Offscreen renders show put.gd's own frame (header window controls,
 // Review's compact header), as on X11 and Wayland; native runs decide it.
 if(QGuiApplication::platformName()=="offscreen")Ui::WindowHeader::setCustomFrameOverride(1);app.setWindowIcon(Ui::icon("brand"));Native native;if(qEnvironmentVariable("PUTGD_CATALOG_THEME")=="light")Theme::setScheme(Theme::Scheme::Light);if(app.arguments().size()!=2){qCritical("Usage: putgd-ui-catalog OUTPUT_DIRECTORY");return 2;}const auto output=QFileInfo(app.arguments().at(1)).absoluteFilePath();if(!QDir().mkpath(output)){qCritical("Cannot create catalog output directory");return 2;}if(!catalogShard().load())return 2;
 if(inventoryOnly()){
  if(QGuiApplication::platformName()!="offscreen"||Theme::scheme()!=Theme::Scheme::Dark||app.devicePixelRatio()!=1
     ||(!catalogShard().active()&&QFileInfo(output).fileName()!=QFileInfo(qEnvironmentVariable("PUTGD_CATALOG_DATA_DIR")).fileName()))return 2;
  const auto entries=QDir(output).entryList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot);
  for(const auto& name:entries)if(name!="catalog-check.json")return 2;
 }
 if(!inventoryOnly()&&!iconSpecimen().save(catalogShard().path(output,"00-icon-specimen.png")))return 2;
 if(!inventoryOnly()){const int side=Ui::scaled(16);QImage providers(360,140,QImage::Format_RGB32);providers.fill(Theme::current().bg);QPainter painter(&providers);painter.setPen(Theme::current().textSecondary);painter.setFont(Ui::font(Ui::Type::metadata));int x=12;for(const auto& name:QStringList{"destinations","bucket","proton"}){const auto glyph=Ui::icon(name).pixmap(side,side).toImage();painter.drawImage(QPoint(x,8),glyph);painter.drawImage(QPoint(x+36,8),glyph.scaled(side*3,side*3,Qt::IgnoreAspectRatio,Qt::FastTransformation));painter.drawText(QRect(x,100,112,32),name);x+=120;}painter.end();if(!providers.save(catalogShard().path(output,"provider-icons-16.png")))return 2;}
 // The fixture calls the resident dispatcher directly and never opens a socket,
 // but enforce the same Linux path precondition before constructing the app.
 const auto socket=QDir(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)).filePath("putgd/session.sock");if(socket.toUtf8().size()>107){qCritical("Resolved Unix socket exceeds 107 UTF-8 bytes");return 2;}
 if(!inventoryOnly()){
  // Each stage the icon shows, in pipeline order, then the recording badges.
  QImage states(1440,400,QImage::Format_ARGB32_Premultiplied);QPainter painter(&states);painter.setFont(Ui::font(Ui::Type::metadata));
  const QStringList labels{"Idle","Capturing","Processing","Uploading 50%","Complete","Failed","Recording","Uploading + paused"};
  for(const bool light:{false,true}){const int y=light?200:0;const auto& panel=Theme::palette(light?Theme::Scheme::Light:Theme::Scheme::Dark);painter.fillRect(0,y,states.width(),200,panel.bg);painter.setPen(panel.text);const auto& tints=Theme::trayTints(light);
   const QList<IconArt::TrayIcon> icons{{tints.idle},{tints.capture},{tints.process},{tints.process,50},{tints.upload,-1,0,IconArt::TrayGlyph::Mark,true},{tints.error,-2},{tints.idle,-1,1},{tints.process,50,2}};
   for(int n=0;n<labels.size();++n){const auto icon=Ui::trayIcon(icons[n]);painter.drawPixmap(n*180+66,y+8,icon.pixmap(48,48));int x=n*180+32;for(int size:{16,20,24}){painter.drawPixmap(x,y+76,icon.pixmap(size,size));x+=40;}painter.drawText(QRect(n*180,y+112,180,84),Qt::AlignHCenter|Qt::TextWordWrap,labels[n]);}
  }painter.end();if(!states.save(catalogShard().path(output,"settings-tray-states.png")))return 2;
 }
 // #2182: the picture under the pointer while a History row is dragged out: an image's
 // thumbnail, a card for a file without one and for a link, and a count badge.
 if(inventoryOnly())qunsetenv("XCURSOR_SIZE");
 if(!inventoryOnly()){
  QImage thumbnail(640,400,QImage::Format_RGB32);{QPainter p(&thumbnail);QLinearGradient g(0,0,640,400);g.setColorAt(0,QColor(0x2f6f9f));g.setColorAt(1,QColor(0xe8b66d));p.fillRect(thumbnail.rect(),g);p.fillRect(60,60,300,40,QColor(255,255,255,200));}
  // The drag picture's pointer margin follows XCURSOR_SIZE; the catalog draws it at the default size.
  qunsetenv("XCURSOR_SIZE");
  using historydrag::Payload;auto payload=[](Payload::Kind kind,QStringList names,QString mime={}){Payload d;d.kind=kind;d.names=names;for(const auto& n:names)d.urls.append(kind==Payload::Kind::Files?QUrl::fromLocalFile("/home/synthetic/Pictures/"+n):QUrl("https://files.example.invalid/"+n));d.category=mime.startsWith("image/")||names.first().endsWith(".png")?"images":names.first().endsWith(".txt")?"text":"other";d.pressedThumbnail=true;return d;};
  const QList<std::pair<Payload,QImage>> drags{{payload(Payload::Kind::Files,{"Screenshot 2026-11-29 at 14.03.22.png"},"image/png"),thumbnail},{payload(Payload::Kind::Files,{"Screenshot 2026-11-29.png","Recording 2026-11-29.webm","notes.txt"}),thumbnail},
   {payload(Payload::Kind::Files,{"Quarterly budget review notes for the finance team.txt"}),{}},{payload(Payload::Kind::Links,{"Screenshot 2026-11-29 at 14.03.22.png"}),{}},{payload(Payload::Kind::Links,{"a.png","b.png"}),{}}};
  // The sheet fits its specimens at any text scale.
  QList<QPixmap> pixmaps;int width=16,height=0;for(const auto& [drag,picture]:drags){pixmaps.append(historydrag::pixmap(drag,picture,1));width+=pixmaps.last().width()+24;height=qMax(height,pixmaps.last().height());}
  QImage sheet(width,height+32,QImage::Format_ARGB32_Premultiplied);sheet.fill(Theme::current().bg);QPainter painter(&sheet);int x=16;
  for(const auto& pixmap:std::as_const(pixmaps)){painter.drawPixmap(x,16,pixmap);x+=pixmap.width()+24;}
  painter.end();if(!sheet.save(catalogShard().path(output,"history-drag-out.png")))return 2;
 }
 if(!inventoryOnly()){
  // The calendar's glyphs through each stage, with the sizes a host may pick: no stage replaces them.
  QImage seasons(1260,400,QImage::Format_ARGB32_Premultiplied);QPainter painter(&seasons);painter.setFont(Ui::font(Ui::Type::metadata));
  const QStringList labels{"Turkey","Turkey capturing","Turkey uploading 50%","Turkey complete","Tree processing","Tree uploading 100%","Tree complete"};
  for(const bool light:{false,true}){const int y=light?200:0;const auto& panel=Theme::palette(light?Theme::Scheme::Light:Theme::Scheme::Dark);painter.fillRect(0,y,seasons.width(),200,panel.bg);painter.setPen(panel.text);const auto& tints=Theme::trayTints(light);
   const auto turkey=IconArt::TrayGlyph::Turkey,tree=IconArt::TrayGlyph::Tree;
   const QList<IconArt::TrayIcon> icons{{tints.idle,-1,0,turkey},{tints.capture,-1,0,turkey},{tints.process,50,0,turkey},{tints.upload,-1,0,turkey,true},{tints.process,-1,0,tree},{tints.process,100,0,tree},{tints.upload,-1,0,tree,true}};
   for(int n=0;n<labels.size();++n){const auto icon=Ui::trayIcon(icons[n]);painter.drawPixmap(n*180+66,y+8,icon.pixmap(48,48));int x=n*180+32;for(int size:{16,22,24}){painter.drawPixmap(x,y+76,icon.pixmap(size,size));x+=40;}painter.drawText(QRect(n*180,y+112,180,84),Qt::AlignHCenter|Qt::TextWordWrap,labels[n]);}
  }painter.end();if(!seasons.save(catalogShard().path(output,"settings-tray-seasons.png")))return 2;
 }
 DataDir data("pgr");if(!data.isValid())return 2;const auto config=catalogConfig(data.path());SettingsService settings(data.filePath("synthetic-config.json"),[](const QString&,const QJsonObject&){return Error{};});if(!settings.save(config,{})){qCritical("Cannot write synthetic catalog configuration");return 2;}
 // No production provider or capture action is used. Credentials below are
 // synthetic and stored only in the fixture session, never the OS keychain.
 ProviderRegistry registry;Source source;OperationService operations(data.filePath("data"),settings,registry,source);installCatalogText(operations);if(!waitUntil([&]{return operations.ready();})){qCritical("Synthetic resident did not initialize");return 2;}
 const auto now=QDateTime::currentDateTimeUtc();{HistoryStore ledger(operations.databasePath());for(int i=0;i<8;++i){const auto path=data.filePath(QString("synthetic-preview-%1.png").arg(i));if(!syntheticCapture(i).save(path))return 2;Operation op;op.id=QString("synthetic-preview-operation-%1").arg(i);op.action=i==5?"window":i==6?"clipboard":i==7?"desktop":"region";op.created=now.addSecs(i==7?-86400:-110-i*18).toString(Qt::ISODateWithMs);op.restore(i==3?OperationState::Partial:OperationState::Completed);op.copyStatus=i==0?"copied":"not_requested";op.settings=settings.snapshot();op.destination.providerId="proton-drive";op.destination.profileId="synthetic-proton";op.destination.profileRevision="synthetic-revision";op.destination.settings=config["profiles"].toArray().first().toObject()["settings"].toObject();OperationItem item;item.artifact.id=QString("synthetic-preview-file-%1").arg(i);item.artifact.name=i==1?"Quarterly-release-readiness-review-with-accessibility-and-localisation-notes-final-v12.png":i==5?"Window — Design review.png":i==6?"Clipboard image.png":i==7?"Desktop.png":"Screenshot "+now.addSecs(-110-i*18).toLocalTime().toString("HH:mm:ss")+".png";item.artifact.mime="image/png";item.artifact.category="images";item.artifact.bytes=QFileInfo(path).size();item.artifact.previewPath=path;item.local.status=i==2?"disabled":"saved";item.local.path=i==2?QString{}:path;item.uploadStatus=i==3?"failed":"uploaded";item.remoteStatus="present";item.shareStatus="shared";item.receipt.destination=op.destination;item.receipt.publicationId="synthetic-publication";item.receipt.objectReference=QJsonObject{{"fileUid","synthetic-file"}};item.receipt.directUrl="https://drive.proton.me/urls/synthetic-preview#example";if(i==0)item.receipt.objectReference["linkExpiresAt"]=now.addDays(3).toString(Qt::ISODateWithMs);if(i==3){item.error={"synthetic_network","Connection interrupted. Try again.",{}};item.receipt={};item.shareStatus="not_requested";item.remoteStatus="not_requested";}op.items.append(item);if(ledger.saveOperation(op))return 2;}
  // #1753: Settings → Error log, with the deletion a locked keyring stopped, a denied upload and a resolved test.
  {const auto at=[&](int seconds){return now.addSecs(-seconds).toString(Qt::ISODateWithMs);};
   const QJsonArray entries{
    QJsonObject{{"id","synthetic-error-deletion"},{"time",at(60)},{"firstTime",at(60)},{"occurrences",1},{"kind","deletion"},{"code","credential_setup_required"},{"title","Credentials for this file's destination aren't loaded."},
     {"message","Credentials for this destination are locked or missing. Unlock saved credentials, or enter them again in Destinations if they were for this session only."},{"details",QJsonObject{{"deletionStatus","failed"}}},
     {"subject","deletion:synthetic-preview-file-0"},{"resolved",false},{"historyId","synthetic-preview-file-0"},{"itemId","synthetic-preview-file-0"},{"deletionId","synthetic-deletion"},{"profileId","synthetic-archive"},{"provider","s3"},{"destination","Project archive"},
     {"nextSteps",QJsonArray{"unlock_credentials","open_destination","retry","show_in_history"}}},
    QJsonObject{{"id","synthetic-error-upload"},{"time",at(900)},{"firstTime",at(1500)},{"occurrences",3},{"kind","upload"},{"code","s3_permission_denied"},{"title","S3 denied the request (HTTP 403)."},
     {"message","S3 denied the request (HTTP 403). Check the bucket policy and the access key's permissions."},{"details",QJsonObject{{"httpStatus",403},{"serviceCode","AccessDenied"},{"requestStage","upload_put"},{"requestId","SYNTHREQ0123ABCD"},{"extendedRequestId","synthetic+Extended/Id2="}}},
     {"subject","item:synthetic-preview-file-3"},{"resolved",false},{"historyId","synthetic-preview-file-3"},{"itemId","synthetic-preview-file-3"},{"operationId","synthetic-preview-operation-3"},{"profileId","synthetic-archive"},{"provider","s3"},{"destination","Project archive"},
     {"nextSteps",QJsonArray{"open_destination","retry","show_in_history","save_diagnostics"}}},
    QJsonObject{{"id","synthetic-error-test"},{"time",at(7200)},{"firstTime",at(7200)},{"occurrences",1},{"kind","destination_test"},{"code","s3_bucket_not_found"},{"title","The bucket doesn't exist in this region."},
     {"message","The bucket doesn't exist in this region."},{"details",QJsonObject{{"httpStatus",404},{"serviceCode","NoSuchBucket"}}},{"subject","test:synthetic-archive"},{"resolved",true},{"resolvedAt",at(6900)},{"resolution","Test connection passed"},
     {"profileId","synthetic-archive"},{"provider","s3"},{"destination","Project archive"},{"nextSteps",QJsonArray{"open_destination","retry"}}}};
   for(const auto& entry:entries)if(ledger.saveError(entry.toObject(),ErrorLog::keep,{}))return 2;}
  Operation cancelled;cancelled.id="synthetic-cancelled";cancelled.action="region";cancelled.created=now.addSecs(-500).toString(Qt::ISODateWithMs);cancelled.restore(OperationState::Cancelled);cancelled.cancelled=true;cancelled.settings=settings.snapshot();if(ledger.saveOperation(cancelled))return 2;
 }
 HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);
 // Diagnostics packages save into the catalog's temporary state; the upload
 // destination's check is answered here, so nothing reaches the network.
 DiagnosticsBundles bundles(operations,data.filePath("state"));bundles.setDestinationTest([](const QString&,std::function<void(Error)> done){done({});});fixture.server.setDiagnosticsBundles(&bundles);ErrorLog errorLog(operations);fixture.server.setErrorLog(&errorLog);JsonReply loadFolders;fixture.setup.setProviderSetup([&](const QString& kind,const Destination& destination,const QJsonObject&,JsonReply reply,auto){if(destination.providerId=="sftp"&&kind=="inspectAccount"){const auto key=destination.settings.value("keyFile").toString();reply({},{{"line",key.isEmpty()?QString("Connects to files.example.com:2222 as alice with key id_ed25519 (agent)"):"Connects to files.example.com:2222 as alice with key "+QFileInfo(key).fileName()}});return;}loadFolders=std::move(reply);});QJsonObject catalogUpdate,catalogText,catalogShortcuts{{"holder","gnome"},{"available",true},{"bindings",QJsonObject{{"region",QJsonObject{{"requested","Ctrl+1"},{"actual",QJsonArray{"Ctrl+1"}},{"bound",true},{"state","bound"}}},{"window",QJsonObject{{"requested","Ctrl+2"},{"actual",QJsonArray{"Ctrl+2"}},{"bound",true},{"state","bound"}}},{"desktop",QJsonObject{{"requested","Ctrl+3"},{"actual",QJsonArray{"Ctrl+3"}},{"bound",true},{"state","bound"}}},{"clipboard",QJsonObject{{"requested","Ctrl+4"},{"actual",QJsonArray{"Ctrl+4"}},{"bound",true},{"state","bound"}}},{"edit",QJsonObject{{"requested","Ctrl+5"},{"actual",QJsonArray{"Ctrl+5"}},{"bound",true},{"state","bound"}}},{"monitor",QJsonObject{{"requested","Ctrl+6"},{"actual",QJsonArray{"Ctrl+6"}},{"bound",true},{"state","bound"}}},{"scroll",QJsonObject{{"requested","Ctrl+7"},{"actual",QJsonArray{"Ctrl+7"}},{"bound",true},{"state","bound"}}}}}};fixture.server.setUiDiagnostics([&]{const QJsonObject available{{"available",true}};return QJsonObject{{"update",catalogUpdate},{"trayAvailable",true},{"shortcuts",catalogShortcuts},{"capabilities",QJsonObject{{"text",catalogText},{"source",QJsonObject{{"adapter","gnome-wayland"},{"capture",QJsonObject{{"region",available},{"window",available},{"desktop",available}}},{"shortcuts",catalogShortcuts}}},{"providers",QJsonObject{{"proton-drive",QJsonObject{}}}},{"encryptedRegion",QJsonObject{{"shown",true},{"checkRequired",false},{"profileId","synthetic-proton"}}},{"uploadFiles",QJsonObject{{"encrypt",true},{"encryptedEntry",QJsonObject{{"shown",true}}}}}}}};});fixture.session.refreshSnapshot();if(!waitUntil([&]{return fixture.session.diagnostics()["capabilities"].toObject()["providers"].toObject().contains("proton-drive");}))return 2;native.cover();MainWindow window(fixture.session);window.resize(1440,960);window.show();auto* list=window.findChild<QListView*>("historyList");if(!list||!waitUntil([&]{return list->model()->rowCount()==8;})){qCritical("Synthetic history did not load");return 2;}list->selectionModel()->select(list->model()->index(0,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);list->setCurrentIndex(list->model()->index(0,0));
 // The compact tier is shared API; show it before individual surfaces adopt it.
 {
  Ui::Surface specimen("bg");auto* rows=new QVBoxLayout(&specimen);rows->setContentsMargins(Ui::space(Ui::Space::xl),Ui::space(Ui::Space::xl),Ui::space(Ui::Space::xl),Ui::space(Ui::Space::xl));rows->setSpacing(Ui::space(Ui::Space::l));
  for(const bool compact:{false,true}){auto* caption=Ui::label({},"section");rows->addWidget(caption);auto* row=new QHBoxLayout;row->setSpacing(Ui::space(Ui::Space::s));
   for(const auto* role:{"primary","lead","secondary","quiet"}){auto* button=new QPushButton(role,&specimen);Ui::role(button,role);if(compact)button->setProperty("uiDensity","compact");row->addWidget(button);}
   auto* combo=new QComboBox(&specimen);combo->addItems({"Compatible MP4","Smaller WebM"});if(compact)combo->setProperty("uiDensity","compact");row->addWidget(combo);auto* tool=Ui::toolButton("Start here","trim-in","quiet",&specimen);if(compact)tool->setProperty("uiDensity","compact");row->addWidget(tool);rows->addLayout(row);auto* measured=row->itemAt(0)->widget();measured->ensurePolished();caption->setText(QString("%1 · %2 px / %3 px%4").arg(compact?"Compact":"Standard").arg(measured->sizeHint().height()).arg(measured->font().pixelSize()).arg(compact?" Regular":""));
  }
  specimen.adjustSize();specimen.show();putgd::test::settle(30);if(!inventoryOnly()&&!steadyGrab(specimen).save(catalogShard().path(output,"00-control-tiers.png")))return 2;
 }
 {
  Ui::Surface specimen("bg");auto* rows=new QVBoxLayout(&specimen);rows->setContentsMargins(Ui::space(Ui::Space::xl),Ui::space(Ui::Space::xl),Ui::space(Ui::Space::xl),Ui::space(Ui::Space::xl));rows->setSpacing(Ui::space(Ui::Space::l));
  rows->addWidget(Ui::label("Inactive actions and readable locked values","section"));auto* row=new QHBoxLayout;row->setSpacing(Ui::space(Ui::Space::s));
  auto* active=new QPushButton("Start here",&specimen);row->addWidget(active);auto* inactive=new QPushButton("Start here",&specimen);inactive->setEnabled(false);row->addWidget(inactive);
  auto* locked=new QComboBox(&specimen);locked->addItem("Forever");Ui::setLocked(locked,true);locked->setEnabled(false);row->addWidget(locked);auto* unavailable=new QComboBox(&specimen);unavailable->addItem("Unavailable");unavailable->setEnabled(false);row->addWidget(unavailable);rows->addLayout(row);
  specimen.adjustSize();specimen.show();putgd::test::settle(30);if(!inventoryOnly()&&!steadyGrab(specimen).save(catalogShard().path(output,"00-inactive-locked-controls.png")))return 2;
 }
 QJsonArray captures,skippedCaptures;auto save=[&](const QString& name,const std::function<void()>& prepare={}){
  // Discarded frames replay focus, scroll pose, busy phase and any
  // preview poll that would otherwise stop when Settings hides.
  // A shard decides in the capture's scroll pose, since that can bring a path into view.
  if(prepare&&catalogShard().active())prepare();
  const bool keep=catalogShard().claim(name);
  // Child sweeps are unsharded. Keep the original clocks for deliberately
  // in-flight work and the external opener, which has a separate callback.
  const bool readyWait=inventoryOnly()&&catalogShard().active()
   &&name!="47-history-filtering"&&name!="61-credential-store-pending"
   &&name!="69a-history-saving-copy"&&name!="61-history-browser-failure";
  const bool mainPreview=name=="05-settings-advanced"||name=="settings-general-compact";
  if(keep||mainPreview){
   if(keep){
    if(!readyWait||!window.history()->isVisible())settleForFrame(name);
   }else{
    // Dispatch status before the next event turn picks up the usage
    // request a stale reply starts. Old totals can still look ready.
    app.processEvents();
   }
   app.processEvents();
   // Hiding Settings drops the 500 ms poll. Later frames include hidden text.
   if(mainPreview||(inventoryOnly()&&name.endsWith("settings-advanced-1060"))){
    auto* usage=window.findChild<QLabel*>("previewUsage");
    auto* scan=window.findChild<QPushButton*>("scanPreviews");
    auto* cancel=window.findChild<QPushButton*>("cancelPreviews");
    if(!usage||!scan||!cancel||!waitUntil([&]{
     return !usage->text().isEmpty()&&cancel->isHidden()&&!scan->isHidden()&&scan->isEnabled();
    })){
     qCritical("Preview storage did not settle for %s",qPrintable(name));
     return false;
    }
   }
  }
  if(keep){
   // Both stores report success on two pages. Leaving Destinations clears
   // its receipt, but an already hidden Settings page gets no Hide event.
   // Wait for expiry at the first frame each shard keeps after either store.
   if(name=="10-history-compact"||name=="10a-history-compact-preview-focus"
      ||name=="46-history-maintenance-compact"||name=="s3-presigned-links"
      ||name=="settings-general-compact"||name=="settings-update-privacy"
      ||name=="settings-shortcuts-compact"||name=="11-advanced-compact"){
    auto* settingsView=window.settings();
    auto* layer=settingsView->findChild<QWidget*>("feedbackLayer",Qt::FindDirectChildrenOnly);
    auto* content=window.findChild<QWidget*>("destinationContent");
    auto* destination=content?content->findChild<QWidget*>("feedbackLayer",Qt::FindDirectChildrenOnly):nullptr;
    if(!layer||!destination||!waitUntil([&]{
     if(!layer->isHidden()||!destination->isHidden())return false;
     // The hint can refresh before setup.inspect delivers the receipt.
     const auto state=settingsView->saveViewState();
     return !state.contains("stateError")&&state.value("setupJobs").toArray().isEmpty();
    })){
     qCritical("Store feedback did not settle for %s",qPrintable(name));
     return false;
    }
   }
   if(readyWait&&!waitForMainInventory(window,name))return false;
  }
  if(name.startsWith("01a-history-preview-focus")||name=="10a-history-compact-preview-focus"){window.activateWindow();auto* focusedPreview=window.findChild<QLabel*>("historyPreview");if(QGuiApplication::platformName()=="offscreen"&&!focusedPreview->isVisible()){if(keep)skippedCaptures.append(catalogShard().tagged(QJsonObject{{"state",name},{"reason","inspector_hidden"}}));return true;}
   // #2240: reach the preview as a keyboard user does, by Tab from the details' back or close button,
   // once the window is active. Focus set while it is inactive lands wherever activation leaves it.
   if(!waitUntil([&]{return window.isActiveWindow();}))return false;auto* closer=window.findChild<QWidget*>("historyDetailsBack");if(!closer||!closer->isVisible())closer=window.findChild<QWidget*>("historyDetailsClose");
   if(!closer)return false;closer->setFocus(Qt::OtherFocusReason);if(!waitUntil([&]{return closer->hasFocus();}))return false;
   // From Back, Tab on to Close; from Close the preview must be the next stop.
   auto* close=window.findChild<QWidget*>("historyDetailsClose");for(int step=0;step<6&&!close->hasFocus();++step){QTest::keyClick(QApplication::focusWidget(),Qt::Key_Tab);app.processEvents();}
   if(!close->hasFocus())return false;QTest::keyClick(close,Qt::Key_Tab);app.processEvents();
   if(!focusedPreview->hasFocus())return false;
   // #2248: one lap of Tab from the preview back to it: every stop is a control a user can see and
   // a screen reader can name, so no Tab lands on an invisible, unnamed scroll area.
   for(int step=0;step<100;++step){QTest::keyClick(QApplication::focusWidget(),Qt::Key_Tab);app.processEvents();auto* stop=QApplication::focusWidget();if(!stop)return false;if(stop==focusedPreview)break;
    // On screen: its rectangle clipped by every ancestor (visibleRegion leaves out children, so a list
    // whose viewport covers it would count as hidden).
    QRect shown=stop->rect();for(auto* w=stop;w&&!w->isWindow();w=w->parentWidget()){shown=QRect(w->mapToParent(shown.topLeft()),shown.size()).intersected(w->parentWidget()->rect());}
    auto* accessible=QAccessible::queryAccessibleInterface(stop);if(!stop->isVisible()||shown.isEmpty()||!accessible||accessible->text(QAccessible::Name).trimmed().isEmpty()){qCritical("%s: Tab stops on %s (%s), which shows nothing or has no name",qPrintable(name),qPrintable(stop->objectName()),stop->metaObject()->className());return false;}}
   if(!focusedPreview->hasFocus())return false;}if(name=="01-history-list"||name=="10-history-compact"){auto* selectedPreview=window.findChild<QLabel*>("historyPreview");if(!selectedPreview||!waitUntil([&]{return !selectedPreview->pixmap().isNull();}))return false;}
  if(!keep){if(prepare)prepare();freezeBusy(window);captures.append(QJsonObject{{"file",name+".png"}});return true;}
  // The selected preview's arrival relayouts the inspector; steadyGrab waits for the list's thumbnails.
  if(!readyWait)putgd::test::settle(100);
  app.processEvents();
  if(!checkSteppers(window))return false;const auto image=steadyGrab(window,prepare);if(!catalogShard().verify(name))return false;const auto path=catalogShard().path(output,name+".png");if(!image.save(path))return false;if(!native.step(window,name)||!writeInventory(output,name,window))return false;captures.append(QJsonObject{{"file",name+".png"},{"controls",name+".controls.json"},{"width",image.width()},{"height",image.height()}});return true;};
 // The command band (council 2026-11-14): its renders at 1,320 px, at the
 // default 1,440 px window and at 1,060 px, and what fitBand measured. The enlarged-text pair
 // comes from a second run of this catalog (PUTGD_CATALOG_BAR_ONLY, below).
 const auto commandBand=[&](const QList<std::pair<QString,QSize>>& states,const QString& report)->bool{
  QJsonArray sizes;auto* band=window.findChild<QWidget*>("silverActions");
  const auto measure=[&](const QString& state){
   QJsonArray commands;for(auto* button:band->findChildren<QToolButton*>("captureActionButton"))if(button->isVisible())commands.append(QJsonObject{{"action",button->property("captureAction").toString()},{"label",button->text()},{"accessibleName",button->accessibleName()},{"rect",QJsonArray{button->x(),button->y(),button->width(),button->height()}},{"sizeHint",button->sizeHint().width()}});
   // History rows the list shows whole: the minimum height keeps four.
   int rows=0;auto* history=window.findChild<QListView*>("historyList");for(int row=0;row<history->model()->rowCount();++row){const auto rect=history->visualRect(history->model()->index(row,0));if(rect.isValid()&&history->viewport()->rect().contains(rect))++rows;}
   sizes.append(QJsonObject{{"state",state},{"textScale",Ui::textScale()},{"window",QJsonArray{window.width(),window.height()}},{"minimum",QJsonArray{window.minimumWidth(),window.minimumHeight()}},{"band",QJsonArray{band->width(),band->height()}},{"wrapped",window.findChild<QWidget*>("silverCommands")->property("stacked").toBool()},{"historyRowsVisible",rows},{"commands",commands}});
  };
  const auto before=window.size();window.navigate("history");
  for(const auto& [name,size]:states){window.resize(size);if(!save(name))return false;measure(name);}
  window.resize(before);putgd::test::settle(100);
  QSaveFile file(catalogShard().path(output,report));return file.open(QIODevice::WriteOnly)&&file.write(QJsonDocument(sizes).toJson())>0&&file.commit();
 };
 // The window sizes the width sweep renders and the page overflow gate checks.
 const QList<QSize> sweepSizes{{1060,680},{1440,880},{1920,1080},{2560,1440}};
 // #2259's rule on one surface: at each of SIZES, nothing visible ends past the side of its scroll area.
 const auto overflowGate=[&](QWidget& root,const QString& state,const QList<QSize>& sizes){
  const auto before=root.size();bool whole=true;
  for(const auto& size:sizes){root.resize(size);putgd::test::settle(inventoryOnly()?40:150);app.processEvents();if(inventoryOnly())layoutFrame(root);
   for(const auto& value:overflowing(root)){const auto o=value.toObject();whole=false;qCritical("%s at %dx%d, text x%.2f: %s ends at %d past its %d px viewport",qPrintable(state),root.width(),root.height(),Ui::textScale(),qPrintable(o["name"].toString()+":"+o["class"].toString()),o["right"].toInt(),o["viewport"].toInt());}}
  root.resize(before);putgd::test::settle(inventoryOnly()?40:150);app.processEvents();if(inventoryOnly())layoutFrame(root);return whole;};
 // #2179 Share as one page: History states
 // Pages in Other files, each one History entry: an encrypted shared page with seven captioned items, an untitled
 // plain page without a preview, a page that failed before it was built (Edit page), a file with no copy left
 // (Share as one page disabled with the resident's reason) and a text item that can go on a page. Its own
 // history, so the main one keeps its rows. The deletion confirmations carry delete.prepare's onPages.
 // Run once per data folder name (DataDir wants an empty one). CAPTURE saves the images; GATE checks each state
 // against #2259's overflow rule at the width sweep's sizes (the gate runs at both text sizes, from the large-text part).
 const auto pageHistoryStates=[&](const QString& dirName,bool capture,bool gate)->bool{
  DataDir pageData(dirName);if(!pageData.isValid())return false;SettingsService pageSettings(pageData.filePath("synthetic-config.json"),[](const QString&,const QJsonObject&){return Error{};});if(!pageSettings.save(config,{}))return false;
  // An S3 destination that can delete exactly what it stored, so a shared page's inspector offers Delete from destination….
  struct PageCatalogS3 final:StorageProvider {
   ProviderCapabilities capabilities(const Destination&)const override{ProviderCapabilities c;c.conditionalCreate=true;c.conditionalReplace=true;c.conditionalDelete=true;c.stat=true;c.remove=true;c.urls=true;c.deletionEffect="Deletes exactly this object. Other objects in the bucket remain.";return c;}
   QString serializationKey(const Destination&,const QJsonObject&,const QString& name)const override{return name;}
   Error validateSettings(const QJsonObject&)const override{return {};}
   void checkName(const Destination&,const QString& name,std::function<void(NameCheck)> done,std::shared_ptr<std::atomic_bool> = {})override{done({"absent",{{"syntheticName",name}},{},{}});}
   void upload(const UploadRequest&,std::function<void(UploadResult)> done)override{done({"failed",{},{"synthetic_only","Catalog destinations take no uploads",{}}});}
   void stat(const StorageReceipt&,std::function<void(StatResult)> done)override{done({"unknown",{},{}});}
   void reconcile(const UploadRequest&,std::function<void(StatResult)> done)override{done({"unknown",{},{}});}
   void remove(const DeleteRequest&,DurableCheckpoint,std::function<void(DeleteResult)> done)override{done({"failed",{},{"synthetic_only","No remote objects exist",{}}});}
  };
  ProviderRegistry pageRegistry;pageRegistry.add("s3",std::make_shared<PageCatalogS3>());Source pageSource;OperationService pageOperations(pageData.filePath("data"),pageSettings,pageRegistry,pageSource);installCatalogText(pageOperations);if(!waitUntil([&]{return pageOperations.ready();}))return false;
  const auto archive=config["profiles"].toArray().last().toObject();const Destination bucket{"s3","synthetic-archive","synthetic-revision",archive["settings"].toObject(),archive["credentials"].toObject()};
  const auto notesPath=pageData.filePath("notes.txt");{QFile notes(notesPath);if(!notes.open(QIODevice::WriteOnly)||notes.write("Reset steps\n")<=0)return false;}
  const QJsonArray resetItems{QJsonObject{{"name","settings-destinations.png"},{"type","image/png"},{"size",182311},{"caption","Open Destinations."}},QJsonObject{{"name","forget-menu.png"},{"type","image/png"},{"size",90112},{"caption",""}},
   QJsonObject{{"name","confirm.webm"},{"type","video/webm"},{"size",4120331},{"caption","Select Remove destination, then confirm.\nFiles already uploaded stay at the destination."}},
   QJsonObject{{"name","destinations-empty.png"},{"type","image/png"},{"size",64512},{"caption","The list is empty."}},QJsonObject{{"name","add-destination.png"},{"type","image/png"},{"size",71680},{"caption","Select Add destination to set it up again."}},
   QJsonObject{{"name","test-upload.png"},{"type","image/png"},{"size",58368},{"caption",""}},QJsonObject{{"name","done.png"},{"type","image/png"},{"size",40960},{"caption","Done."}}};
  const auto manifestItems=[](int count){QJsonArray items;for(int i=0;i<count;++i)items.append(QJsonObject{{"name",QString("step-%1.png").arg(i+1)},{"type","image/png"},{"size",40960+i*1024},{"caption",""}});return items;};
  const auto pageOperation=[&](const QString& id,const QString& name,int age,const QJsonArray& items,bool encrypted,bool uploaded,const QString& preview){
   Operation op;op.id=id;op.action="page";op.created=now.addSecs(-age).toString(Qt::ISODateWithMs);op.restore(uploaded?OperationState::Completed:OperationState::Failed);op.settings=pageSettings.snapshot();op.destination=bucket;op.copyStatus=uploaded?"copied":"not_requested";
   qint64 content=4;QJsonArray sources;for(int i=0;i<items.size();++i){content+=items[i].toObject().value("size").toInteger();sources.append(QJsonObject{{"historyId",QString("%1-source-%2").arg(id).arg(i)},{"operationId",QString("%1-source-op-%2").arg(id).arg(i)},{"sha256",QString(64,'b')},{"bytes",items[i].toObject().value("size")}});}
   OperationItem item;item.artifact.id=id+"-file";item.artifact.name=name;item.artifact.mime=HistoryModel::pageMime;item.artifact.category="other";item.artifact.bytes=content;item.artifact.previewPath=preview;item.local.status="disabled";
   item.uploadStatus=uploaded?"uploaded":"failed";item.remoteStatus=uploaded?"present":"not_requested";
   if(uploaded){item.receipt.destination=bucket;item.receipt.publicationId=id;item.receipt.objectReference={{"schemaVersion",1},{"key","Q7mz2PaX0bLk.html"},{"versionId",""},{"sha256",QString(64,'a')},{"bytes",double(content*4/3)}};item.receipt.directUrl="https://files.example.com/Q7mz2PaX0bLk.html";}
   else item.error={"page_item_changed","Item 3 (clip.webm) changed after you selected Share, so the upload didn't start. Select Edit page to fix it.",{{"index",2}}};
   if(encrypted)item.encrypt={{"status","encrypted"},{"key",QString("v1.")+"synthetic-catalog"+"-key"},{"page",QJsonObject{{"id",id+"-page"},{"name","Q7mz2PaX0bLk.html"},{"mime","text/html"},{"bytes",double(content*4/3)}}}};
   auto json=item.toJson();json["page"]=QJsonObject{{"manifest",QJsonObject{{"v",1},{"title",name.startsWith("Page · ")?QString():name},{"items",items}}},{"items",sources},{"encrypted",encrypted},{"contentBytes",double(content)},{"pageBytes",double(content*4/3)},{"built",false}};
   op.items.append(OperationItem::fromJson(json));return op;};
  {HistoryStore ledger(pageOperations.databasePath());
   for(const auto& op:{pageOperation("synthetic-page-reset","Reset a destination",120,resetItems,true,true,data.filePath("synthetic-preview-4.png")),pageOperation("synthetic-page-untitled","Page · 3 items",900,manifestItems(3),false,true,{}),pageOperation("synthetic-page-failed","Onboarding steps",1800,[&]{auto items=manifestItems(4);items[2]=QJsonObject{{"name","clip.webm"},{"type","video/webm"},{"size",1048576},{"caption","Then select Forget."}};return items;}(),false,false,data.filePath("synthetic-preview-6.png"))})if(ledger.saveOperation(op))return false;
   for(const auto& [id,name,mime,category,age,path]:QList<std::tuple<QString,QString,QString,QString,int,QString>>{{"synthetic-page-pdf","release-checklist.pdf","application/pdf","other",2700,QString()},{"synthetic-page-notes","notes.txt","text/plain","text",3300,notesPath}}){
    Operation op;op.id=id;op.action="files";op.created=now.addSecs(-age).toString(Qt::ISODateWithMs);op.restore(OperationState::Completed);op.settings=pageSettings.snapshot();op.destination=bucket;
    OperationItem item;item.artifact.id=id+"-file";item.artifact.name=name;item.artifact.mime=mime;item.artifact.category=category;item.artifact.bytes=path.isEmpty()?212992:QFileInfo(path).size();item.local.status=path.isEmpty()?"disabled":"saved";item.local.path=path;item.uploadStatus="uploaded";item.remoteStatus="present";
    item.receipt.destination=bucket;item.receipt.publicationId=id;item.receipt.objectReference={{"schemaVersion",1},{"key",name},{"versionId",""},{"sha256",QString(64,'c')},{"bytes",double(item.artifact.bytes)}};item.receipt.directUrl="https://files.example.com/"+name;op.items.append(item);if(ledger.saveOperation(op))return false;}}
  HistoryService pageHistory(pageOperations);UiSessionFixture pageFixture(pageSettings,pageOperations,pageHistory);MainWindow view(pageFixture.session);view.resize(1440,960);view.show();view.navigate("history");
  auto* model=qobject_cast<HistoryModel*>(view.findChild<QListView*>("historyList")->model());auto* page=view.history();
  // This capture sequence runs in *every* main shard. Keep the initial
  // category load and both overflow sweeps on their original schedules.
  const bool mainInventory=inventoryOnly()&&capture&&!gate;
  auto drive=[&](const QJsonObject& params){
   bool done=false;page->command(params,[&](Error e,QJsonObject){if(e)qWarning()<<"catalog ui.history"<<params<<e.code;done=true;});
   waitUntil([&]{return done;});
   if(!mainInventory||params.value("action")=="showCategory")putgd::test::settle(200);
   else putgd::test::settle(0);
   return waitUntil([&]{return !model->busy();});
  };
  auto grab=[&](const QString& name){
   if(mainInventory){if(!waitForMainInventory(view,name))return false;}
   else{settleForFrame(name);app.processEvents();}
   const auto image=steadyGrab(view);if(!image.save(catalogShard().path(output,name+".png"))||!writeInventory(output,name,view))return false;captures.append(QJsonObject{{"file",name+".png"},{"controls",name+".controls.json"},{"width",image.width()},{"height",image.height()}});return true;};
  // Each state is captured, checked against the overflow rule at the width sweep's window sizes, or both.
  auto shoot=[&](const QString& name){return (!capture||grab(name))&&(!gate||overflowGate(view,name,sweepSizes));};
  auto pageState=[&]{return page->historyState()["pageShare"].toObject();};
  drive({{"action","showCategory"},{"category","text+other"}});if(!waitUntil([&]{return !model->busy()&&model->rowCount()==5;})){qCritical("#2179 page history did not load");return false;}
  // The resident must keep and give back a page's manifest (OperationItem.page); without it these states mean nothing.
  {bool recognised=false;for(int row=0;row<model->rowCount();++row){const auto record=model->record(row);if(record["id"]=="synthetic-page-reset-file")recognised=HistoryModel::isPage(record)&&HistoryModel::pageItemCount(record)==7;}if(!recognised){qCritical("#2179 the seeded page record wasn't recognised: the resident dropped its page");return false;}}
  drive({{"action","select"},{"ids",QJsonArray{"synthetic-page-reset-file"}}});drive({{"action","closeDetails"}});if(!shoot("history-page-row"))return false;
  drive({{"action","openDetails"}});if(!waitUntil([&]{const auto inspector=pageState()["inspector"].toObject();return inspector["isPage"].toBool()&&inspector["items"].toArray().size()==7&&inspector["showAllVisible"].toBool();})){qCritical("#2179 the page inspector didn't list the page's items");return false;}
  // A shared S3 page with delete capabilities offers Delete from destination….
  if(!waitUntil([&]{auto* remove=view.findChild<QPushButton*>("deleteHistoryRemote");return remove&&remove->isVisible();})){qCritical("#2179 the shared page's inspector didn't offer Delete from destination…");return false;}
  if(!shoot("history-page-inspector"))return false;
  drive({{"action","select"},{"ids",QJsonArray{"synthetic-page-failed-file"}}});if(!waitUntil([&]{return pageState()["inspector"].toObject()["recovery"].toString()=="Edit album";})||!shoot("history-page-failed"))return false;
  // An unfinished album of four rows, as ui.snapshot reports it: Add to unfinished album, and an item's reason it
  // can't go in an album. History has no draft button (council 2026-12-02); the bar and the tray carry the count.
  {QJsonObject snapshot;pageFixture.server.dispatch({{"schemaVersion",1},{"requestId","page-draft"},{"session",pageFixture.server.socketPath()},{"method","ui.snapshot"},{"params",QJsonObject{}}},[&](Error error,QJsonObject data){if(!error)snapshot=data;});if(!waitUntil([&]{return !snapshot.isEmpty();}))return false;
   snapshot["pageDraft"]=QJsonObject{{"revision",7},{"rows",4}};pageFixture.session.applySnapshot(snapshot);}
  drive({{"action","select"},{"ids",QJsonArray{"synthetic-page-pdf-file"}}});if(!waitUntil([&]{return !pageState()["inspector"].toObject()["unavailableReason"].toString().isEmpty();})){qCritical("#2179 no pageAddable reason for an item with no copy left");return false;}if(!shoot("history-page-unavailable"))return false;
  drive({{"action","clearSelection"}});if(!waitUntil([&]{return pageState()["unfinishedAlbumRows"].toInt()==4;}))return false;
  drive({{"action","select"},{"ids",QJsonArray{"synthetic-page-notes-file","synthetic-page-untitled-file"}}});drive({{"action","closeDetails"}});if(!waitUntil([&]{const auto action=pageState()["action"].toObject();return action["label"]=="Add to unfinished album"&&action["enabled"].toBool();})||!shoot("history-page-add-to-draft"))return false;
  drive({{"action","clearSelection"}});
  // The gallery: the badge sits at the picture's lower right, opposite the recovery action.
  drive({{"action","setView"},{"view","gallery"}});if(!shoot("history-page-gallery"))return false;drive({{"action","setView"},{"view","list"}});
  if(!capture)return true;
  // Deleting a page, one item on a page, and a batch of a page with two of its items (one also on an untitled page).
  {const auto receipt=[&](const QString& key){StorageReceipt r;r.destination=bucket;r.publicationId=key;r.objectReference={{"schemaVersion",1},{"key",key},{"versionId",""},{"sha256",QString(64,'a')},{"bytes",36000}};return r.toJson();};
   const QJsonObject reset{{"historyId","synthetic-page-reset-file"},{"title","Reset a destination"},{"itemCount",7},{"deletable",true},{"state","uploaded"}},untitled{{"historyId","synthetic-page-untitled-file"},{"title",""},{"itemCount",3},{"deletable",true},{"state","uploaded"}};
   const QHash<QString,QString> names{{"synthetic-page-reset-file","Reset a destination"},{"synthetic-step-1","settings-destinations.png"},{"synthetic-step-2","forget-menu.png"}};const QSet<QString> pages{"synthetic-page-reset-file"};
   const QJsonObject pageTarget{{"historyId","synthetic-page-reset-file"},{"receipt",receipt("Q7mz2PaX0bLk.html")}};
   const QJsonObject first{{"historyId","synthetic-step-1"},{"receipt",receipt("screenshots/settings-destinations.png")},{"onPages",QJsonArray{reset}}},second{{"historyId","synthetic-step-2"},{"receipt",receipt("screenshots/forget-menu.png")},{"onPages",QJsonArray{reset,untitled}}};
   // One item on two pages: one put.gd can delete and one whose upload status is unknown.
   auto unsure=untitled;unsure["state"]="unknown";unsure["deletable"]=false;unsure["destinationLabel"]="Project archive";
   const QJsonObject onTwo{{"historyId","synthetic-step-2"},{"receipt",receipt("screenshots/forget-menu.png")},{"onPages",QJsonArray{reset,unsure}}};
   for(const auto& [name,targets]:QList<std::pair<QString,QJsonArray>>{{"history-page-delete-confirmation",QJsonArray{pageTarget}},{"history-page-item-delete-confirmation",QJsonArray{first}},{"history-page-item-delete-two-pages",QJsonArray{onTwo}},{"history-page-delete-batch",QJsonArray{pageTarget,first,second}}}){
    QPointer<QDialog> confirmation=HistoryWindow::deletionConfirmation(&view,{{"targets",targets},{"acknowledgement",QString(64,'0')}},names,config["profiles"].toArray(),0,pages);confirmation->show();putgd::test::settle(150);app.processEvents();
    if(!confirmation->findChild<QLabel*>("deleteConfirmationPagesLine")||!saveDialog(output,name,*confirmation,captures))return false;delete confirmation.data();}}
  return true;
 };
 // #2179 Share as one page: the composer's states over fixed draft answers (it doesn't follow the resident here).
 // VISIT gets each state's name, answer, a step before the window shows and one after; the About part captures
 // them, and the page overflow gate checks them at both text sizes.
 using ComposerStep=std::function<void(PageComposer&)>;
 const auto composerStates=[&](const std::function<bool(const QString&,const QJsonObject&,const ComposerStep&,const ComposerStep&)>& visit)->bool{
  const auto grabComposer=[&](const QString& name,const QJsonObject& answer,const ComposerStep& prepare={},const ComposerStep& shown={}){return visit(name,answer,prepare,shown);};
  using pagecatalog::Item;const auto preview=[&](int i){return data.filePath(QString("synthetic-preview-%1.png").arg(i));};
  const auto team=pagecatalog::destination("synthetic-team","Team bucket","s3","passed");
  const auto proton=pagecatalog::unavailable("synthetic-proton","Proton Drive","proton-drive","Proton Drive share links open in Proton's own viewer, which can't show a put.gd page.");
  const QList<Item> guide{{"settings-destinations.png","image/png",182311,"Open Destinations.",preview(0)},{"forget-menu.png","image/png",90112,{},preview(1)},
   {"confirm.webm","video/webm",4120331,"Select Remove destination, then confirm.\nFiles already uploaded stay at the destination.",preview(2)}};
  // Three captioned items, Encrypt on, the second row's caption focused.
  if(!grabComposer("page-composer",pagecatalog::answer("Reset a destination",guide,{team,proton},"synthetic-team",true),[](PageComposer& c){if(const auto captions=c.findChildren<QPlainTextEdit*>("pageRowCaption");captions.size()>1)QTimer::singleShot(0,captions[1],[field=captions[1]]{field->setFocus(Qt::TabFocusReason);});}))return false;
  // The same window after a live switch to the other theme: rows, previews, glyphs and the padlock follow.
  {const auto scheme=Theme::scheme();const auto other=scheme==Theme::Scheme::Dark?Theme::Scheme::Light:Theme::Scheme::Dark;
   QList<Item> switched=guide;switched[2].encryptedSource=true;
   const bool ok=grabComposer("page-composer-theme-switched",pagecatalog::answer("Reset a destination",switched,{team,proton},"synthetic-team",false),{},[&](PageComposer&){Theme::setScheme(other);});
   Theme::setScheme(scheme);if(!ok)return false;}
  // A row with no copy left (read-only caption, only Remove), and an item uploaded encrypted on a plain page.
  QList<Item> problems{guide[0],{"old-dashboard.png","image/png",412000,"The dashboard before the reset.",{},false,"cleaned_up"}};problems[0].encryptedSource=true;
  if(!grabComposer("page-composer-problems",pagecatalog::answer("Reset a destination",problems,{team,proton},"synthetic-team",false)))return false;
  // The default destination can show pages but hasn't passed its check: it stays chosen and Share waits.
  if(!grabComposer("page-composer-untested",pagecatalog::answer({},{guide[0]},{pagecatalog::destination("synthetic-team","Team bucket","s3","untested","on"),proton},"synthetic-team")))return false;
  // Over 64 MB: how far over, and the item that pushes it over.
  const QList<Item> large{{"clip.webm","video/webm",52LL*1024*1024,"The whole reset, start to finish.",preview(3)},{"capture-1.png","image/png",12LL*1024*1024,{},preview(4)},{"capture-2.png","image/png",7LL*1024*1024+200*1024,{},preview(5)}};
  if(!grabComposer("page-composer-over-limit",pagecatalog::answer("Reset a destination",large,{team},"synthetic-team",false)))return false;
  if(!grabComposer("page-composer-empty",pagecatalog::answer({},{},{team,proton},"synthetic-team")))return false;
  // Council 2026-12-02: Make an album from images… chose four images and they are being copied (past 400 ms).
  if(!grabComposer("page-composer-adding",pagecatalog::answer({},{},{team,proton},"synthetic-team"),{},[](PageComposer& c){c.addImages({"/home/synthetic/Pictures/a.png","/home/synthetic/Pictures/b.png","/home/synthetic/Pictures/c.png","/home/synthetic/Pictures/d.png"});}))return false;
  // An unfinished album from Edit as new album, with images from this computer added to it: the quiet line names the
  // album it came from, Add images… sits beside it, and the add's left-out files are named.
  {QList<Item> local{guide[0],{"whiteboard.jpg","image/jpeg",2300000,"The plan on the whiteboard.",preview(6)},{"diagram.png","image/png",410000,{},preview(7)}};local[1].local=true;local[2].local=true;
   auto unfinished=pagecatalog::answer("Reset a destination, second take",local,{team,proton},"synthetic-team",false,"synthetic-team");
   auto draft=unfinished["draft"].toObject();draft["editKind"]="editAsNew";draft["fromPage"]="synthetic-page-reset-file";draft["fromTitle"]="Reset a destination";unfinished["draft"]=draft;
   unfinished["added"]=2;unfinished["leftOut"]=QJsonArray{QJsonObject{{"path","/home/synthetic/Pictures/notes.txt"},{"name","notes.txt"},{"reason","not_image"}},QJsonObject{{"path","/home/synthetic/Pictures/panorama.png"},{"name","panorama.png"},{"reason","over_size_limit"},{"limitBytes",double(64LL*1024*1024)}}};
   if(!grabComposer("page-composer-unfinished",unfinished,[&](PageComposer& c){c.showAdded(unfinished);}))return false;}
  // Proton Drive is the default and can't show pages, so the page goes to the first one that can; an item from
  // Proton Drive on a page that isn't encrypted is said under the band.
  QList<Item> fromProton{guide[0],guide[1]};fromProton[1].protonSource=true;
  if(!grabComposer("page-composer-encrypted-note",pagecatalog::answer("Reset a destination",fromProton,{proton,team},"synthetic-proton",false)))return false;
  // A custom uploader without a deletion URL, right after History added three items to two.
  {auto added=pagecatalog::answer("Release notes",{guide[0],guide[1],guide[2],{"menu.png","image/png",64000,{},preview(6)},{"result.png","image/png",88000,{},preview(7)}},{pagecatalog::destination("synthetic-uploader","Team uploader","custom-http","passed","off",false)},"synthetic-uploader",false);
   added["added"]=3;added["leftOut"]=QJsonArray{QJsonObject{{"historyId","synthetic-page"},{"name","Reset a destination"},{"reason","page"}}};
   if(!grabComposer("page-composer-custom-uploader",added,[&](PageComposer& c){c.showAdded(added);}))return false;}
  // At the default size: one blocking reason (a custom uploader whose check failed over plain http) and two notes,
  // all whole above and under the band; the item list gives way first.
  {auto uploader=pagecatalog::destination("synthetic-zipline","Zipline","custom-http","failed","off",false);
   uploader["check"]=QJsonObject{{"state","failed"},{"reason","The link address isn't https. On plain http anyone on the network path could replace the page."}};
   if(!grabComposer("page-composer-check-failed",pagecatalog::answer("Release notes",{guide[0],guide[1],guide[2]},{uploader},"synthetic-zipline",false)))return false;}
  // #2288: the size it opens at on a 1080p screen, at that width and at its narrowest: one item is no taller than it
  // needs, six show whole, twenty take 85% of the screen's height and the list scrolls.
  for(const int n:{1,6,20}){const auto answer=pagecatalog::answer("Release notes",pagecatalog::numbered(n,preview),{team},"synthetic-team",false);
   if(!grabComposer(QStringLiteral("page-composer-items-%1").arg(n),answer))return false;
   if(!grabComposer(QStringLiteral("page-composer-items-%1-narrow").arg(n),answer,{},[](PageComposer& c){c.resize(c.minimumWidth(),c.height());}))return false;}
  return true;
 };
 const auto composerGate=[&]{return composerStates([&](const QString& name,const QJsonObject& answer,const ComposerStep& prepare,const ComposerStep& shown){
  PageComposer composer(fixture.session);composer.setLive(false);composer.setScreenRoom(pagecatalog::screenRoom);composer.apply(answer);if(prepare)prepare(composer);composer.show();
  if(!waitUntil([&]{return !composer.previewsLoading();}))return false;
  // The offline composer queues its opening size correction and band layout
  // on the next event turn. Use the overflow sweep's layout interval before
  // reading the opening size and again after any change to the shown window.
  const auto settleComposer=[&]{
   putgd::test::settle(inventoryOnly()?40:200);app.processEvents();
   if(inventoryOnly())layoutFrame(composer);
  };
  settleComposer();
  // As the capture does: the theme-switched state is checked after its switch.
  if(shown){shown(composer);settleComposer();}
  // Its own size, the narrow window the enlarged-text capture uses, and the sweep's two smaller window sizes.
  const bool whole=overflowGate(composer,name,{composer.size(),QSize(Ui::scaled(420),Ui::scaled(560)),sweepSizes[0],sweepSizes[1]});composer.hide();return whole;});};
 // Every page surface against #2259's rule: the large-text part runs it at the default text size and its
 // enlarged-text child again, so neither the main shards nor the width sweep's shard grow.
 const auto pageSurfacesGate=[&]{return pageHistoryStates("pgx",false,true)&&composerGate();};
 // Responsive layout (visual-language.md): every main-window page at the minimum, default and two
 // wide window sizes, with what each page measured: its content columns and any label that wraps.
 // Runs in its own process (PUTGD_CATALOG_WIDTHS_ONLY, from the widths part below), once per text size.
 const auto responsiveSweep=[&](const QString& prefix)->bool{
  QJsonArray report;bool clipped=false;const auto before=window.size();
  QList<std::pair<QString,QSize>> sizes;for(const auto& size:sweepSizes)sizes.append({QString::number(size.width()),size});
  const auto measure=[&](const QString& state){
   QJsonArray wrapped,columns;
   for(auto* label:window.findChildren<QLabel*>()){if(!label->isVisible()||!label->wordWrap()||label->text().isEmpty()||label->visibleRegion().isEmpty())continue;const auto metrics=label->fontMetrics();const int advance=metrics.horizontalAdvance(label->buddy()?QString(label->text()).replace("&&","&"):label->text());if(advance<=label->width()||label->text().contains('\n'))continue;wrapped.append(QJsonObject{{"name",label->objectName()},{"text",label->text().left(80)},{"width",label->width()},{"advance",advance}});}
   for(auto* widget:window.findChildren<QWidget*>())if(widget->isVisible()&&(widget->objectName().endsWith("PreferenceColumn")||widget->objectName()=="historyList"||widget->objectName()=="historyInspectorScroll")){QJsonObject column{{"name",widget->objectName()},{"x",widget->mapTo(&window,QPoint()).x()},{"width",widget->width()}};
    for(auto* flow:widget->findChildren<QWidget*>())if(auto* cards=dynamic_cast<Ui::CardColumns*>(flow->layout());cards&&flow->isVisible())column[flow->objectName()]=cards->columns();
    int stacked=0;for(auto* row:widget->findChildren<QWidget*>())if(row->isVisible()&&row->property("stacked").toBool()&&row->property("preferenceRow").toBool())++stacked;column["stackedRows"]=stacked;columns.append(column);}
   // Anything visible that ends past the side of the scroll area it sits in is cut off.
   const auto overflow=overflowing(window);
   report.append(QJsonObject{{"state",state},{"textScale",Ui::textScale()},{"window",QJsonArray{window.width(),window.height()}},{"columns",columns},{"wrapped",wrapped},{"overflow",overflow}});
   // #2258: nothing on a main-window page may be cut off at any of these sizes.
   for(const auto& value:overflow){const auto o=value.toObject();qCritical("%s: %s ends at %d past its %d px viewport",qPrintable(state),qPrintable(o["name"].toString()+":"+o["class"].toString()),o["right"].toInt(),o["viewport"].toInt());clipped=true;}};
  const auto shoot=[&](const QString& name){if(!save(name))return false;measure(name);return true;};
  auto* tabs=window.findChild<QTabWidget*>("settingsTabs");
  for(const auto& [suffix,size]:sizes){
   window.resize(size);putgd::test::settle(100);
   window.navigate("history");window.history()->command({{"action","setView"},{"view","list"}},[](Error,QJsonObject){});list->selectionModel()->select(list->model()->index(0,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);list->setCurrentIndex(list->model()->index(0,0));window.history()->command({{"action","openDetails"}},[](Error,QJsonObject){});
   if(!shoot(prefix+"history-list-"+suffix))return false;
   window.history()->command({{"action","setView"},{"view","gallery"}},[](Error,QJsonObject){});if(!shoot(prefix+"history-gallery-"+suffix))return false;
   window.history()->command({{"action","openDetails"}},[](Error,QJsonObject){});if(!shoot(prefix+"history-gallery-details-"+suffix))return false;
   window.history()->command({{"action","setView"},{"view","list"}},[](Error,QJsonObject){});window.history()->command({{"action","openDetails"}},[](Error,QJsonObject){});
   window.navigate("destinations");if(!shoot(prefix+"destinations-"+suffix))return false;
   window.navigate("settings");if(!tabs)tabs=window.findChild<QTabWidget*>("settingsTabs");if(!tabs)return false;
   for(const auto& [key,name]:QList<std::pair<QString,QString>>{{"General","general"},{"Capture","capture"},{"Output","save-share"},{"Text","text"},{"Shortcuts","hotkeys"},{"Advanced","advanced"},{"Errors","errors"}}){if(key=="Errors"){for(int i=0;i<tabs->count();++i)if(tabs->tabText(i)==key)tabs->setCurrentIndex(i);}else if(!settingsPage(tabs,key))return false;putgd::test::settle(60);if(!shoot(prefix+"settings-"+name+"-"+suffix))return false;}
  }
  // An Error log entry with its next steps, after the states above (they show nothing selected).
  {window.navigate("settings");for(int i=0;i<tabs->count();++i)if(tabs->tabText(i)=="Errors")tabs->setCurrentIndex(i);auto* table=window.findChild<QTreeWidget*>("errorLogTable");if(!table||!waitUntil([&]{return table->topLevelItemCount()>=2;}))return false;table->setCurrentItem(table->topLevelItem(1));
   if(!waitUntil([&]{return window.findChild<QWidget*>("errorLogDetails")->isVisible();}))return false;
   for(const auto& [suffix,size]:sizes){window.resize(size);putgd::test::settle(100);if(!shoot(prefix+"settings-errors-details-"+suffix))return false;}}
  // The longer S3 form, last, so the Proton states above keep their loaded account.
  window.navigate("destinations");if(auto* destinations=window.findChild<QListWidget*>("destinationList");destinations&&destinations->count()>1)destinations->setCurrentRow(1);else return false;
  for(const auto& [suffix,size]:sizes){window.resize(size);putgd::test::settle(100);if(!shoot(prefix+"destinations-s3-"+suffix))return false;}
  window.resize(before);window.navigate("history");putgd::test::settle(100);
  QSaveFile file(catalogShard().path(output,prefix+"responsive-measurements.json"));return file.open(QIODevice::WriteOnly)&&file.write(QJsonDocument(report).toJson())>0&&file.commit()&&!clipped;
 };
 if(qEnvironmentVariableIsSet("PUTGD_CATALOG_WIDTHS_ONLY")){
  {auto* preview=window.findChild<QLabel*>("historyPreview");if(!preview||!waitUntil([&]{return !preview->pixmap().isNull();}))return 2;}
  window.navigate("destinations");auto* destinations=window.findChild<QListWidget*>("destinationList");if(!destinations)return 2;destinations->setCurrentRow(0);if(!waitUntil([&]{return bool(loadFolders);}))return 2;std::exchange(loadFolders,{})({},{{"accountRootUid","synthetic-root"},{"accountEmail","designer@example.invalid"},{"folders",QJsonArray{QJsonObject{{"uid","synthetic-folder"},{"name","put.gd"}}}}});putgd::test::settle(200);
  if(!responsiveSweep({}))return 2;
  if(inventoryOnly()&&(!skippedCaptures.isEmpty()||source.reads!=0||captures.isEmpty()))return 2;
  QSaveFile file(catalogShard().path(output,"widths-captures.json"));if(!file.open(QIODevice::WriteOnly)||file.write(QJsonDocument(captures).toJson())<=0||!file.commit())return 2;
  return source.reads==0?0:2;
 }
 if(qEnvironmentVariableIsSet("PUTGD_CATALOG_BAR_ONLY")){
  if(!commandBand({{"82-command-band-large-text",{1440,880}},{"83-command-band-large-text-narrow",{1060,680}}},"command-band-measurements-large-text.json"))return 2;
  // #2240: at enlarged text the default window is compact, so details open over the list;
  // Tab from their back button must reach the preview.
  {window.navigate("history");auto* preview=window.findChild<QLabel*>("historyPreview");if(!preview||!waitUntil([&]{return !preview->pixmap().isNull();}))return 2;
   window.history()->command({{"action","openDetails"}},[](Error,QJsonObject){});if(!waitUntil([&]{return preview->isVisible();})||!save("01a-history-preview-focus-large-text"))return 2;
   window.history()->command({{"action","closeDetails"}},[](Error,QJsonObject){});}
  {
   // #1898: the sensitive text prompt's four choices at enlarged text: one row where the screen has room, else two.
   QImage capture(960,540,QImage::Format_RGB32);capture.fill(QColor("#1e1e1e"));
   {QPainter painter(&capture);painter.setFont(Ui::monoFont(28));painter.setPen(QColor("#e6e6e6"));painter.drawText(40,120,"$ pay --card");painter.fillRect(QRect(240,150,420,44),Qt::black);}
   SensitivePrompt::Model found;found.findings.found={{"card",1},{"key",1}};found.preview=capture;found.destination="Upload to Project archive · Shared link";found.falseAlarmAllowed=true;
   SensitivePrompt prompt(std::move(found));prompt.show();
   if(!inventoryOnly())putgd::test::settle(300);
   app.processEvents();
   const auto image=steadyGrab(prompt);if(!image.save(catalogShard().path(output,"70e-sensitive-prompt-large-text.png")))return 2;
   captures.append(QJsonObject{{"file","70e-sensitive-prompt-large-text.png"},{"width",image.width()},{"height",image.height()}});prompt.hide();
  }
  {
   // #2179: the composer at enlarged text in a narrow window: the band wraps into To and Encrypt, then Discard, the total and Share.
   const auto preview=data.filePath("synthetic-preview-0.png");
   auto answer=pagecatalog::answer("Reset a destination",{{"settings-destinations.png","image/png",182311,"Open Destinations.",preview},{"forget-menu.png","image/png",90112,{},data.filePath("synthetic-preview-1.png")}},
    {pagecatalog::destination("synthetic-team","Team bucket","s3","untested","passphrase")},"synthetic-team",true);
   PageComposer composer(fixture.session);composer.setLive(false);composer.setScreenRoom(pagecatalog::screenRoom);composer.apply(answer);composer.show();composer.resize(Ui::scaled(420),Ui::scaled(560));
   if(!waitUntil([&]{return !composer.previewsLoading();}))return 2;
   if(!inventoryOnly())putgd::test::settle(300);
   app.processEvents();
   const auto image=steadyGrab(composer);if(!image.save(catalogShard().path(output,"page-composer-large-text.png")))return 2;
   captures.append(QJsonObject{{"file","page-composer-large-text.png"},{"width",image.width()},{"height",image.height()}});composer.hide();
  }
  // #2288: the size the composer opens at on a 1080p screen at enlarged text, for 1, 6 and 20 items, at that width and
  // at its narrowest.
  for(const int n:{1,6,20})for(const bool narrow:{false,true}){
   const auto answer=pagecatalog::answer("Release notes",pagecatalog::numbered(n,[&](int i){return data.filePath(QString("synthetic-preview-%1.png").arg(i));}),{pagecatalog::destination("synthetic-team","Team bucket","s3","passed")},"synthetic-team",false);
   PageComposer composer(fixture.session);composer.setLive(false);composer.setScreenRoom(pagecatalog::screenRoom);composer.apply(answer);composer.show();if(narrow)composer.resize(composer.minimumWidth(),composer.height());
   if(!waitUntil([&]{return !composer.previewsLoading();}))return 2;
   if(!inventoryOnly())putgd::test::settle(300);
   app.processEvents();
   const auto name=QStringLiteral("page-composer-items-%1%2-large-text.png").arg(n).arg(narrow?"-narrow":"");
   const auto image=steadyGrab(composer);if(!image.save(catalogShard().path(output,name)))return 2;
   captures.append(QJsonObject{{"file",name},{"width",image.width()},{"height",image.height()}});composer.hide();
  }
  // #2151: the three pages split from Capture at enlarged text, at the default and the minimum window
  // size: rail names wrap rather than elide, the kinds show with the check on, and the no-output
  // warning's two buttons stack when they don't fit side by side.
  {const auto before=window.size();window.navigate("settings");auto* tabs=window.findChild<QTabWidget*>("settingsTabs");if(!tabs)return 2;
   for(const auto& [size,suffix]:QList<std::pair<QSize,QString>>{{QSize(1440,960),QString()},{QSize(1060,680),QString("-compact")}}){window.resize(size);putgd::test::settle(100);
    for(const auto& [key,name]:QList<std::pair<QString,QString>>{{"Capture","settings-capture"},{"Output","settings-save-share"},{"Text","settings-text-redaction"}}){if(!settingsPage(tabs,key))return 2;putgd::test::settle(60);if(!save(name+"-large-text"+suffix))return 2;}}
   auto* scroll=settingsPage(tabs,"Text");auto* check=window.findChild<QCheckBox*>("sensitiveTextCheck");if(!scroll||!check)return 2;check->setChecked(true);putgd::test::settle(80);scroll->ensureWidgetVisible(window.findChild<QWidget*>("sensitiveTextKind_name"),0,40);if(!save("settings-sensitive-kinds-large-text-compact"))return 2;check->setChecked(false);
   scroll=settingsPage(tabs,"Output");auto* destination=window.findChild<QComboBox*>("defaultCaptureDestination");auto* keep=window.findChild<QCheckBox*>("keepUploadCopies");if(!scroll||!destination||!keep)return 2;destination->setCurrentIndex(destination->findData(QString{}));keep->setChecked(false);
   if(!waitUntil([&]{return window.findChild<QWidget*>("captureOutputBlock")->isVisible();}))return 2;putgd::test::settle(80);scroll->verticalScrollBar()->setValue(0);if(!save("settings-no-output-large-text-compact"))return 2;
   keep->setChecked(true);window.resize(before);}
  // #2179: the page surfaces pass #2259's overflow rule at enlarged text too.
  if(!pageSurfacesGate())return 2;
  if(inventoryOnly()&&(!skippedCaptures.isEmpty()||source.reads!=0||captures.isEmpty()))return 2;
  QSaveFile file(catalogShard().path(output,"large-text-captures.json"));if(!file.open(QIODevice::WriteOnly)||file.write(QJsonDocument(captures).toJson())<=0||!file.commit())return 2;
  return source.reads==0?0:2;
 }
 const bool recordOnly=qEnvironmentVariableIsSet("PUTGD_CATALOG_RECORD_ONLY");
 const bool editorOnly=qEnvironmentVariableIsSet("PUTGD_CATALOG_EDITOR_ONLY");
 if(!recordOnly){
 if(!editorOnly){
 if(catalogShard().enter("main-1",captures)){
 auto* preview=window.findChild<QLabel*>("historyPreview");if(!preview||!waitUntil([&]{return !preview->pixmap().isNull();}))return 2;
 if(QGuiApplication::platformName()=="offscreen"){
  if(!captureTrayMenus(output,captures))return 2;
  QMenu status(&window);auto* information=status.addAction("Uploading… 50% · 2 MB of 4 MB");information->setEnabled(false);information->setProperty("visualRole","information");status.addSeparator();status.addAction("Cancel upload");status.addSeparator();status.addAction("History");status.show();putgd::test::settle(20);if(!steadyGrab(status).save(catalogShard().path(output,"00-tray-upload-status.png"))||!writeInventory(output,"00-tray-upload-status",status))return 2;status.close();
  QMenu menu(&window);menu.addAction("All actions: Shared link · R&&D · No local copy")->setEnabled(false);menu.addAction("Capture region && edit: Nothing is saved or uploaded")->setEnabled(false);menu.addSeparator();menu.addAction("Change output");menu.show();putgd::test::settle(20);const auto image=steadyGrab(menu);if(!image.save(catalogShard().path(output,"00-output-menu-literal-ampersand.png"))||!writeInventory(output,"00-output-menu-literal-ampersand",menu))return 2;captures.append(QJsonObject{{"file","00-output-menu-literal-ampersand.png"},{"controls","00-output-menu-literal-ampersand.controls.json"},{"width",image.width()},{"height",image.height()}});menu.close();
 }
 if(!save("01-history-list"))return 2;
 if(!commandBand({{"80-command-band-1320",{1320,880}},{"80a-command-band-1440",{1440,880}},{"81-command-band-1060",{1060,680}}},"command-band-measurements.json"))return 2;
 // Council 2026-12-02 (amendment 2): the unfinished album's badge on Make an album, its count and "•" for typed text only.
 {const auto before=window.size();window.resize(1440,880);// A whole ui.snapshot with the draft's counts set, so the window keeps everything else the resident reports.
  const auto draft=[&](int rows,bool typed){QJsonObject snapshot;fixture.server.dispatch({{"schemaVersion",1},{"requestId","album-badge"},{"session",fixture.server.socketPath()},{"method","ui.snapshot"},{"params",QJsonObject{}}},[&](Error error,QJsonObject data){if(!error)snapshot=data;});
   if(!waitUntil([&]{return !snapshot.isEmpty();}))return false;snapshot["pageDraft"]=QJsonObject{{"revision",double(100+rows*2+typed)},{"rows",rows},{"typed",typed}};fixture.session.applySnapshot(snapshot);putgd::test::settle(60);return true;};
  if(!draft(4,true)||!save("80b-command-band-album-badge")||!draft(0,true)||!save("80c-command-band-album-typed")||!draft(0,false))return 2;window.resize(before);putgd::test::settle(100);}
 // The header menus and the capture delay submenu.
 if(QGuiApplication::platformName()=="offscreen"){
  const auto popup=[&](QMenu* menu,QWidget* anchor,const QString& name){if(!menu||!anchor)return false;menu->popup(anchor->mapToGlobal(anchor->rect().bottomLeft()));putgd::test::settle(100);const auto image=steadyGrab(*menu);const auto rows=catalogMenuRows(*menu);QSaveFile controls(catalogShard().path(output,name+".controls.json"));if(!rows||!image.save(catalogShard().path(output,name+".png"))||!controls.open(QIODevice::WriteOnly)||controls.write(QJsonDocument(QJsonObject{{"width",menu->width()},{"height",menu->height()},{"class","QMenu"},{"controls",*rows},{"keys",QJsonArray{}}}).toJson())<=0||!controls.commit())return false;captures.append(QJsonObject{{"file",name+".png"},{"controls",name+".controls.json"},{"width",image.width()},{"height",image.height()}});menu->close();return true;};
  QToolButton* region=nullptr;for(auto* button:window.findChildren<QToolButton*>("captureActionButton"))if(button->property("captureAction")=="region")region=button;
  if(!popup(window.findChild<QMenu*>("captureRegionMenu"),region,"84-capture-region-menu"))return 2;
  // #2183: Capture region & edit's ▾: Capture scrolling region & edit, then the existing-image sources.
  {QToolButton* edit=nullptr;for(auto* button:window.findChildren<QToolButton*>("captureActionButton"))if(button->property("captureAction")=="edit")edit=button;
   if(!popup(window.findChild<QMenu*>("editSourceMenu"),edit,"84b-capture-edit-menu"))return 2;}
  // Council 2026-12-02: Copy text's ▾ (Copy image from region), Upload clipboard's (Upload files…, Upload encrypted
  // files…) and Make an album's (Make an album from images…). The encrypted rows show: the catalog's resident says so.
  {const auto button=[&](const QString& action){QToolButton* found=nullptr;for(auto* candidate:window.findChildren<QToolButton*>("captureActionButton"))if(candidate->property("captureAction")==action)found=candidate;return found;};
   if(!popup(window.findChild<QMenu*>("copyTextMenu"),button("text"),"84c-copy-text-menu")||!popup(window.findChild<QMenu*>("uploadClipboardMenu"),button("clipboard"),"84d-upload-clipboard-menu")||!popup(window.findChild<QMenu*>("albumMenu"),button("album"),"84e-album-menu"))return 2;}
  const auto delay=[&](int seconds){auto doc=settings.document();auto prefs=doc["preferences"].toObject();prefs["captureDelaySeconds"]=seconds;doc["preferences"]=prefs;if(!settings.save(doc,settings.revision()))return false;auto* control=window.findChild<QMenu*>("captureDelayMenu");return control&&waitUntil([&]{return control->title()==commandtext::delayTitle(seconds);});};
  const auto before=window.size();window.resize(1440,880);
  if(!delay(5)||!save("85-command-band-delay-set"))return 2;
  if(!popup(window.findChild<QMenu*>("captureDelayMenu"),region,"86-capture-delay-menu"))return 2;
  if(!delay(0))return 2;window.resize(before);putgd::test::settle(100);
 }
 if(QGuiApplication::platformName()=="offscreen"){
  auto* header=window.findChild<Ui::WindowHeader*>("windowHeader");header->setButtonLayout(WindowButtons::fromGSettings("close,minimize,maximize:"));if(!save("01b-history-left-window-buttons"))return 2;header->setButtonLayout(WindowButtons::instance().layout());
 }

 {auto* preview=window.findChild<QLabel*>("historyPreview");const bool open=!preview->isVisible();if(open)window.history()->command({{"action","openDetails"}},[](Error,QJsonObject){});preview->setFocus(Qt::TabFocusReason);if(!save("01a-history-preview-focus"))return 2;if(open)window.history()->command({{"action","closeDetails"}},[](Error,QJsonObject){});list->setFocus();}
 if(QGuiApplication::platformName()=="offscreen"){auto* header=window.findChild<QWidget*>("windowHeader");const QPoint at(header->width()/2,header->height()-4);QContextMenuEvent event(QContextMenuEvent::Mouse,at,header->mapToGlobal(at));app.sendEvent(header,&event);auto* menu=header->findChild<QMenu*>("windowContextMenu");if(!menu)return 2;putgd::test::settle(40);const auto shot=compositeFrame(window,menu);if(!shot.save(catalogShard().path(output,"settings-header-context-menu.png")))return 2;menu->close();}

 list->selectionModel()->select(list->model()->index(1,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);list->setCurrentIndex(list->model()->index(1,0));{auto* inspector=window.findChild<QScrollArea*>("historyInspectorScroll");if(!waitUntil([&]{return window.findChild<QLabel*>("historyTitle")->text().startsWith("Quarterly");}))return 2;putgd::test::settle(50);inspector->verticalScrollBar()->setValue(inspector->verticalScrollBar()->maximum());if(!save("52-history-long-inspector"))return 2;inspector->verticalScrollBar()->setValue(0);}list->selectionModel()->select(list->model()->index(0,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);list->setCurrentIndex(list->model()->index(0,0));
 list->selectionModel()->select(list->model()->index(2,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);list->setCurrentIndex(list->model()->index(2,0));if(!save("54-history-local-copy-guidance"))return 2;list->selectionModel()->select(list->model()->index(0,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);list->setCurrentIndex(list->model()->index(0,0));
 window.findChild<QToolButton*>("historyGridMode")->click();if(!save("02-history-gallery"))return 2;{list->selectionModel()->select(list->model()->index(3,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);list->setCurrentIndex(list->model()->index(3,0));list->scrollTo(list->currentIndex());if(!save("02a-history-gallery-retry"))return 2;auto* retry=window.findChild<QToolButton*>("historyRowPrimary");window.activateWindow();list->setFocus(Qt::TabFocusReason);app.processEvents();QTest::keyClick(list,Qt::Key_Tab);if(!waitUntil([&]{return retry->hasFocus();})||!save("02b-history-gallery-retry-focus"))return 2;list->selectionModel()->select(list->model()->index(0,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);list->setCurrentIndex(list->model()->index(0,0));list->scrollToTop();list->setFocus();}window.history()->command({{"action","openDetails"}},[](Error,QJsonObject){});if(!save("55-history-gallery-details"))return 2;window.history()->command({{"action","closeDetails"}},[](Error,QJsonObject){});if(!save("56-history-gallery-return"))return 2;window.findChild<QToolButton*>("historyListMode")->click();
 // History states of the 2026-10-26 design pass: active filters while collapsed,
 // a multi-selection strip, the remote-deletion confirmation and a search
 // with no match. Each returns the page to its first state.
 {auto* page=window.history();if(!page)return 2;page->showFailedUploads();if(!waitUntil([&]{return list->model()->rowCount()<8&&!page->historyState()["busy"].toBool();})||!save("40-history-filters-active"))return 2;
  list->selectionModel()->select(list->model()->index(0,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);list->setCurrentIndex(list->model()->index(0,0));if(!save("50-history-failure-recovery"))return 2;page->command({{"action","openDetails"}},[](Error,QJsonObject){});if(!save("50a-history-failure-inspector"))return 2;page->command({{"action","closeDetails"}},[](Error,QJsonObject){});// A closed pane in the wide list is a standing choice; the next states show it.
  if(!window.history()->historyState()["detailsWanted"].toBool())window.history()->command({{"action","toggleDetails"}},[](Error,QJsonObject){});window.findChild<QAction*>("historyAllFilters")->setChecked(true);if(!save("history-failed-filters-locked"))return 2;window.findChild<QAction*>("historyAllFilters")->setChecked(false);
  {HistoryWindow compact(fixture.session);compact.resize(Ui::scaled(616)+160,Ui::scaled(480));compact.show();compact.showFailedUploads();auto* rows=compact.findChild<QListView*>("historyList");if(!waitUntil([&]{return rows->model()->rowCount()==1;}))return 2;rows->selectionModel()->select(rows->model()->index(0,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);rows->setCurrentIndex(rows->model()->index(0,0));putgd::test::settle(100);const auto image=steadyGrab(compact);if(!image.save(catalogShard().path(output,"50b-history-failure-compact.png")))return 2;captures.append(QJsonObject{{"file","50b-history-failure-compact.png"},{"width",image.width()},{"height",image.height()}});compact.command({{"action","openDetails"}},[](Error,QJsonObject){});putgd::test::settle(100);const auto details=steadyGrab(compact);if(!details.save(catalogShard().path(output,"50c-history-failure-compact-inspector.png")))return 2;captures.append(QJsonObject{{"file","50c-history-failure-compact-inspector.png"},{"width",details.width()},{"height",details.height()}});}
  page->command({{"action","showCategory"},{"category","all"}},[](Error,QJsonObject){});if(!waitUntil([&]{return list->model()->rowCount()==8;}))return 2;
  window.findChild<QAction*>("historyAllFilters")->setChecked(true);if(!save("45-history-filters-expanded"))return 2;window.findChild<QAction*>("historyAddFilterremoteStatus")->trigger();{auto* remote=window.findChild<QComboBox*>("historyRemoteState");if(!remote)return 2;auto* scroll=window.findChild<QScrollArea*>("historyFiltersScroll");scroll->ensureWidgetVisible(remote);remote->showPopup();putgd::test::settle(80);auto* popup=remote->view()->window();const auto shot=compositeFrame(window,popup);if(!shot.save(catalogShard().path(output,"history-remote-groups.png")))return 2;captures.append(QJsonObject{{"file","history-remote-groups.png"},{"width",shot.width()},{"height",shot.height()}});remote->hidePopup();scroll->verticalScrollBar()->setValue(0);}for(const auto& key:{"from","to","mime","exactRemoteStatus"})window.findChild<QAction*>(QString("historyAddFilter")+key)->trigger();{auto* scroll=window.findChild<QScrollArea*>("historyFiltersScroll");putgd::test::settle(50);scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());if(!save("62-history-technical-filters"))return 2;scroll->verticalScrollBar()->setValue(0);}window.findChild<QToolButton*>("historyTechnicalFiltersExpanded")->setChecked(false);window.findChild<QAction*>("historyAllFilters")->setChecked(false);
  list->selectionModel()->select(QItemSelection(list->model()->index(1,0),list->model()->index(3,0)),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);if(!save("41-history-selection"))return 2;{const auto previous=window.size();window.resize(Ui::scaled(1800),960);if(!save("41a-history-selection-inspector"))return 2;window.resize(previous);}
  // The confirmation for two of the preview's uploads, as delete.prepare answers.
  QJsonArray targets;QHash<QString,QString> names;const auto model=qobject_cast<HistoryModel*>(list->model());
  for(int row:{1,2}){const auto file=model->record(row)["records"].toArray().first().toObject();names[file["id"].toString()]=file["name"].toString();auto receipt=file["receipt"].toObject();receipt["objectReference"]=QJsonObject{{"schemaVersion",1},{"key","screenshots/"+file["name"].toString()},{"versionId",QString("3HL4kqtJlcpXroDTDmJ%1rP0Ae").arg(row)},{"sha256",QString(64,'a')},{"bytes",36000}};
   targets.append(QJsonObject{{"historyId",file["id"]},{"receipt",receipt},{"effect","Deletes exactly this object version. Older versions and other objects in the bucket remain."}});}
  const auto beforeConfirmation=window.size();window.resize(1060,680);QPointer<QDialog> confirmation=HistoryWindow::deletionConfirmation(&window,{{"targets",targets},{"acknowledgement",QString(64,'0')},{"localCopiesPreserved",true},{"cacheNotice","Origin deletion does not invalidate browser or CDN caches"}},names,fixture.session.document()["profiles"].toArray(),1);
  confirmation->show();putgd::test::settle(450);app.processEvents();{if(!saveDialog(output,"42-history-delete-confirmation",*confirmation,captures))return 2;}delete confirmation.data();window.resize(beforeConfirmation);
  // Proton deletion is intentionally unsupported. A separate S3 receipt set
  // exercises the production dialog's affirmative action without deleting it.
  QJsonArray supportedTargets;const auto s3=config["profiles"].toArray().last().toObject();
  const Destination s3Destination{"s3","synthetic-archive",settings.revision(),s3["settings"].toObject(),s3["credentials"].toObject()};
  for(const auto& value:targets){auto target=value.toObject();auto receipt=target["receipt"].toObject();receipt["destination"]=s3Destination.toJson();receipt["directUrl"]=QJsonValue::Null;target["receipt"]=receipt;supportedTargets.append(target);}
  confirmation=HistoryWindow::deletionConfirmation(&window,{{"targets",supportedTargets}},names,config["profiles"].toArray());confirmation->show();putgd::test::settle(100);
  if(!confirmation->findChild<QPushButton*>("confirmActionButton")||!saveDialog(output,"confirm-history-delete-supported",*confirmation,captures))return 2;delete confirmation.data();
  {auto single=supportedTargets.first().toObject();auto receipt=single["receipt"].toObject();receipt["destination"]=QJsonObject{{"providerId","opaque"},{"profileId","synthetic-archive"}};receipt["objectReference"]=QJsonObject{{"opaqueIdentity","synthetic-target-token"}};single["receipt"]=receipt;single["effect"]="Removes the exact recorded file. Local copies and history remain.";
   confirmation=HistoryWindow::deletionConfirmation(&window,{{"targets",QJsonArray{single}}},names,config["profiles"].toArray());confirmation->show();if(!saveDialog(output,"confirm-history-delete-opaque-single",*confirmation,captures))return 2;delete confirmation.data();}
  confirmation=HistoryWindow::deletionConfirmation(&window,{{"targets",targets}},names,fixture.session.document()["profiles"].toArray());confirmation->setMaximumHeight(640);confirmation->resize(confirmation->width(),qMin(640,confirmation->height()));confirmation->findChild<QToolButton*>("deleteConfirmationDetailsExpanded")->setChecked(true);confirmation->show();putgd::test::settle(100);auto* targetScroll=confirmation->findChild<QScrollArea*>("deleteConfirmationTargets");targetScroll->verticalScrollBar()->setValue(targetScroll->verticalScrollBar()->maximum());putgd::test::settle(50);const auto technicalShot=singleFrame(*confirmation->findChild<QPlainTextEdit*>("deleteConfirmationDetails")->window());if(!technicalShot.save(catalogShard().path(output,"49-history-delete-details.png")))return 2;captures.append(QJsonObject{{"file","49-history-delete-details.png"},{"width",technicalShot.width()},{"height",technicalShot.height()}});delete confirmation.data();
  list->clearSelection();auto* search=window.findChild<QLineEdit*>("historySearch");fixture.client.replyDelayMs["history.list"]=1200;search->setText("quarterly budget");QMetaObject::invokeMethod(search,"returnPressed");if(!save("47-history-filtering"))return 2;if(!waitUntil([&]{return !page->historyState()["busy"].toBool();}))return 2;fixture.client.replyDelayMs.remove("history.list");search->setText("quarterly budget");QMetaObject::invokeMethod(search,"returnPressed");if(!waitUntil([&]{return list->model()->rowCount()==0&&!page->historyState()["busy"].toBool();})||!save("43-history-no-matches"))return 2;
  window.findChild<QPushButton*>("historyResetView")->click();if(!waitUntil([&]{return list->model()->rowCount()==8;}))return 2;
  fixture.client.failOnce["history.list"]={"synthetic_load","Couldn't read the history database on this computer.",{}};search->setText("Screenshot");QMetaObject::invokeMethod(search,"returnPressed");if(!waitUntil([&]{return window.findChild<QPushButton*>("historyRetryLoading")->isVisible();})||!save("51-history-loading-failure"))return 2;window.findChild<QPushButton*>("historyRetryLoading")->click();if(!waitUntil([&]{return list->model()->rowCount()>0&&!page->historyState()["busy"].toBool();}))return 2;search->clear();QMetaObject::invokeMethod(search,"returnPressed");if(!waitUntil([&]{return list->model()->rowCount()==8&&!page->historyState()["busy"].toBool();}))return 2;
  const auto file=model->record(0)["records"].toArray().first().toObject();QJsonObject deletion{{"id","synthetic-preview-deletion"},{"state","completed"},{"items",QJsonArray{QJsonObject{{"historyId",file["id"]},{"receipt",file["receipt"]},{"status","failed"},{"error",QJsonObject{{"code","synthetic_failure"},{"message","Connection interrupted. Retry deletion when the destination is available."}}}}}}};{HistoryStore ledger(operations.databasePath());if(ledger.saveDeletion(deletion))return 2;}page->refresh();if(!waitUntil([&]{return model->record(0)["deleteOperationId"]=="synthetic-preview-deletion";}))return 2;
  list->selectionModel()->select(list->model()->index(0,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);list->setCurrentIndex(list->model()->index(0,0));if(!waitUntil([&]{return !window.findChild<QPushButton*>("retryHistoryDeletion")->isHidden();}))return 2;auto* inspector=window.findChild<QScrollArea*>("historyInspectorScroll");inspector->verticalScrollBar()->setValue(0);if(!save("48-history-deletion-recovery"))return 2;
  auto settled=deletion["items"].toArray().first().toObject();settled["status"]="present";settled["error"]=QJsonObject{};deletion["items"]=QJsonArray{settled};{HistoryStore ledger(operations.databasePath());if(ledger.saveDeletion(deletion))return 2;}page->refresh();if(!waitUntil([&]{return window.findChild<QPushButton*>("retryHistoryDeletion")->isHidden();}))return 2;inspector->verticalScrollBar()->setValue(0);

  // An expired S3 receipt can offer explicit original-keychain unlock; no keyring IO in this synthetic render.
  {Operation expired;expired.id="synthetic-expired-s3";expired.created="2000-01-01T00:00:00.000Z";expired.restore(OperationState::Completed);expired.settings=settings.snapshot();
   OperationItem item;item.artifact.id="synthetic-expired-s3-file";item.artifact.name="Private screenshot.png";item.artifact.mime="image/png";item.artifact.category="images";item.artifact.previewPath=data.filePath("synthetic-preview-0.png");item.artifact.bytes=QFileInfo(item.artifact.previewPath).size();item.local={};item.local.status="saved";item.local.path=item.artifact.previewPath;item.uploadStatus="uploaded";item.remoteStatus="present";
   auto profile=config["profiles"].toArray()[1].toObject();auto storage=profile["settings"].toObject();storage["linkMode"]="presigned";
   item.receipt.destination={"s3","synthetic-archive","synthetic-revision",storage,{{"mode","keychain"},{"reference","synthetic-original-reference"}}};item.receipt.publicationId="synthetic-expired-publication";item.receipt.concurrencyToken="synthetic-etag";item.receipt.objectReference={{"schemaVersion",1},{"key","private.png"},{"versionId",""},{"sha256",QString(64,'a')},{"bytes",double(item.artifact.bytes)},{"linkExpiresAt","2000-01-02T00:00:00.000Z"}};item.receipt.directUrl="https://expired.example.invalid/private.png?X-Amz-Signature=synthetic-expired";expired.destination=item.receipt.destination;expired.items={item};
   {HistoryStore ledger(operations.databasePath());if(ledger.saveOperation(expired))return 2;}window.history()->refresh();if(!waitUntil([&]{return list->model()->rowCount()==9;}))return 2;
   window.history()->command({{"action","select"},{"ids",QJsonArray{item.artifact.id}}},[](Error,QJsonObject){});window.history()->command({{"action","openDetails"}},[](Error,QJsonObject){});
   if(!waitUntil([&]{return window.findChild<QPushButton*>("copyHistoryLink")->text()=="Refresh and copy link";}))return 2;
   fixture.client.failOnce["history.copyLink"]={"credential_setup_required","Credentials for this destination are locked or missing. Unlock saved credentials, or enter them again in Destinations if they were for this session only.",{}};window.findChild<QPushButton*>("copyHistoryLink")->click();if(!waitUntil([&]{return window.findChild<QPushButton*>("historyUnlockLinkCredentials")->isVisible();}))return 2;
   if(!save("s3-history-expired-unlock"))return 2;
   {HistoryStore ledger(operations.databasePath());if(ledger.expireBefore("2001-01-01T00:00:00.000Z"))return 2;}window.history()->refresh();if(!waitUntil([&]{return list->model()->rowCount()==8;}))return 2;
   list->selectionModel()->select(list->model()->index(0,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);list->setCurrentIndex(list->model()->index(0,0));
   if(!waitUntil([&]{return !window.findChild<QLabel*>("historyPreview")->pixmap().isNull();}))return 2;
   {auto* label=window.history()->findChild<QLabel*>("historyStatus");label->clear();label->hide();}
   window.history()->command({{"action","dismissNotice"}},[](Error,QJsonObject){});
  }
 }window.navigate("destinations");auto* destinations=window.findChild<QListWidget*>("destinationList");if(!destinations)return 2;destinations->setCurrentRow(0);if(!waitUntil([&]{return bool(loadFolders);}))return 2;std::exchange(loadFolders,{})({},{{"accountRootUid","synthetic-root"},{"accountEmail","designer@example.invalid"},{"folders",QJsonArray{QJsonObject{{"uid","synthetic-folder"},{"name","put.gd"}}}}});if(!waitUntil([&]{return window.findChild<QLabel*>("protonAccountStatus")->text().contains("designer@example.invalid");}))return 2;if(!save("03-destinations-proton"))return 2;{const auto size=window.size();auto* scroll=window.findChild<QScrollArea*>("destinationScroll");for(const bool compact:{false,true}){if(compact)window.resize(1060,680);reveal(scroll,window.findChild<QWidget*>("protonKeepPrivate"),40);if(!save(compact?"settings-radio-choices-compact":"settings-radio-choices"))return 2;}window.resize(size);scroll->verticalScrollBar()->setValue(0);}window.findChild<QPushButton*>("inspectProtonAccount")->click();
 // #2149: the loading strip fully open, on a pinned clock so the frame is the same every run.
 {auto* strip=window.findChild<Ui::ActivityStrip*>("protonLoading");if(!strip||!waitUntil([&]{return strip->active()&&strip->height()==strip->sizeHint().height()&&strip->height()>0;})){qCritical("The Proton loading strip did not open");return 2;}strip->setProperty("uiActivityClock",0.42);strip->update();if(!save("16-proton-loading-folders"))return 2;strip->setProperty("uiActivityClock",QVariant());
 if(!waitUntil([&]{return bool(loadFolders);}))return 2;std::exchange(loadFolders,{})({},{{"accountRootUid","synthetic-root"},{"folders",QJsonArray{QJsonObject{{"uid","synthetic-folder"},{"name","put.gd"}}}}});if(!waitUntil([&]{return strip->isHidden();}))return 2;}destinations->setCurrentRow(1);if(!save("04-destinations-s3"))return 2;
 {const auto size=window.size();auto* action=window.findChild<QPushButton*>("addDestinationCredentials");waitUntil([&]{return action&&action->isVisible();});if(action&&action->isVisible()){window.resize(1060,680);putgd::test::settle(100);window.activateWindow();action->click();if(!waitUntil([&]{return window.findChild<QLineEdit*>("credentialAccessKey")->hasFocus();})||!save("settings-add-credentials-focus"))return 2;window.resize(size);window.findChild<QScrollArea*>("destinationScroll")->verticalScrollBar()->setValue(0);}}
 catalogShard().enter("main-2",captures);
 window.navigate("settings");auto* tabs=window.findChild<QTabWidget*>("settingsTabs");if(!tabs)return 2;settingsPage(tabs,"Advanced");if(!save("05-settings-advanced"))return 2;
 // #1937: Unhinged mode on, in Advanced's Performance card (shown only; nothing saves).
 {auto* scroll=qobject_cast<QScrollArea*>(tabs->currentWidget());auto* unhinged=window.findChild<QCheckBox*>("unhingedMode");if(!scroll||!unhinged)return 2;{const QSignalBlocker quiet(unhinged);unhinged->setChecked(true);}putgd::test::settle(50);scroll->ensureWidgetVisible(unhinged,0,80);if(!save("settings-advanced-unhinged-mode"))return 2;{const QSignalBlocker quiet(unhinged);unhinged->setChecked(false);}scroll->verticalScrollBar()->setValue(0);}
 {settingsPage(tabs,"Errors");auto* table=window.findChild<QTreeWidget*>("errorLogTable");if(!table||!waitUntil([&]{return table->topLevelItemCount()>=3;}))return 2;if(!save("05f-settings-error-log"))return 2;
  window.settings()->errorLogCommand({{"action","select"},{"id","synthetic-error-deletion"}},[](Error,QJsonObject){});if(!waitUntil([&]{return window.findChild<QWidget*>("errorLogDetails")->isVisible();}))return 2;if(!save("05g-settings-error-log-entry"))return 2;
  settingsPage(tabs,"Advanced");}{auto* support=window.findChild<QToolButton*>("desktopSupportDetailsToggle");support->setChecked(true);auto* scroll=qobject_cast<QScrollArea*>(tabs->currentWidget());putgd::test::settle(50);scroll->ensureWidgetVisible(window.findChild<QWidget*>("desktopSupportDetails"),0,20);if(!save("settings-desktop-support-expanded"))return 2;
  // #1364: a desktop that draws click rings but not in window recordings (Budgie on labwc) names that here.
  window.settings()->showClickHighlights({{"available",true},{"route","labwc-mouse-binds"},{"drawnBy","recorder"},{"targets",QJsonArray{"monitor","desktop","region"}},{"targetReasons",QJsonObject{{"window","Window recordings on labwc can't highlight clicks. labwc's window capture has no cursor source and reports no window geometry."}}}});
  putgd::test::settle(50);scroll->ensureWidgetVisible(window.findChild<QWidget*>("desktopSupportDetails"),0,20);if(!save("settings-desktop-support-click-limits"))return 2;
  support->setChecked(false);scroll->verticalScrollBar()->setValue(0);}window.findChild<QToolButton*>("resourceLimitsToggle")->setChecked(true);if(!save("settings-resource-limits-expanded"))return 2;{auto* help=window.findChild<QToolButton*>("historyRetentionChoiceHelp");if(!help)return 2;help->setChecked(true);auto* scroll=qobject_cast<QScrollArea*>(tabs->currentWidget());putgd::test::settle(50);scroll->ensureWidgetVisible(window.findChild<QLabel*>("historyRetentionChoiceHelpText"),0,20);if(!save("settings-retention-help"))return 2;help->setChecked(false);scroll->verticalScrollBar()->setValue(0);}window.findChild<QToolButton*>("resourceLimitsToggle")->setChecked(false);
 {auto* scroll=qobject_cast<QScrollArea*>(tabs->currentWidget());auto* retention=window.findChild<QLineEdit*>("historyRetentionDays");putgd::test::settle(100);scroll->ensureWidgetVisible(retention,0,100);if(!save("settings-forever-retention"))return 2;scroll->verticalScrollBar()->setValue(0);auto* limit=window.findChild<QLineEdit*>("maxFileBytes");const auto before=limit->text();limit->setText("3");if(!save("settings-numeric-limit-unit"))return 2;limit->setText(before);}
 settingsPage(tabs,"Shortcuts");if(!save("06-settings-shortcuts"))return 2;
 // Redesigned Hotkeys states: conflict, System Settings changed + Restore, pending, command readiness,
 // generic Wayland unavailable banner with locked set/unset keys, and active recording.
 {auto* editor=window.settings()->shortcutEditor();if(!editor)return 2;
  const auto savedStatus=catalogShortcuts;
  const auto savedDoc=settings.document();
  {auto doc=savedDoc;auto acts=doc["actions"].toObject();
   auto setKey=[&](const QString& a,const QString& k){auto o=acts[a].toObject();o["shortcut"]=k;acts[a]=o;};
   setKey("region","Ctrl+Shift+1");setKey("window","Ctrl+Shift+2");setKey("desktop","Ctrl+Shift+3");
   setKey("regionencrypted","Ctrl+Shift+E");setKey("scroll","Ctrl+Alt+S");setKey("uploadfiles","Ctrl+Alt+U");
   doc["actions"]=acts;editor->setActions(acts);}
  editor->setCommandReadiness(QJsonObject{{"encryptedRegion",QJsonObject{{"shown",false},{"available",false},{"reason","Finish the Encrypted links check in Destinations first."},{"reasonCode","encrypt_check_required"}}},{"uploadFiles",QJsonObject{{"noDestination",false},{"encryptedCheckRequired",true},{"encryptedEntry",QJsonObject{{"shown",true}}}}}});
  catalogShortcuts=QJsonObject{
   {"holder","kde"},{"available",true},{"bindings",QJsonObject{
    {"region",QJsonObject{{"requested","Ctrl+Shift+1"},{"actual",QJsonArray{"Ctrl+Shift+1"}},{"bound",true},{"state","bound"}}},
    {"window",QJsonObject{{"requested","Ctrl+Shift+2"},{"actual",QJsonArray{}},{"bound",false},{"state","shortcut_conflict"}}},
    {"monitor",QJsonObject{{"requested","Ctrl+6"},{"actual",QJsonArray{"Ctrl+6"}},{"bound",true},{"state","bound"}}},
    {"desktop",QJsonObject{{"requested","Ctrl+Shift+3"},{"actual",QJsonArray{"Meta+F3"}},{"bound",true},{"state","changed"},{"previous","Ctrl+Shift+3"},{"settings","System Settings"}}},
    {"scroll",QJsonObject{{"requested","Ctrl+Alt+S"},{"actual",QJsonArray{}},{"bound",false},{"state","pending"}}},
    {"edit",QJsonObject{{"requested","Ctrl+5"},{"actual",QJsonArray{"Ctrl+5"}},{"bound",true},{"state","bound"}}},
    {"clipboard",QJsonObject{{"requested","Ctrl+4"},{"actual",QJsonArray{"Ctrl+4"}},{"bound",true},{"state","bound"}}},
    {"regionencrypted",QJsonObject{{"requested","Ctrl+Shift+E"},{"actual",QJsonArray{"Ctrl+Shift+E"}},{"bound",true},{"state","bound"}}},
    {"uploadfiles",QJsonObject{{"requested","Ctrl+Alt+U"},{"actual",QJsonArray{"Ctrl+Alt+U"}},{"bound",true},{"state","bound"}}},
   }}};
  editor->setStatus(catalogShortcuts);
  putgd::test::settle(60);if(!save("06a-settings-shortcuts-states"))return 2;
  catalogShortcuts=QJsonObject{{"holder","none"},{"available",false},{"bindings",QJsonObject{}}};
  editor->setStatus(catalogShortcuts);
  putgd::test::settle(60);if(!save("06b-settings-shortcuts-unavailable"))return 2;
  catalogShortcuts=savedStatus;
  editor->setStatus(savedStatus);
  editor->setActions(savedDoc["actions"].toObject());
  editor->setCommandReadiness(fixture.session.diagnostics()["capabilities"].toObject());
  std::function<void(Error)> ready;
  editor->setRecordingControl([&](bool active,std::function<void(Error)> reply){if(active)ready=std::move(reply);else if(reply)reply({});});
  if(auto* btn=editor->findChild<QPushButton*>("recordMonitorShortcut")){btn->click();if(ready)ready({});putgd::test::settle(60);if(!save("06c-settings-shortcuts-recording"))return 2;editor->cancelRecording();}
  editor->setRecordingControl([session=&fixture.session,editor](bool active,std::function<void(Error)> reply){session->setShortcutRecording(active,editor,std::move(reply));});
  putgd::test::settle(40);}
 settingsPage(tabs,"General");if(!save("07-settings-general"))return 2;
 // #2151: the three pages split from Capture, each from its title.
 // #2240: the local copies folder shows the catalog data folder; at enlarged text it reaches the page's
 // view only once the page has laid out, so wait for it before a shard claims the state.
 settingsPage(tabs,"Output");{auto* folder=window.findChild<QWidget*>("archiveRoot");if(!folder||!waitUntil([&]{return !folder->visibleRegion().isEmpty();}))return 2;}if(!save("08b-settings-save-share"))return 2;settingsPage(tabs,"Text");if(!save("08c-settings-text-redaction"))return 2;
 settingsPage(tabs,"Capture");if(!save("08-settings-capture"))return 2;{auto* scroll=qobject_cast<QScrollArea*>(tabs->currentWidget());scroll->ensureWidgetVisible(window.findChild<QWidget*>("scrollCaptureMaxHeight"),0,24);if(!save("settings-scroll-capture"))return 2;scroll->verticalScrollBar()->setValue(0);}
 // #2151: Custom file-name pattern, a right-chevron row under the naming rows on Save & share:
 // closed with its keyboard focus ring, then open.
 {auto* scroll=settingsPage(tabs,"Output");auto* toggle=window.findChild<QToolButton*>("customFileNamePatternToggle");if(!scroll||!toggle)return 2;window.activateWindow();toggle->setFocus(Qt::TabFocusReason);toggle->setAttribute(Qt::WA_KeyboardFocusChange);window.setAttribute(Qt::WA_KeyboardFocusChange);putgd::test::settle(40);scroll->ensureWidgetVisible(toggle,0,160);if(!save("settings-custom-name-pattern-focus"))return 2;}
 window.findChild<QToolButton*>("customFileNamePatternToggle")->setChecked(true);{auto* scroll=qobject_cast<QScrollArea*>(tabs->currentWidget());putgd::test::settle(40);scroll->ensureWidgetVisible(window.findChild<QWidget*>("customFileNamePattern"),0,24);if(!save("settings-custom-name-pattern"))return 2;window.findChild<QToolButton*>("customFileNamePatternToggle")->setChecked(false);scroll->verticalScrollBar()->setValue(0);}
// #1729: Random names set to random characters shows the length and character rows.
{auto* scroll=qobject_cast<QScrollArea*>(tabs->currentWidget());auto* mode=window.findChild<QComboBox*>("namingMode");auto* style=window.findChild<QComboBox*>("randomStyle");if(!mode||!style)return 2;const int modeBefore=mode->currentIndex(),styleBefore=style->currentIndex();mode->setCurrentIndex(mode->findData("generated"));putgd::test::settle(40);scroll->ensureWidgetVisible(style,0,120);if(!save("settings-random-name-uuid"))return 2;style->setCurrentIndex(style->findData("string"));putgd::test::settle(40);scroll->ensureWidgetVisible(window.findChild<QWidget*>("randomDigits"),0,120);if(!save("settings-random-name-string"))return 2;style->setCurrentIndex(styleBefore);mode->setCurrentIndex(modeBefore);scroll->verticalScrollBar()->setValue(0);}
// #984: the Screen recording section's frame rate, below Region selection.
{auto* scroll=settingsPage(tabs,"Capture");
 // #1363: the Capture delay section, between Region selection and Screen recording.
 putgd::test::settle(40);scroll->ensureWidgetVisible(window.findChild<QWidget*>("captureDelayShortcuts"),0,160);if(!save("settings-capture-delay"))return 2;
 // #1893: Capture style, off by default; turned on (Graphite) and then Custom with a gradient, each a draft Settings can keep.
 putgd::test::settle(40);scroll->ensureWidgetVisible(window.findChild<QWidget*>("captureStyleEnabled"),0,160);if(!save("settings-capture-style-off"))return 2;
 window.findChild<QCheckBox*>("captureStyleEnabled")->setChecked(true);
 {QJsonObject state;if(!waitUntil([&]{state=window.settings()->saveViewState();return !state.contains("stateError");}))return 2;}
 putgd::test::settle(80);scroll->ensureWidgetVisible(window.findChild<QWidget*>("captureStylePreview"),0,40);if(!save("settings-capture-style"))return 2;
 {auto* look=window.findChild<QComboBox*>("captureStyleLook");emit look->activated(look->findData("custom"));auto* backdrop=window.findChild<QComboBox*>("captureStyleBackdrop");emit backdrop->activated(backdrop->findData("gradient"));}
 {QJsonObject state;if(!waitUntil([&]{state=window.settings()->saveViewState();return !state.contains("stateError");}))return 2;}
 putgd::test::settle(80);scroll->ensureWidgetVisible(window.findChild<QWidget*>("captureStylePreview"),0,40);if(!save("settings-capture-style-custom"))return 2;
 window.findChild<QCheckBox*>("captureStyleEnabled")->setChecked(false);
 // #1804: Check captures for sensitive text before uploading, with its Look for kinds (Text & redaction since #2151).
 scroll=settingsPage(tabs,"Text");if(!scroll)return 2;
 // #2151: off, the card is the checkbox and its note; the kinds hide.
 putgd::test::settle(40);scroll->ensureWidgetVisible(window.findChild<QWidget*>("sensitiveTextCheck"),0,160);if(!save("settings-sensitive-off"))return 2;
 // Turned on, with its draft still a view state Settings can keep (#1804).
 window.findChild<QCheckBox*>("sensitiveTextCheck")->setChecked(true);
 {QJsonObject state;if(!waitUntil([&]{state=window.settings()->saveViewState();return !state.contains("stateError");}))return 2;}
 putgd::test::settle(40);scroll->ensureWidgetVisible(window.findChild<QWidget*>("sensitiveTextCategories"),0,160);if(!save("settings-sensitive-check"))return 2;
 // #1820: card numbers and keys on Redact automatically, email on Warn; the draft is still a view state Settings can keep.
 for(const auto& [kind,value]:QList<QPair<QString,QString>>{{"card","redact"},{"key","redact"},{"email","warn"}}){auto* combo=window.findChild<QComboBox*>("sensitiveTextKind_"+kind);combo->setCurrentIndex(combo->findData(value));}
 {QJsonObject state;if(!waitUntil([&]{state=window.settings()->saveViewState();return !state.contains("stateError");}))return 2;}
 putgd::test::settle(40);scroll->ensureWidgetVisible(window.findChild<QWidget*>("sensitiveTextKind_name"),0,40);if(!save("settings-sensitive-kinds"))return 2;
 for(const auto& [kind,value]:QList<QPair<QString,QString>>{{"card","warn"},{"key","warn"},{"email","off"}}){auto* combo=window.findChild<QComboBox*>("sensitiveTextKind_"+kind);combo->setCurrentIndex(combo->findData(value));}
 window.findChild<QCheckBox*>("sensitiveTextCheck")->setChecked(false);
 // #1618: Quick redact's saved words and regular expressions, under Text recognition; empty, then filled.
 putgd::test::settle(40);scroll->ensureWidgetVisible(window.findChild<QWidget*>("quickRedactPatterns"),0,160);if(!save("settings-quick-redact-list-empty"))return 2;
 window.findChild<QPlainTextEdit*>("quickRedactTerms")->setPlainText("build-host-7\nProject Aurora\nacme.corp");window.findChild<QPlainTextEdit*>("quickRedactPatterns")->setPlainText("\\bJIRA-\\d+\\b\n(?i)\\b[a-z0-9-]+\\.corp\\.example\\b");
 putgd::test::settle(40);scroll->ensureWidgetVisible(window.findChild<QWidget*>("quickRedactPatterns"),0,160);if(!save("settings-quick-redact-list"))return 2;
 // A no-break space inside a word is kept as typed (the draft reads each line's own text), and blank lines and repeats go.
 {const QString nbsp(QChar(0xA0));
  window.findChild<QPlainTextEdit*>("quickRedactTerms")->setPlainText("Project"+nbsp+"Aurora\n\nProject"+nbsp+"Aurora\n  acme  ");
  // A value set for the user is sent at once, and a checkpoint waits for its answer (#1704).
  QJsonObject state;if(!waitUntil([&]{state=window.settings()->saveViewState();return !state.contains("stateError");}))return 2;
  const auto kept=state["draft"].toObject()["preferences"].toObject()["quickRedactTerms"].toArray();if(kept!=QJsonArray{"Project"+nbsp+"Aurora","acme"})return 2;}
 window.findChild<QPlainTextEdit*>("quickRedactTerms")->setPlainText("build-host-7\nProject Aurora\nacme.corp");
 // #2151: text recognition unavailable, with the check off (disabled, muted line) and left on (warning line);
 // the kinds hide in both, and the full reason shows once, in Text recognition.
 {auto* check=window.findChild<QCheckBox*>("sensitiveTextCheck");auto* line=window.findChild<QLabel*>("sensitiveTextUnavailable");auto* off=window.findChild<QLabel*>("sensitiveTextCannotCheck");if(!check||!line||!off)return 2;
  catalogText={{"available",false},{"error",QJsonObject{{"code","text_recognition_unavailable"},{"message","put.gd couldn't start Tesseract (synthetic)."}}}};fixture.session.refreshSnapshot();
  if(!waitUntil([&]{return off->isVisible()&&!check->isEnabled();}))return 2;scroll->verticalScrollBar()->setValue(0);putgd::test::settle(40);if(!save("settings-text-recognition-unavailable"))return 2;
  putgd::test::settle(40);scroll->ensureWidgetVisible(check,0,160);if(!save("settings-sensitive-unavailable-off"))return 2;
  check->setChecked(true);if(!waitUntil([&]{return check->isEnabled()&&line->isVisible();}))return 2;putgd::test::settle(40);scroll->ensureWidgetVisible(check,0,160);if(!save("settings-sensitive-unavailable-on"))return 2;
  check->setChecked(false);catalogText={};fixture.session.refreshSnapshot();if(!waitUntil([&]{return line->isHidden()&&off->isHidden()&&check->isEnabled();}))return 2;
  QJsonObject state;if(!waitUntil([&]{state=window.settings()->saveViewState();return !state.contains("stateError");}))return 2;}
 // #2151: a saved language whose data isn't installed stays chosen, and the status line says it is skipped.
 {auto* status=window.findChild<QLabel*>("textRecognitionStatus");if(!status)return 2;catalogText={{"available",true},{"languages",QJsonArray{QJsonObject{{"id","eng"},{"kind","fast"},{"bytes",4113088}}}}};
  auto doc=settings.document();auto prefs=doc["preferences"].toObject();const auto before=prefs;prefs["textRecognitionLanguages"]=QJsonArray{"eng","deu"};doc["preferences"]=prefs;if(!settings.save(doc,settings.revision()))return 2;fixture.session.refreshSnapshot();
  if(!waitUntil([&]{return status->text().contains("not installed");}))return 2;scroll->verticalScrollBar()->setValue(0);putgd::test::settle(40);if(!save("settings-text-language-missing"))return 2;
  doc=settings.document();doc["preferences"]=before;if(!settings.save(doc,settings.revision()))return 2;catalogText={};fixture.session.refreshSnapshot();if(!waitUntil([&]{return !status->text().contains("not installed");}))return 2;
  QJsonObject state;if(!waitUntil([&]{state=window.settings()->saveViewState();return !state.contains("stateError");}))return 2;}
 // #2364: PaddleOCR selected — Not downloaded state and Ready / Delete model state.
 {auto* engine=window.findChild<QComboBox*>("textRecognitionEngine");auto* modelStatus=window.findChild<QLabel*>("paddleModelStatus");auto* modelAction=window.findChild<QPushButton*>("paddleModelAction");if(!engine||!modelStatus||!modelAction)return 2;
  const QJsonObject pack{{"id","ppocrv6-tiny"},{"name","PP-OCRv6 Tiny"},{"license","Apache-2.0"},{"languages",QJsonArray{"chi_sim","deu","eng","fra"}},{"totalBytes",6310176}};
  const QJsonObject ort{{"available",true},{"probed",true},{"version","1.26.0"},{"hint",""}};
  auto doc=settings.document();auto prefs=doc["preferences"].toObject();const auto before=prefs;
  prefs["textRecognitionEngine"]="paddle";doc["preferences"]=prefs;if(!settings.save(doc,settings.revision()))return 2;
  catalogText={{"available",false},{"engine","paddle"},{"languages",QJsonArray{QJsonObject{{"id","eng"},{"kind","packaged"},{"bytes",4113088}}}},{"tesseract",QJsonObject{{"available",true}}},
   {"paddle",QJsonObject{{"engine","paddle"},{"available",false},{"pack",pack},{"ort",ort},{"model",QJsonObject{{"state","missing"},{"installed",false},{"verified",false},{"bytes",0},{"totalBytes",6310176}}},{"download",QJsonObject{{"state","idle"},{"running",false},{"bytes",0},{"total",6310176}}}}}};
  fixture.session.refreshSnapshot();
  if(!waitUntil([&]{return modelStatus->isVisible()&&modelStatus->text().contains("Not downloaded")&&modelAction->text()=="Download model";}))return 2;
  scroll->verticalScrollBar()->setValue(0);putgd::test::settle(40);if(!save("settings-text-engine-paddle-download"))return 2;
  // An explicitly requested download, part way: progress and Cancel.
  catalogText["paddle"]=[&]{auto paddle=catalogText["paddle"].toObject();paddle["download"]=QJsonObject{{"state","running"},{"running",true},{"phase","downloading"},{"bytes",2516582},{"total",6310176},{"file","rec.onnx"}};return paddle;}();
  fixture.session.refreshSnapshot();
  if(!waitUntil([&]{return modelStatus->text().startsWith("Downloading")&&modelAction->text()=="Cancel";}))return 2;
  scroll->verticalScrollBar()->setValue(0);putgd::test::settle(40);if(!save("settings-text-engine-paddle-downloading"))return 2;
  catalogText={{"available",true},{"engine","paddle"},{"languages",QJsonArray{QJsonObject{{"id","eng"},{"kind","packaged"},{"bytes",4113088}}}},{"tesseract",QJsonObject{{"available",true}}},
   {"paddle",QJsonObject{{"engine","paddle"},{"available",true},{"pack",pack},{"ort",ort},{"model",QJsonObject{{"state","installed"},{"installed",true},{"verified",true},{"bytes",6310176},{"totalBytes",6310176}}},{"download",QJsonObject{{"state","installed"},{"running",false},{"bytes",6310176},{"total",6310176}}}}}};
  fixture.session.refreshSnapshot();
  if(!waitUntil([&]{return modelStatus->isVisible()&&modelStatus->text().contains("Ready")&&modelAction->text()=="Delete model";}))return 2;
  scroll->verticalScrollBar()->setValue(0);putgd::test::settle(40);if(!save("settings-text-engine-paddle-ready"))return 2;
  doc=settings.document();doc["preferences"]=before;if(!settings.save(doc,settings.revision()))return 2;catalogText={};fixture.session.refreshSnapshot();
  if(!waitUntil([&]{return engine->currentData().toString()==before["textRecognitionEngine"].toString();}))return 2;
  QJsonObject state;if(!waitUntil([&]{state=window.settings()->saveViewState();return !state.contains("stateError");}))return 2;}
 scroll=settingsPage(tabs,"Capture");if(!scroll)return 2;
 putgd::test::settle(40);scroll->ensureWidgetVisible(window.findChild<QWidget*>("recordingFrameRate"),0,160);if(!save("settings-recording-frame-rate"))return 2;
 // #1364: the microphone choice and click highlights, as the resident answers for this desktop.
 window.settings()->showRecordingMicrophones({{"available",true},{"device",QJsonObject{{"id","alsa_input.usb-Example_Microphone-00.mono-fallback"},{"label","Example USB Microphone"}}},{"devices",QJsonArray{QJsonObject{{"id","alsa_input.usb-Example_Microphone-00.mono-fallback"},{"label","Example USB Microphone"},{"default",true}},QJsonObject{{"id","alsa_input.pci-0000_00_1f.3.analog-stereo"},{"label","Built-in Audio Analog Stereo"},{"default",false}}}},{"defaultIsMonitor",false}});
 window.settings()->showClickHighlights({{"available",true},{"route","x11-xinput2"},{"drawnBy","recorder"},{"targets",QJsonArray{"monitor","desktop","region","window"}}});
 putgd::test::settle(40);scroll->ensureWidgetVisible(window.findChild<QWidget*>("recordingClickHighlights"),0,60);if(!save("settings-recording-microphone-clicks"))return 2;
 // No microphone (the default input is an output's monitor), and a desktop whose rings the compositor draws.
 window.settings()->showRecordingMicrophones({{"available",false},{"reason","default_is_monitor"},{"message","The system's default input is an output monitor, not a microphone. Plug in a microphone, or choose one in Settings → Capture."},{"devices",QJsonArray{}},{"defaultIsMonitor",true}});
 window.settings()->showClickHighlights({{"available",true},{"route","kwin-mouseclick-effect"},{"drawnBy","compositor"},{"targets",QJsonArray{"monitor","desktop","region"}},{"note","KWin draws click rings on the screen while recording. Window recordings don't include them."}});
 putgd::test::settle(40);if(!save("settings-recording-no-microphone"))return 2;
 scroll->verticalScrollBar()->setValue(0);}
 window.navigate("destinations");destinations->setCurrentRow(1);window.findChild<QLineEdit*>("credentialAccessKey")->setText("EXAM-synthetic-preview-access");window.findChild<QLineEdit*>("credentialSecretKey")->setText("synthetic-preview-secret");window.findChild<QPushButton*>("storeCredentials")->click();if(!waitUntil([&]{return window.findChild<QLabel*>("storedCredentialHint")->text().contains("EXAM");}))return 2;auto* destinationScroll=window.findChild<QScrollArea*>("destinationScroll");destinationScroll->verticalScrollBar()->setValue(destinationScroll->verticalScrollBar()->maximum());if(!save("09-stored-credential-hint"))return 2;
 window.resize(1060,680);window.navigate("history");if(!save("10-history-compact")||window.width()!=1060||window.height()!=680)return 2;{window.history()->command({{"action","openDetails"}},[](Error,QJsonObject){});auto* focusedPreview=window.findChild<QLabel*>("historyPreview");if(!waitUntil([&]{return focusedPreview->isVisible();})||!save("10a-history-compact-preview-focus"))return 2;window.history()->command({{"action","closeDetails"}},[](Error,QJsonObject){});// A closed pane in the wide list is a standing choice; the next states show it.
  if(!window.history()->historyState()["detailsWanted"].toBool())window.history()->command({{"action","toggleDetails"}},[](Error,QJsonObject){});}window.findChild<QToolButton*>("historyManagementExpanded")->setChecked(true);if(!save("46-history-maintenance-compact"))return 2;{auto* menu=window.findChild<QMenu*>("historyManagementMenu");if(!menu||!menu->isVisible())return 2;const auto image=steadyGrab(*menu);if(!image.save(catalogShard().path(output,"57-history-management-menu.png")))return 2;captures.append(QJsonObject{{"file","57-history-management-menu.png"},{"width",image.width()},{"height",image.height()}});}window.findChild<QToolButton*>("historyManagementExpanded")->setChecked(false);
 // Actual SettingsWindow actions build these dialogs; no copied dialog text.
 window.navigate("destinations");destinations->setCurrentRow(1);
 {auto* mode=window.findChild<QComboBox*>("b2LinkMode");mode->setCurrentIndex(mode->findData("presigned"));emit mode->activated(mode->currentIndex());if(!save("s3-presigned-links"))return 2;mode->setCurrentIndex(mode->findData("public"));emit mode->activated(mode->currentIndex());}
 auto captureQuestion=[&](const QString& name,const std::function<void()>& open){
  // #2179: Revoke link… reads the item's pages before it asks, so a question can open after open() returns.
  bool captured=false;QTimer timer;timer.setInterval(100);QObject::connect(&timer,&QTimer::timeout,&app,[&]{
   if(captured)return;if(auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget())){captured=saveDialog(output,name,*dialog,captures);dialog->reject();}
  });timer.start();open();waitUntil([&]{return captured;});timer.stop();if(!captured)qCritical("Confirmation capture did not open: %s",qPrintable(name));return captured;
 };
 if(!captureQuestion("confirm-make-default-untested",[&]{window.findChild<QPushButton*>("makeDefaultDestination")->click();})||
    !captureQuestion("confirm-remove-destination",[&]{window.findChild<QPushButton*>("removeDestination")->click();})||
    !captureQuestion("confirm-add-destination-name",[&]{auto* add=window.findChild<QPushButton*>("addS3Destination");for(auto* action:add->menu()->actions())if(!action->isSeparator()){action->trigger();break;}}))return 2;
 destinations->setCurrentRow(0);
 if(!captureQuestion("confirm-new-proton-folder",[&]{window.findChild<QPushButton*>("createProtonFolder")->click();}))return 2;
 destinations->setCurrentRow(1);
 window.navigate("settings");settingsPage(tabs,"Advanced");
 if(!captureQuestion("confirm-reset-limits",[&]{window.findChild<QPushButton*>("resetAdvancedDefaults")->click();})||
    !captureQuestion("confirm-clear-logs",[&]{window.findChild<QPushButton*>("clearLogs")->click();}))return 2;
 // Help, an error notice and Forget key…, built as the app builds them; each alone, as the desktop shows it.
 {const auto captureOpen=[&](const QString& name,QWidget* dialog){if(!dialog)return false;if(!dialog->isVisible())dialog->show();putgd::test::settle(200);app.processEvents();const bool captured=saveDialog(output,name,*dialog,captures);dialog->close();return captured;};
  if(auto* help=window.findChild<QAction*>("captureActionsHelp"))help->trigger();else return 2;
  if(!captureOpen("dialog-setting-help",window.findChild<QMessageBox*>("settingHelpDialog"))||
     !captureOpen("dialog-error-notice",UiApplicationController::errorNotice(&window,{"ui_state_invalid","Couldn't restore your saved History state.",{}})))return 2;
  std::unique_ptr<QMessageBox> forget(HistoryWindow::forgetKeyConfirmation(&window));if(!captureOpen("confirm-forget-key",forget.get()))return 2;}
 const auto previousUpdate=catalogUpdate;
 catalogUpdate={{"supported",true},{"build",QJsonObject{{"version","26.1029.1"},{"channel","nightly"}}},
                {"install",QJsonObject{{"available",true},{"image","/tmp/synthetic-putgd.AppImage"},
                  {"switch",QJsonObject{{"to","stable"},{"version","26.1028.1"},{"older",true}}}}}};
 fixture.session.refreshSnapshot();
 if(!waitUntil([&]{return fixture.session.diagnostics()["update"].toObject()==catalogUpdate;})||
    !captureQuestion("confirm-switch-older",[&]{window.findChild<QPushButton*>("installUpdate")->click();}))return 2;
 catalogUpdate=previousUpdate;fixture.session.refreshSnapshot();
 window.navigate("history");
 auto* management=window.history()->findChild<QMenu*>("historyManagementMenu");
 if(!management||!captureQuestion("confirm-clear-history",[&]{management->actions()[0]->trigger();})||
    !captureQuestion("confirm-clear-cache",[&]{management->actions()[1]->trigger();}))return 2;
 // Revoke asks before dispatching any request, even in this offline fixture.
 if(!captureQuestion("confirm-revoke-link",[&]{window.findChild<QPushButton*>("revokeHistoryLink")->click();}))return 2;
 // Below the side-by-side breakpoint (150% text) the inspector opens over the list.
 {bool opened=false;window.history()->command({{"action","openDetails"}},[&](Error,QJsonObject state){opened=state["detailsOpen"].toBool();});if(opened&&!save("44-history-compact-details"))return 2;window.history()->command({{"action","closeDetails"}},[](Error,QJsonObject){});}
 window.findChild<QToolButton*>("historyGridMode")->click();if(!save("history-gallery-compact"))return 2;window.history()->command({{"action","openDetails"}},[](Error,QJsonObject){});if(!save("67-history-gallery-compact-details"))return 2;
 {auto* page=window.history();if(!waitUntil([&]{return page->historyState()["canExpandPreview"].toBool();}))return 2;page->command({{"action","expandPreview"}},[](Error,QJsonObject){});auto* dialog=page->findChild<QDialog*>("historyExpandedPreview");if(!dialog)return 2;putgd::test::settle(100);const auto image=steadyGrab(*dialog);if(!image.save(catalogShard().path(output,"68-history-expanded-preview.png")))return 2;captures.append(QJsonObject{{"file","68-history-expanded-preview.png"},{"width",image.width()},{"height",image.height()}});page->command({{"action","closePreview"}},[](Error,QJsonObject){});}
 {const auto before=window.size();window.resize(1060,900);if(!save("70-history-taller-details"))return 2;window.resize(before);}
 {const auto before=window.size(),minimum=window.minimumSize();window.setMinimumHeight(480);window.resize(1060,480);if(!save("71-history-thumbnail-details"))return 2;window.setMinimumSize(minimum);window.resize(before);}
 window.history()->command({{"action","closeDetails"}},[](Error,QJsonObject){});window.findChild<QToolButton*>("historyListMode")->click();
 // Closing details in the wide list is a standing choice; the states below show them again.
 window.history()->command({{"action","clearSelection"}},[](Error,QJsonObject){});window.history()->command({{"action","openDetails"}},[](Error,QJsonObject){});
 {const auto size=window.size();window.resize(1440,960);auto* page=window.history();auto* model=qobject_cast<HistoryModel*>(list->model());{HistoryStore ledger(operations.databasePath());for(int i=0;i<2;++i){Operation op;op.id=QString("synthetic-history-kind-%1").arg(i);op.created=now.addSecs(i).toString(Qt::ISODateWithMs);op.action=i?"record":"clipboard";op.restore(OperationState::Completed);op.settings=settings.snapshot();OperationItem item;item.artifact.id=op.id+"-file";item.artifact.name=i?"Product walkthrough.mp4":"Release notes.txt";item.artifact.mime=i?"video/mp4":"text/plain";item.artifact.category=i?"videos":"text";item.artifact.bytes=4096;item.local.status="disabled";item.uploadStatus="uploaded";item.shareStatus="revoked";item.receipt.directUrl="https://example.invalid/previous-link";op.items.append(item);if(ledger.saveOperation(op))return 2;}}page->refresh();if(!waitUntil([&]{return model->rowCount()==10;}))return 2;for(int i=0;i<2;++i){int row=-1;for(int r=0;r<model->rowCount();++r)if(model->record(r)["operationId"]==QString("synthetic-history-kind-%1").arg(i))row=r;if(row<0)return 2;if(i)fixture.client.failOnce["history.preview"]={"preview_failed","The recording poster could not be decoded.",{}};list->selectionModel()->select(model->index(row),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);list->setCurrentIndex(model->index(row));if(page->historyState()["layout"]=="compact")page->command({{"action","openDetails"}},[](Error,QJsonObject){});if(i){auto* retry=window.findChild<QPushButton*>("retryHistoryPreview");if(!waitUntil([&]{return retry->isVisible();})||!save("66-history-preview-failed"))return 2;retry->click();if(!waitUntil([&]{return window.findChild<QLabel*>("historyPreview")->text()=="Local original unavailable";}))return 2;}if(!save(i?"59-history-recording-no-copy":"58-history-text-unavailable-link"))return 2;}window.findChild<QToolButton*>("historyReceiptExpanded")->setChecked(true);auto* inspector=window.findChild<QScrollArea*>("historyInspectorScroll");putgd::test::settle(50);inspector->verticalScrollBar()->setValue(inspector->verticalScrollBar()->maximum());if(!save("60-history-previous-link-details"))return 2;window.findChild<QToolButton*>("historyReceiptExpanded")->setChecked(false);{HistoryStore ledger(operations.databasePath());Error error;auto op=ledger.operation("synthetic-history-kind-1",&error);if(error)return 2;op.items[0].shareStatus="shared";op.items[0].receipt.directUrl="unsupported://synthetic-preview";if(ledger.saveOperation(op))return 2;}page->refresh();auto* open=window.findChild<QPushButton*>("openHistoryLink");if(!waitUntil([&]{return open->isVisible()&&open->isEnabled();}))return 2;open->click();inspector->verticalScrollBar()->setValue(0);if(!save("61-history-browser-failure"))return 2;
  for(const auto& state:QStringList{"present","removed","local_only"}){
   const auto operationId="synthetic-missing-copy-"+state;const auto rows=model->rowCount();
   {HistoryStore ledger(operations.databasePath());Error error;auto op=ledger.operation("synthetic-history-kind-1",&error);if(error)return 2;op.id=operationId;op.created=now.addSecs(rows).toString(Qt::ISODateWithMs);op.items[0].artifact.id=operationId+"-file";op.items[0].remoteStatus=state=="local_only"?"not_requested":state;op.items[0].uploadStatus=state=="local_only"?"local_only":"uploaded";op.items[0].shareStatus=state=="local_only"?"not_requested":"shared";op.items[0].receipt.directUrl=state=="local_only"?QString{}:"https://example.invalid/synthetic-recording";if(ledger.saveOperation(op))return 2;}
   page->refresh();if(!waitUntil([&]{return model->rowCount()==rows+1;}))return 2;int row=-1;for(int r=0;r<model->rowCount();++r)if(model->record(r)["operationId"]==operationId)row=r;if(row<0)return 2;list->selectionModel()->select(model->index(row),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);list->setCurrentIndex(model->index(row));const auto marker=state=="present"?QString("download the uploaded"):state=="removed"?QString("was deleted from"):QString("No successful upload is recorded");// The preview request starts 400 ms after the selection; wait past it for its outcome.
   auto* missingPreview=window.findChild<QLabel*>("historyPreview");const auto previewSettled=[&]{return window.findChild<QLabel*>("historyCapabilityHint")->text().contains(marker)&&(!missingPreview->isVisible()||missingPreview->text()!=QStringLiteral("Making a preview…"));};if(!waitUntil(previewSettled))return 2;
   // All three replays need the selected recording's reply before moving on,
   // even when this process will discard the frame. Hidden is not completion.
   if(inventoryOnly()){
    if(!waitUntil([&]{return missingPreview->text()==strings::history::window::local_original_unavailable()&&mainHistoryReady(*page);}))return 2;
   }else putgd::test::settle(700);
   if(!waitUntil(previewSettled))return 2;inspector->verticalScrollBar()->setValue(0);if(!save("history-missing-copy-"+state))return 2;
  }
  window.resize(size);}
 {auto* page=window.history();auto* model=qobject_cast<HistoryModel*>(list->model());int row=-1;for(int r=0;r<model->rowCount();++r)if(model->record(r)["operationId"]=="synthetic-preview-operation-0")row=r;if(row<0)return 2;list->selectionModel()->select(model->index(row),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);list->setCurrentIndex(model->index(row));if(!waitUntil([&]{return window.findChild<QPushButton*>("saveHistoryAs")->isEnabled();}))return 2;
  const auto previousDialog=qgetenv("PUTGD_FILE_DIALOG");qputenv("PUTGD_FILE_DIALOG","fallback");page->saveAsDialogCommand("open",{},[](Error,QJsonObject){});QFileDialog* chooser=nullptr;if(!waitUntil([&]{return (chooser=page->saveAsDialog().fallbackDialog())&&chooser->isVisible();}))return 2;auto copyReleased=std::make_shared<std::atomic_bool>(false);auto releaseCopy=qScopeGuard([copyReleased]{copyReleased->store(true);});fixture.session.background([copyReleased](Error&){while(!copyReleased->load())std::this_thread::sleep_for(std::chrono::milliseconds(1));return QJsonObject{};},page,[](Error,QJsonObject){});chooser->selectFile(data.filePath("Design review copy.png"));QMetaObject::invokeMethod(chooser,"accept");if(!waitUntil([&]{return page->historyState()["copyJob"].toObject()["status"]=="saving";})||!save("69a-history-saving-copy"))return 2;copyReleased->store(true);if(!waitUntil([&]{return !page->historyState()["savedPath"].toString().isEmpty();})||!save("69-history-saved-copy"))return 2;page->command({{"action","dismissSavedCopy"}},[](Error,QJsonObject){});if(!save("69b-history-dismissed-copy"))return 2;if(previousDialog.isNull())qunsetenv("PUTGD_FILE_DIALOG");else qputenv("PUTGD_FILE_DIALOG",previousDialog);
 }

 catalogShard().enter("main-3",captures);
 window.navigate("destinations");{
  auto* provider=window.findChild<QComboBox*>("storageProvider");provider->setCurrentIndex(provider->findData("backblaze-b2"));putgd::test::settle(100);destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-b2-compact"))return 2;
  auto* mode=window.findChild<QComboBox*>("b2LinkMode");mode->setCurrentIndex(mode->findData("authorized"));
  // Finish the save before capturing the normal, committed days-row state.
  if(!waitUntil([&]{return window.settings()->flushAutosave();}))return 2;
  auto* hint=window.findChild<QWidget*>("b2LinkDaysHint");
  if(!save("settings-b2-stepper-1060",scrollPose(destinationScroll,hint,40,true)))return 2;
  mode->setCurrentIndex(mode->findData("public"));provider->setCurrentIndex(provider->findData("s3"));
 }
 // #1678: Cloudflare R2 as its own destination type: the dashboard's S3 API address pasted into
 // Account ID fills Jurisdiction and Bucket; public links with no Link domain are called out (#1679).
 {
  auto* provider=window.findChild<QComboBox*>("storageProvider");provider->setCurrentIndex(provider->findData("cloudflare-r2"));
  auto* account=window.findChild<QLineEdit*>("r2AccountId");if(!account||!waitUntil([&]{return window.settings()->flushAutosave()&&account->isVisible();}))return 2;
  // Pasted as a person pastes it, so the address is read: Account ID, Jurisdiction and Bucket filled.
  window.settings()->r2Command({{"action","paste"},{"text","https://0123456789abcdef0123456789abcdef.eu.r2.cloudflarestorage.com/design-captures"}},[](putgd::Error,QJsonObject){});
  auto* jurisdiction=window.findChild<QComboBox*>("r2Jurisdiction");auto* bucket=window.findChild<QLineEdit*>("s3Bucket");
  if(account->text()!="0123456789abcdef0123456789abcdef"||jurisdiction->currentData().toString()!="eu"||bucket->text()!="design-captures")return 2;
  if(!waitUntil([&]{return window.settings()->flushAutosave();}))return 2;
  destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-r2"))return 2;
  auto* mode=window.findChild<QComboBox*>("b2LinkMode");mode->setCurrentIndex(mode->findData("public"));emit mode->activated(mode->currentIndex());
  auto* domain=window.findChild<QLineEdit*>("s3PublicUrlBase");domain->clear();emit domain->editingFinished();
  auto* warning=window.findChild<QWidget*>("r2LinkDomainWarning");if(!warning||!waitUntil([&]{return window.settings()->flushAutosave()&&warning->isVisible();}))return 2;
  if(!save("settings-r2-link-domain",scrollPose(destinationScroll,warning,40)))return 2;
  provider->setCurrentIndex(provider->findData("s3"));if(!waitUntil([&]{return window.settings()->flushAutosave();}))return 2;
  // An S3 destination on R2 offers Move to Cloudflare R2.
  auto* endpoint=window.findChild<QLineEdit*>("s3Endpoint");const auto original=endpoint->text();endpoint->setText("https://0123456789abcdef0123456789abcdef.r2.cloudflarestorage.com");emit endpoint->editingFinished();
  auto* move=window.findChild<QWidget*>("moveToCloudflareR2Row");if(!move||!waitUntil([&]{return window.settings()->flushAutosave()&&move->isVisible();}))return 2;
  destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-s3-move-to-r2"))return 2;
  endpoint->setText(original);emit endpoint->editingFinished();if(!waitUntil([&]{return window.settings()->flushAutosave();}))return 2;
 }
 // #1872: Nextcloud (server, Sign in, folder) and WebDAV (folder and link addresses, user and
 // password), filled through ui.davDestination as an agent drives them.
 {
  auto* provider=window.findChild<QComboBox*>("storageProvider");
  const auto drive=[&](const QJsonObject& params){window.settings()->davCommand(params,[](putgd::Error,QJsonObject){});};
  provider->setCurrentIndex(provider->findData("nextcloud"));
  if(!waitUntil([&]{return window.settings()->flushAutosave()&&window.findChild<QLineEdit*>("nextcloudServer")->isVisible();}))return 2;
  drive({{"action","set"},{"field","server"},{"value","https://cloud.example.com/index.php/apps/files/?dir=/"}});
  if(window.findChild<QLineEdit*>("nextcloudServer")->text()!="https://cloud.example.com"||!waitUntil([&]{return window.settings()->flushAutosave();}))return 2;
  destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-nextcloud"))return 2;
  drive({{"action","appPassword"},{"value","show"}});putgd::test::settle(50);
  if(!save("settings-nextcloud-app-password",scrollPose(destinationScroll,window.findChild<QWidget*>("credentialAccessKey"),40)))return 2;
  drive({{"action","appPassword"},{"value","hide"}});
  provider->setCurrentIndex(provider->findData("webdav"));
  if(!waitUntil([&]{return window.settings()->flushAutosave()&&window.findChild<QLineEdit*>("webdavAddress")->isVisible();}))return 2;
  drive({{"action","set"},{"field","address"},{"value","dav.example.com/uploads"}});
  drive({{"action","set"},{"field","linkBase"},{"value","https://files.example.com/uploads/"}});
  if(!waitUntil([&]{return window.settings()->flushAutosave();}))return 2;
  destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-webdav"))return 2;
  provider->setCurrentIndex(provider->findData("s3"));if(!waitUntil([&]{return window.settings()->flushAutosave();}))return 2;
 }
 // #1871: the SFTP form: a pasted sftp:// address filled into Server, User and Folder on server,
 // with a Link address and the line saying what ssh resolves; then a test that met an unknown
 // host key offering Trust key. The server and its key are synthetic.
 {
  auto* provider=window.findChild<QComboBox*>("storageProvider");provider->setCurrentIndex(provider->findData("sftp"));
  auto* panel=window.findChild<SftpPanel*>("sftpDestinationEditor");if(!panel||!waitUntil([&]{return window.settings()->flushAutosave()&&panel->isVisible();}))return 2;
  panel->applyAddress("sftp://alice@files.example.com:2222/srv/www/shots");
  auto* link=window.findChild<QLineEdit*>("sftpPublicUrlBase");link->setText("https://files.example.com/shots/");emit link->editingFinished();
  if(!waitUntil([&]{return window.settings()->flushAutosave();}))return 2;
  // What ssh -G resolves, read by Settings once the address is saved (the fixture answers for ssh).
  auto* resolved=window.findChild<QLabel*>("sftpResolved");if(!resolved||!waitUntil([&]{return resolved->isVisible()&&!resolved->text().isEmpty();}))return 2;
  destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-sftp"))return 2;
  const QString fingerprint="ED25519 SHA256:lKD1cde7y8vs6nPz/4s3tCa5I1qSUf7Et8Vb93KG/90";
  panel->showTestError("ssh_host_unknown_key","The server's host key is "+fingerprint+". Select Trust key only if it matches the key your server's admin gave you.",{{"fingerprint",fingerprint}});
  if(!save("settings-sftp-trust-key",scrollPose(destinationScroll,window.findChild<QWidget*>("sftpHostKeyBanner"),40)))return 2;
  panel->clearOffers();
  // #1892: the one Sign-in section: a key file chosen outside ~/.ssh (synthetic, private), the two
  // optional secrets and where they are kept, then Test upload.
  {
   QDir().mkpath(data.filePath("keys"));QFile key(data.filePath("keys/id_deploy"));
   if(!key.open(QIODevice::WriteOnly))return 2;key.write(QByteArray("-----BEGIN OPENSSH ")+"PRIVATE "+"KEY-----\n");key.close();key.setPermissions(QFile::ReadOwner|QFile::WriteOwner);
   auto* keyFile=window.findChild<QLineEdit*>("sftpKeyFile");if(!keyFile)return 2;keyFile->setText(key.fileName());emit keyFile->editingFinished();
   if(!waitUntil([&]{return window.settings()->flushAutosave()&&resolved->text().endsWith("id_deploy");}))return 2;
   if(!save("settings-sftp-sign-in",scrollPose(destinationScroll,window.findChild<QWidget*>("credentialsEditor"),40)))return 2;
   keyFile->clear();emit keyFile->editingFinished();if(!waitUntil([&]{return window.settings()->flushAutosave();}))return 2;
  }
  // #2339: the Google Cloud Storage form: public bucket + custom domain and V4 signed link mode.
  {
   provider->setCurrentIndex(provider->findData("gcs"));
   if(!waitUntil([&]{return window.settings()->flushAutosave()&&window.findChild<QPushButton*>("gcsImportKey")->isVisible();}))return 2;
   auto* bucket=window.findChild<QLineEdit*>("s3Bucket");bucket->setText("example-shots");emit bucket->editingFinished();
   auto* domain=window.findChild<QLineEdit*>("s3PublicUrlBase");domain->setText("https://i.example.test");emit domain->editingFinished();
   if(!waitUntil([&]{return window.settings()->flushAutosave();}))return 2;
   destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-gcs"))return 2;
  }
  // #2346: the Google Drive form under Cloud drives.
  {
   provider->setCurrentIndex(provider->findData("google-drive"));
   if(!waitUntil([&]{return window.settings()->flushAutosave()&&window.findChild<QPushButton*>("gdriveSignIn")->isVisible();}))return 2;
   destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-gdrive"))return 2;
  }
  // #2403: a two-choice row is its title and its explanation's own lines at the row's width, and
  // its card gives it exactly that height. Queued layout passes may still run, so it waits.
  const auto choicesFit=[&](std::initializer_list<const char*> names,bool report){
   for(const char* name:names){auto* radio=window.findChild<QRadioButton*>(name);if(!radio)return false;
    auto* row=radio->parentWidget();if(qAbs(row->height()-row->minimumHeight())>2){if(report)qCritical("%s: the row is %d px tall but needs %d px",name,row->height(),row->minimumHeight());return false;}
    for(auto* label:row->findChildren<QLabel*>()){if(!label->wordWrap()||!label->isVisibleTo(&window))continue;
     const auto margins=label->contentsMargins();const int text=label->fontMetrics().boundingRect(QRect(0,0,qMax(1,label->contentsRect().width()),QWIDGETSIZE_MAX),Qt::TextWordWrap,label->text()).height()+margins.top()+margins.bottom();
     if(label->height()>text+2){if(report)qCritical("%s: \"%s\" is %d px tall for %d px of text",name,qPrintable(label->text().left(40)),label->height(),text);return false;}}}
   return true;};
  const auto choicesCompact=[&](std::initializer_list<const char*> names){return waitUntil([&]{return choicesFit(names,false);})||choicesFit(names,true);};
  // #2359: the Dropbox form under Cloud drives.
  {
   provider->setCurrentIndex(provider->findData("dropbox"));
   if(!waitUntil([&]{return window.settings()->flushAutosave()&&window.findChild<QPushButton*>("dropboxSignIn")->isVisible();}))return 2;
   destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-dropbox"))return 2;
   if(!choicesCompact({"dropboxCreateShareLink","dropboxKeepPrivate"})||!save("settings-dropbox-links",scrollPose(destinationScroll,window.findChild<QWidget*>("dropboxLinksSection"),40)))return 2;
  }
  // Uguu under File servers: the Add destination menu that offers it, its disclosure and Server
  // card with Test connection (new, then a saved https address), and an http:// address kept
  // typed with its reason and the Plain HTTP row.
  {
   if(auto* add=window.findChild<QPushButton*>("addS3Destination");add&&add->menu()){
    auto* menu=add->menu();menu->popup(add->mapToGlobal(QPoint(0,add->height())));putgd::test::settle(200);app.processEvents();
    const auto image=singleFrame(*menu);if(!image.save(catalogShard().path(output,"settings-add-destination-menu.png"))||!writeInventory(output,"settings-add-destination-menu",*menu))return 2;menu->hide();
    captures.append(QJsonObject{{"file","settings-add-destination-menu.png"},{"controls","settings-add-destination-menu.controls.json"},{"width",image.width()},{"height",image.height()}});
   }else return 2;
   provider->setCurrentIndex(provider->findData("uguu"));
   if(!waitUntil([&]{return window.settings()->flushAutosave()&&window.findChild<QWidget*>("uguuDisclosure")->isVisible();}))return 2;
   destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-uguu"))return 2;
   auto* server=window.findChild<QLineEdit*>("uguuServer");if(!server)return 2;
   server->setText("files.example.com/upload");emit server->editingFinished();
   if(!waitUntil([&]{return window.settings()->flushAutosave()&&server->text()=="https://files.example.com";}))return 2;
   destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-uguu-server"))return 2;
   server->setText("http://192.168.1.20:8080");emit server->editingFinished();
   if(!waitUntil([&]{auto* problem=window.findChild<QLabel*>("uguuServerProblem");return problem&&problem->isVisible();}))return 2;
   destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-uguu-plain-http"))return 2;
   server->setText("https://files.example.com");emit server->editingFinished();if(!waitUntil([&]{return window.settings()->flushAutosave();}))return 2;
  }
  // Catbox under Public file hosts: its disclosure, anonymous uploads with Test connection in the
  // Uploads card, then uploads with a userhash and its masked row in Credentials. Litterbox: its
  // disclosure and expiry. No userhash is typed.
  {
   provider->setCurrentIndex(provider->findData("catbox"));
   if(!waitUntil([&]{return window.settings()->flushAutosave()&&window.findChild<QWidget*>("catboxDisclosure")->isVisible();}))return 2;
   if(!choicesCompact({"catboxAnonymous","catboxUseUserhash"}))return 2;
   destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-catbox"))return 2;
   auto* userhash=window.findChild<QRadioButton*>("catboxUseUserhash");if(!userhash)return 2;userhash->click();
   if(!waitUntil([&]{return window.settings()->flushAutosave()&&window.findChild<QLineEdit*>("catboxUserhash")->isVisible();}))return 2;
   if(!choicesCompact({"catboxAnonymous","catboxUseUserhash"})||!save("settings-catbox-userhash",scrollPose(destinationScroll,window.findChild<QWidget*>("catboxUploadsSection"),40)))return 2;
   if(auto* anonymous=window.findChild<QRadioButton*>("catboxAnonymous"))anonymous->click();if(!waitUntil([&]{return window.settings()->flushAutosave();}))return 2;
   provider->setCurrentIndex(provider->findData("litterbox"));
   if(!waitUntil([&]{return window.settings()->flushAutosave()&&window.findChild<QComboBox*>("litterboxExpiry")->isVisible();}))return 2;
   destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-litterbox"))return 2;
  }
  // Imgur under Image hosts: the warning that Imgur can break without notice, what it takes, Anonymous with
  // its removal note, Upload with, "Other uploads go to" at None and then linked, the whole panel at once,
  // and Check and test.
  // Then Signed in, not checked.
  {
   const auto imgurFailed=[](int step){qCritical("Imgur catalog step %d failed",step);return 2;};
   provider->setCurrentIndex(provider->findData("imgur"));
   if(!waitUntil([&]{return window.settings()->flushAutosave()&&window.findChild<QWidget*>("imgurScope")->isVisible();}))return imgurFailed(1);
   // Named as a person names it; the catalog's own name comes back at the end.
   auto* title=window.findChild<QLineEdit*>("destinationLabel");if(!title)return imgurFailed(20);const auto hostLabel=title->text();
   title->setText("Imgur");emit title->editingFinished();if(!waitUntil([&]{return window.settings()->flushAutosave();}))return imgurFailed(21);
   destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-imgur"))return imgurFailed(2);
   // The whole panel at the default width, from the title down through Other uploads, in one tall render.
   const auto tall=[&](const QString& name){const auto size=window.size();window.resize(size.width(),1700);putgd::test::settle(200);destinationScroll->verticalScrollBar()->setValue(0);
    const bool saved=save(name);window.resize(size);putgd::test::settle(100);return saved;};
   if(!tall("settings-imgur-full-not-linked"))return imgurFailed(23);
   auto* other=window.findChild<QComboBox*>("otherUploads");if(!other||!other->isVisible())return imgurFailed(3);
   if(!save("settings-imgur-other-uploads-none",scrollPose(destinationScroll,window.findChild<QWidget*>("otherUploadsSection"),40)))return imgurFailed(4);
   // Linked: Add another destination… adds "Backup S3",
   // which is linked once saved. Both go again afterwards, so later renders see the same destinations.
   {
    const QString hostId="synthetic-archive";
    Error added;window.settings()->imgurCommand({{"action","addOtherUploads"},{"provider","s3"},{"label","Backup S3"}},[&](Error e,QJsonObject){added=e;});if(added)return imgurFailed(7);
    // Backup S3 with its bucket, as a working destination reads in the list.
    if(auto* bucket=window.findChild<QLineEdit*>("s3Bucket")){bucket->setText("backup-captures");emit bucket->editingFinished();}if(!waitUntil([&]{return window.settings()->flushAutosave();}))return imgurFailed(24);
    const auto linked=[&]{QJsonObject out;window.settings()->imgurCommand({{"action","inspect"},{"profileId",hostId}},[&](Error,QJsonObject r){out=r;});return out["otherUploads"].toObject()["otherUploads"].toString()=="backup-s3";};
    if(!waitUntil([&]{return window.settings()->flushAutosave()&&linked();}))return imgurFailed(8);
    if(!save("settings-imgur-other-uploads-linked",scrollPose(destinationScroll,window.findChild<QWidget*>("otherUploadsSection"),40)))return imgurFailed(9);
    if(!tall("settings-imgur-full-linked"))return imgurFailed(22);
    other->setCurrentIndex(0);emit other->activated(0);if(!waitUntil([&]{return window.settings()->flushAutosave();}))return imgurFailed(10);
    auto* list=window.findChild<QListWidget*>("destinationList");if(!list)return imgurFailed(11);const int rows=list->count();
    QTimer confirm;confirm.setInterval(50);QObject::connect(&confirm,&QTimer::timeout,&app,[&]{if(auto* box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))if(auto* yes=box->button(QMessageBox::Yes))yes->click();});confirm.start();
    list->setCurrentRow(rows-1);window.findChild<QPushButton*>("removeDestination")->click();
    if(!waitUntil([&]{return window.settings()->flushAutosave()&&list->count()==rows-1;}))return imgurFailed(12);confirm.stop();
    list->setCurrentRow(1);if(!waitUntil([&]{return window.settings()->flushAutosave()&&window.findChild<QWidget*>("imgurScope")->isVisible();}))return imgurFailed(13);
   }
   auto* signedIn=window.findChild<QRadioButton*>("imgurSignedIn");if(!signedIn)return imgurFailed(14);signedIn->click();
   if(!waitUntil([&]{return window.settings()->flushAutosave()&&window.findChild<QWidget*>("imgurSignInRow")->isVisible();}))return imgurFailed(15);
   if(!save("settings-imgur-signed-in",scrollPose(destinationScroll,window.findChild<QWidget*>("imgurAccountSection"),40)))return imgurFailed(16);
   title->setText(hostLabel);emit title->editingFinished();
   if(auto* anonymous=window.findChild<QRadioButton*>("imgurAnonymous"))anonymous->click();if(!waitUntil([&]{return window.settings()->flushAutosave();}))return imgurFailed(17);
  }
  provider->setCurrentIndex(provider->findData("s3"));if(!waitUntil([&]{return window.settings()->flushAutosave();}))return 2;
 }
 // #1361: the custom uploader form: new, filled from an imported .sxcu with its token
 // masked, and with its values stored for the session. The token is synthetic.
 {
  fixture.setup.setNamedCredentials(putgd::http::namedCredentials);
  auto* provider=window.findChild<QComboBox*>("storageProvider");provider->setCurrentIndex(provider->findData("custom-http"));
  auto* uploader=window.findChild<CustomUploaderPanel*>("customUploaderEditor");if(!uploader||!waitUntil([&]{return window.settings()->flushAutosave()&&uploader->isVisible();}))return 2;
  auto* storage=window.findChild<QComboBox*>("credentialMode");storage->setCurrentIndex(storage->findData("session"));if(!waitUntil([&]{return window.settings()->flushAutosave();}))return 2;
  destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-uploader-new"))return 2;
  const QByteArray file="{\"Version\":\"17.0.0\",\"Name\":\"Example files\",\"DestinationType\":\"ImageUploader, TextUploader, FileUploader\",\"RequestMethod\":\"POST\",\"RequestURL\":\"https://files.example.test/api/upload\",\"Headers\":{\"authorization\":\"PUTGD-SYNTHETIC-CATALOG-TOKEN-not-real\"},\"Body\":\"MultipartFormData\",\"Arguments\":{\"name\":\"{filename}\"},\"FileFormName\":\"file\",\"URL\":\"{json:files[0].url}\",\"DeletionURL\":\"{json:files[0].delete}\",\"ErrorMessage\":\"{json:error}\"}";
  if(uploader->importBytes(file)||!waitUntil([&]{return window.settings()->flushAutosave();}))return 2;
  destinationScroll->verticalScrollBar()->setValue(0);if(!save("settings-uploader-imported"))return 2;
  if(!save("settings-uploader-response",scrollPose(destinationScroll,window.findChild<QWidget*>("uploaderErrorMessage"),40)))return 2;
  window.findChild<QPushButton*>("storeCredentials")->click();if(!waitUntil([&]{return window.findChild<QLabel*>("storedCredentialHint")->text().contains("1 stored");}))return 2;
  if(!save("settings-uploader-stored",scrollPose(destinationScroll,window.findChild<QWidget*>("uploaderHeaders"),120,true)))return 2;
  if(!save("settings-uploader-credentials",scrollPose(destinationScroll,window.findChild<QWidget*>("credentialsEditor"),40)))return 2;
  uploader->openImport();auto* dialog=window.findChild<QDialog*>("importSxcuDialog");if(!dialog||!waitUntil([&]{return dialog->isVisible();}))return 2;
  {putgd::test::settle(150);const auto image=steadyGrab(*dialog);if(!image.save(catalogShard().path(output,"settings-uploader-import-dialog.png")))return 2;captures.append(QJsonObject{{"file","settings-uploader-import-dialog.png"},{"width",image.width()},{"height",image.height()}});}
  dialog->reject();provider->setCurrentIndex(provider->findData("s3"));if(!waitUntil([&]{return window.settings()->flushAutosave();}))return 2;
  // The session slot belongs to the destination, not the service: put the S3 keys back for the captures below.
  window.findChild<QLineEdit*>("credentialAccessKey")->setText("EXAM-synthetic-preview-access");window.findChild<QLineEdit*>("credentialSecretKey")->setText("synthetic-preview-secret");window.findChild<QPushButton*>("storeCredentials")->click();if(!waitUntil([&]{return window.findChild<QLabel*>("storedCredentialHint")->text().contains("EXAM");}))return 2;
 }
 window.navigate("settings");settingsPage(tabs,"General");if(!save("settings-general-compact"))return 2;window.findChild<QToolButton*>("updatePrivacyDetails")->setChecked(true);if(auto* scroll=qobject_cast<QScrollArea*>(tabs->currentWidget()))scroll->ensureWidgetVisible(window.findChild<QWidget*>("updatePrivacyFields"),0,40);if(!save("settings-update-privacy"))return 2;window.findChild<QToolButton*>("updatePrivacyDetails")->setChecked(false);settingsPage(tabs,"Shortcuts");if(!save("settings-shortcuts-compact"))return 2;settingsPage(tabs,"Advanced");if(!save("11-advanced-compact"))return 2;window.navigate("destinations");destinations->setCurrentRow(0);destinationScroll->verticalScrollBar()->setValue(0);if(!save("12-proton-compact"))return 2;{auto* advanced=window.findChild<QToolButton*>("advancedSettings");advanced->setChecked(true);putgd::test::settle(100);destinationScroll->ensureWidgetVisible(window.findChild<QWidget*>("protonRequestTimeout"),0,40);if(!save("settings-proton-steppers-1060"))return 2;advanced->setChecked(false);}destinations->setCurrentRow(1);{auto* label=window.findChild<QLineEdit*>("destinationLabel");if(!label)return 2;const auto original=label->text();label->selectAll();label->insert(QString("Production screenshots for customer support — ").repeated(3).left(120));destinationScroll->verticalScrollBar()->setValue(0);if(!save("17-destination-long-name-compact"))return 2;if(!waitUntil([&]{return window.settings()->flushAutosave()&&window.findChild<QLabel*>("storedCredentialHint")->text().contains("EXAM");}))return 2;if(!save("18-destination-credentials-compact",scrollPose(destinationScroll,window.findChild<QWidget*>("credentialActions"),40)))return 2;label->selectAll();label->insert(original);destinationScroll->verticalScrollBar()->setValue(0);}
 window.navigate("settings");settingsPage(tabs,"Capture");if(!save("13-capture-compact"))return 2;settingsPage(tabs,"Text");if(!save("13c-text-redaction-compact"))return 2;settingsPage(tabs,"Output");if(!save("13b-save-share-compact"))return 2;window.findChild<QToolButton*>("categoryFoldersToggle")->setChecked(true);putgd::test::settle(100);if(auto* scroll=qobject_cast<QScrollArea*>(tabs->currentWidget()))scroll->ensureWidgetVisible(window.findChild<QWidget*>("folderOther"),0,24);if(!save("settings-category-folders"))return 2;window.findChild<QToolButton*>("categoryFoldersToggle")->setChecked(false);if(auto* scroll=qobject_cast<QScrollArea*>(tabs->currentWidget()))scroll->verticalScrollBar()->setValue(0);window.findChild<QToolButton*>("captureExceptionsToggle")->setChecked(true);if(!save("14-capture-exceptions-compact"))return 2;{auto* scroll=qobject_cast<QScrollArea*>(tabs->currentWidget());putgd::test::settle(100);scroll->ensureWidgetVisible(window.findChild<QWidget*>("captureRowRegion"),0,80);if(!save("settings-exceptions-compact"))return 2;scroll->verticalScrollBar()->setValue(0);}
 window.findChild<QToolButton*>("captureExceptionsToggle")->setChecked(false);
 auto* destination=window.findChild<QComboBox*>("defaultCaptureDestination");
 destination->setCurrentIndex(destination->findData(QString{}));
 window.findChild<QCheckBox*>("keepUploadCopies")->setChecked(false);
 auto* warning=window.findChild<QWidget*>("captureOutputNotice");
 if(!warning||!waitUntil([&]{return !settings.snapshot().archive.keepUploads&&settings.snapshot().actions["region"].destination=="local"&&warning->isVisible();}))return 2;
 if(!save("15-capture-no-output"))return 2;
 // Both Region recovery paths queue revealAndFocus on Output. Its layout can
 // bring the data folder into view, so every main shard must see the new focus
 // before save claims ownership, even when it skipped the previous capture.
 const auto saveRecovery=[&](const QString& name,auto trigger){
  window.activateWindow();destination->clearFocus();
  trigger();
  if(!waitUntil([&]{return destination->hasFocus()&&!destination->visibleRegion().isEmpty()&&!warning->visibleRegion().isEmpty();})){
   qCritical("%s: Region did not reveal Destination and its no-output warning",qPrintable(name));return false;
  }
  return save(name);
 };
 if(!saveRecovery("main-unavailable-recovery",[&]{
  for(auto* button:window.findChildren<QToolButton*>("captureActionButton"))if(button->property("captureAction")=="region")button->click();
 }))return 2;
 window.findChild<QToolButton*>("dismissActionRecovery")->click();
 {auto* menu=window.findChild<QMenu*>("editSourceMenu");menu->popup(window.findChild<QWidget*>("silverActions")->mapToGlobal(QPoint(220,50)));putgd::test::settle(100);const auto image=steadyGrab(*menu);if(!image.save(catalogShard().path(output,"history-edit-sources-no-output.png")))return 2;captures.append(QJsonObject{{"file","history-edit-sources-no-output.png"},{"width",image.width()},{"height",image.height()}});menu->close();}
 // Locked values: the inherited per-action outputs, scrolled into view.
 window.findChild<QToolButton*>("captureExceptionsToggle")->setChecked(true);if(auto* scroll=qobject_cast<QScrollArea*>(tabs->currentWidget()))if(auto* region=window.findChild<QComboBox*>("profileRegion")){putgd::test::settle(100);scroll->ensureWidgetVisible(region,0,200);}if(!save("50-capture-exceptions-locked"))return 2;window.findChild<QToolButton*>("captureExceptionsToggle")->setChecked(false);
 // Settings review: replacement storage, setup admission and deep-link focus.
 window.navigate("destinations");destinations->setCurrentRow(1);{auto* mode=window.findChild<QComboBox*>("credentialMode");mode->setCurrentIndex(mode->findData("keychain"));if(!waitUntil([&]{return settings.document()["profiles"].toArray()[1].toObject()["credentials"].toObject()["mode"]=="keychain";}))return 2;reveal(destinationScroll,window.findChild<QWidget*>("credentialActions"),40);if(!save("60-credential-storage-replacement"))return 2;
  fixture.client.replyDelayMs["settings.save"]=2500;auto* name=window.findChild<QLineEdit*>("destinationLabel");const auto original=name->text();name->setText("Project archive pending save");window.settings()->flushAutosave();reveal(destinationScroll,window.findChild<QWidget*>("credentialStoreReason"),16);if(!save("61-credential-store-pending"))return 2;if(!waitUntil([&]{return window.findChild<QPushButton*>("storeCredentials")->isEnabled();}))return 2;fixture.client.replyDelayMs.remove("settings.save");name->setText(original);mode->setCurrentIndex(mode->findData("session"));if(!waitUntil([&]{return window.findChild<QPushButton*>("storeCredentials")->isEnabled();}))return 2;}
 window.findChild<QToolButton*>("advancedSettings")->setChecked(true);reveal(destinationScroll,window.findChild<QWidget*>("s3LowSpeedBytesPerSecondControl"),40);if(!save("62-destination-connection-expanded"))return 2;{auto* storage=window.findChild<QToolButton*>("s3StorageClassHelp");auto* timeout=window.findChild<QToolButton*>("s3RequestTimeoutMsControlHelp");if(!storage||!timeout)return 2;storage->setChecked(true);timeout->setChecked(true);putgd::test::settle(40);
  // #2240: at enlarged text the storage class and both open help texts are taller than the default
  // window's page, so grow the window for this capture until all three fit.
  const auto before=window.size();{int top=1<<30,bottom=0;for(const auto* name:{"s3StorageClass","s3StorageClassHelpText","s3RequestTimeoutMsControlHelpText"}){auto* w=window.findChild<QWidget*>(name);if(!w)return 2;const int y=w->mapTo(destinationScroll->widget(),QPoint()).y();top=qMin(top,y);bottom=qMax(bottom,y+w->height());}const int extra=bottom-top+80-destinationScroll->viewport()->height();if(extra>0)window.resize(before.width(),before.height()+extra);}
  reveal(destinationScroll,window.findChild<QWidget*>("s3RequestTimeoutMsControlHelpText"),40);destinationScroll->ensureWidgetVisible(window.findChild<QWidget*>("s3StorageClass"),0,40);for(const auto* name:{"s3StorageClass","s3StorageClassHelpText","s3RequestTimeoutMsControlHelpText"})if(window.findChild<QWidget*>(name)->visibleRegion().isEmpty())return 2;if(!save("62b-destination-connection-help"))return 2;window.resize(before);storage->setChecked(false);timeout->setChecked(false);}destinationScroll->ensureWidgetVisible(window.findChild<QWidget*>("s3EndpointValue"),0,40);if(!save("settings-endpoint-advanced"))return 2;window.findChild<QToolButton*>("advancedSettings")->setChecked(false);
 window.activateWindow();window.showLocalCopySettings();if(!waitUntil([&]{return window.findChild<QCheckBox*>("keepUploadCopies")->hasFocus();})||!save("63-local-copies-focus"))return 2;
 // A conflict: the file changes under an unsaved draft (a typed, unstored key);
 // Reload from file… sits beside the message on both pages.
 window.navigate("destinations");window.findChild<QLineEdit*>("credentialAccessKey")->setText("EXAM-synthetic-conflict");{auto doc=settings.document();auto prefs=doc["preferences"].toObject();prefs["notifications"]=!prefs["notifications"].toBool();doc["preferences"]=prefs;if(!settings.save(doc,settings.revision()))return 2;}
 if(!waitUntil([&]{return window.settings()->saveViewState()["conflict"].toBool();}))return 2;if(!save("52-destinations-conflict"))return 2;putgd::test::settle(100);destinationScroll->ensureWidgetVisible(window.findChild<QWidget*>("credentialActions")->parentWidget(),0,16);if(!save("64-credential-store-conflict"))return 2;
 window.navigate("settings");settingsPage(tabs,"General");if(!save("51-settings-conflict"))return 2;
 {const auto size=window.size();catalogUpdate={{"supported",true},{"result",QJsonObject{{"updateAvailable",true},{"latest","26.1231.99999-nightly"}}}};fixture.session.refreshSnapshot();if(!waitUntil([&]{return window.findChild<QAction*>("checkForUpdates")->text()==putgd::strings::ui::main_window::update_available();}))return 2;window.resize(1060,680);putgd::test::settle(100);window.navigate("settings");settingsPage(tabs,"General");window.findChild<QToolButton*>("versionCountDetails")->setChecked(true);if(auto* scroll=qobject_cast<QScrollArea*>(tabs->currentWidget()))scroll->ensureWidgetVisible(window.findChild<QWidget*>("versionCountFields"),0,40);if(!save("settings-version-count"))return 2;window.findChild<QToolButton*>("versionCountDetails")->setChecked(false);
  // A user scroll to the top, which also ends Settings' "reveal Updates" follow. The
  // page header must use its current compact height after the resize (#778).
  qobject_cast<QScrollArea*>(tabs->currentWidget())->verticalScrollBar()->triggerAction(QAbstractSlider::SliderToMinimum);if(!save("51a-settings-conflict-compact-update"))return 2;window.resize(size);catalogUpdate={};fixture.session.refreshSnapshot();if(!waitUntil([&]{return window.findChild<QAction*>("checkForUpdates")->text()==putgd::strings::ui::main_window::check_updates();}))return 2;}
 {bool confirmed=false;QTimer::singleShot(500,&app,[&]{for(auto* widget:QApplication::topLevelWidgets())if(auto* box=qobject_cast<QMessageBox*>(widget);box&&box->isVisible()){confirmed=saveDialog(output,"53-reload-confirm",*box,captures);box->button(QMessageBox::Yes)->click();}});
  window.findChild<QPushButton*>("reloadConflict")->click();if(!confirmed||!waitUntil([&]{return !window.settings()->saveViewState()["conflict"].toBool();}))return 2;}
 // The 2026-10-26 settings pass: an overridden action among compact rows,
 // chooser failures beside their actions, the output submenu's full text
 // and the diagnostics package dialog.
 {window.navigate("settings");settingsPage(tabs,"Output");auto* override=window.findChild<QCheckBox*>("overrideClipboard");if(!override)return 2;
  // The reload above re-enables and repopulates the page once its reply lands.
  if(!waitUntil([&]{return window.settings()->isEnabled();}))return 2;putgd::test::settle(450);window.findChild<QToolButton*>("captureExceptionsToggle")->setChecked(true);override->click();auto* scroll=qobject_cast<QScrollArea*>(tabs->currentWidget());
  if(!waitUntil([&]{return settings.document()["actions"].toObject()["clipboard"].toObject()["destination"]!="default"&&override->isChecked();}))return 2;putgd::test::settle(100);if(scroll)scroll->ensureWidgetVisible(window.findChild<QWidget*>("captureEditorClipboard"),0,40);if(!save("54-capture-exception-override"))return 2;
  // Both renderers reveal the visible inheritance label. The Record
  // exception card is hidden until its own override is selected.
  auto* inheritance=window.findChild<QLabel*>("recordingOutputInheritance");
  if(!scroll||!inheritance)return 2;
  auto recordingPose=scrollPose(scroll,inheritance,40);
  auto* regionOverride=window.findChild<QCheckBox*>("overrideRegion");if(!regionOverride->isChecked())regionOverride->click();auto* regionProfile=window.findChild<QComboBox*>("profileRegion");regionProfile->setCurrentIndex(regionProfile->findData("synthetic-proton"));auto* regionSharing=window.findChild<QComboBox*>("publicationRegion");regionSharing->setCurrentIndex(regionSharing->findData("private"));
  if(!waitUntil([&]{return settings.snapshot().actions["record"].publicationMode=="private";}))return 2;
  if(!save("66-recording-region-inheritance",recordingPose))return 2;
  window.findChild<QCheckBox*>("overrideRecord")->click();auto* recordProfile=window.findChild<QComboBox*>("profileRecord");recordProfile->setCurrentIndex(recordProfile->findData("synthetic-archive"));auto* recordSharing=window.findChild<QComboBox*>("publicationRecord");recordSharing->setCurrentIndex(recordSharing->findData("share"));
  if(!waitUntil([&]{return settings.snapshot().actions["record"].publicationMode=="share"&&settings.snapshot().actions["record"].profileId=="synthetic-archive";}))return 2;
  auto* recordEditor=window.findChild<QWidget*>("captureEditorRecord");
  if(!recordEditor)return 2;
  recordingPose=scrollPose(scroll,recordEditor,40);
  if(!save("67-recording-explicit-output",recordingPose))return 2;
  window.navigate("history");auto* summaryMixed=window.findChild<QMenu*>("captureOutputMenu");summaryMixed->popup(window.findChild<QWidget*>("silverActions")->mapToGlobal(QPoint(0,40)));putgd::test::settle(450);
  {const auto shot=compositeFrame(window,summaryMixed);if(!shot.save(catalogShard().path(output,"main-mixed-outputs.png")))return 2;captures.append(QJsonObject{{"file","main-mixed-outputs.png"},{"width",shot.width()},{"height",shot.height()}});if(auto* popup=summaryMixed)popup->close();}
  window.findChild<QPushButton*>("chooseCommandOutput")->click();if(!save("main-output-recovery"))return 2;
  window.findChild<QCheckBox*>("overrideRecord")->click();regionProfile->setCurrentIndex(regionProfile->findData(QString{}));regionOverride->click();
  window.findChild<QToolButton*>("captureExceptionsToggle")->setChecked(false);
  const FileDialog::Result failed{FileDialog::Result::Status::Failed,{},"The desktop's file chooser did not answer.",{},"the desktop's file chooser did not answer"},cancelled{};
  window.settings()->folderChooserFinished("outputFolder","images",failed);putgd::test::settle(100);if(scroll)scroll->ensureWidgetVisible(window.findChild<QWidget*>("folderImages"),0,120);if(!save("55-folder-chooser-failed"))return 2;window.settings()->folderChooserFinished("outputFolder","images",cancelled);
  window.imageChooserFinished(failed);if(!save("56-edit-image-chooser-failed"))return 2;window.imageChooserFinished(cancelled);
  // The summary's full text opens from the keyboard in its own popup, over the window.
  window.navigate("history");auto* summary=window.findChild<QMenu*>("captureOutputMenu");if(!summary)return 2;window.activateWindow();summary->popup(window.findChild<QWidget*>("silverActions")->mapToGlobal(QPoint(0,40)));putgd::test::settle(450);
  {const auto shot=compositeFrame(window,summary);if(!shot.save(catalogShard().path(output,"57-output-summary-full-text.png")))return 2;captures.append(QJsonObject{{"file","57-output-summary-full-text.png"},{"width",shot.width()},{"height",shot.height()}});if(auto* popup=summary)popup->close();}
  bool opened=false;window.settings()->diagnosticsCommand({{"action","openPackage"}},[&](Error,QJsonObject){opened=true;});if(!waitUntil([&]{return opened&&!window.settings()->diagnosticsState()["package"].toObject()["uploadTarget"].toObject()["checking"].toBool();}))return 2;
  if(auto* dialog=window.settings()->findChild<QDialog*>("diagnosticsPackageDialog")){putgd::test::settle(450);app.processEvents();const auto image=steadyGrab(*dialog);if(!image.save(catalogShard().path(output,"58-diagnostics-package.png")))return 2;captures.append(QJsonObject{{"file","58-diagnostics-package.png"},{"width",image.width()},{"height",image.height()}});dialog->findChild<QToolButton*>("packageContentsToggle")->setChecked(true);reveal(dialog->findChild<QScrollArea*>("diagnosticsPackageScroll"),dialog->findChild<QLabel*>("packageContents"),20);if(!steadyGrab(*dialog).save(catalogShard().path(output,"settings-package-contents-expanded.png")))return 2;dialog->reject();}else return 2;
 }
 window.navigate("destinations");destinationScroll->verticalScrollBar()->setValue(0);window.findChild<QAction*>("renameDestination")->trigger();if(!save("main-rename-destination"))return 2;
 window.navigate("settings");window.settings()->showUpdates();putgd::test::settle(100);auto* browserFeedback=static_cast<Ui::BrowserFeedback*>(window.findChild<QWidget*>("updateBrowserFeedback"));browserFeedback->opening(QUrl("https://example.invalid/synthetic-release"))({{"opened",false}});
 // showUpdates() scrolls the least distance from where the page is, and the feedback
 // changes the layout after it: scroll again from the top once it settles.
 putgd::test::settle(100);qobject_cast<QScrollArea*>(tabs->widget(0))->verticalScrollBar()->setValue(0);window.settings()->showUpdates();if(!save("main-update-browser-failure"))return 2;browserFeedback->hide();
 QJsonObject realSnapshot;fixture.server.dispatch({{"schemaVersion",1},{"requestId","preview-version"},{"session",fixture.server.socketPath()},{"method","ui.snapshot"},{"params",QJsonObject{}}},[&](Error error,QJsonObject data){if(!error)realSnapshot=data;});if(!waitUntil([&]{return !realSnapshot.isEmpty();}))return 2;
 {auto snapshot=realSnapshot;auto build=snapshot["build"].toObject();build["version"]="26.1026.12345-nightly";build["dirty"]=false;snapshot["build"]=build;fixture.session.applySnapshot(snapshot);auto* failure=static_cast<Ui::BrowserFeedback*>(window.findChild<QWidget*>("appVersionBrowserFeedback"));failure->opening(QUrl("https://example.invalid/synthetic-release"))({{"opened",false}});putgd::test::settle(100);qobject_cast<QScrollArea*>(tabs->widget(0))->verticalScrollBar()->setValue(0);window.settings()->showUpdates();if(!save("main-version-browser-failure"))return 2;fixture.session.applySnapshot(realSnapshot);}
 window.navigate("settings");window.settings()->showUpdates();catalogUpdate={{"supported",true},{"check",true},{"checkedAt",QJsonValue::Null},{"nextCheckAt",QJsonValue::Null},{"channelSource","repository"},{"channel","nightly"},{"build",QJsonObject{{"version","26.1026.1-nightly"},{"channel","nightly"},{"supported",true}}},{"action",QJsonObject{{"kind","software-updates"},{"repository","managed"},{"file","/etc/yum.repos.d/putgd.repo"}}}};fixture.session.refreshSnapshot();if(!waitUntil([&]{return Ui::isLocked(window.findChild<QComboBox*>("updateChannel"));})||!save("65-repository-update-channel"))return 2;
 if(!saveRecovery("history-tray-output-recovery",[&]{
  window.showActionFailure("region",{"output_required","No output is enabled. Choose a destination or turn on Keep a local copy in Settings → Save & share.",{}});
 }))return 2;
 window.showActionFailure("region",{"s3_settings_invalid","Invalid S3 settings; choose the correct bucket and endpoint.",{}});if(!save("history-tray-destination-recovery"))return 2;
 window.navigate("history");window.history()->command({{"action","closeDetails"}},[](Error,QJsonObject){});window.findChild<QToolButton*>("historyListMode")->click();if(!window.history()->historyState()["detailsWanted"].toBool())window.history()->command({{"action","toggleDetails"}},[](Error,QJsonObject){});
 {HistoryStore ledger(operations.databasePath());for(int i=0;i<24;++i){Operation op;op.id=QString("synthetic-many-active-%1").arg(i);op.created=now.addSecs(i+100).toString(Qt::ISODateWithMs);op.action="clipboard";op.restore(OperationState::Running);op.phase="uploading";op.settings=settings.snapshot();if(ledger.saveOperation(op))return 2;}}
 window.history()->refresh();if(!waitUntil([&]{return window.findChild<QPushButton*>("historyMoreActive")->text()=="23 more active";})||!save("history-many-active"))return 2;
 // Work in progress sorts first, under its own heading above the days.
 window.history()->command({{"action","clearSelection"}},[](Error,QJsonObject){});list->scrollToTop();if(!save("history-in-progress"))return 2;
 window.history()->command({{"action","cancelAll"}},[](Error,QJsonObject){});{auto* dialog=window.history()->findChild<QDialog*>("historyCancelAllConfirmation");if(!dialog||!dialog->isVisible())return 2;putgd::test::settle(100);if(!saveDialog(output,"history-cancel-all-confirmation",*dialog,captures))return 2;}window.history()->command({{"action","keepUploading"}},[](Error,QJsonObject){});
 // #2179 Share as one page: History states (pageHistoryStates, above).
 if(!pageHistoryStates("pgw",true,false))return 2;
 }
 // A larger history for the states that need several pages and days: the pager,
 // day sections with a pinned and a continued heading, the selection bar in the
 // header, filter chips on one and two lines and the gallery's day sections.
 if(catalogShard().enter("pages",captures)){
  DataDir pagesData("pgp");if(!pagesData.isValid())return 2;SettingsService pagesSettings(pagesData.filePath("synthetic-config.json"),[](const QString&,const QJsonObject&){return Error{};});if(!pagesSettings.save(config,{}))return 2;
  ProviderRegistry pagesRegistry;Source pagesSource;OperationService pagesOperations(pagesData.filePath("data"),pagesSettings,pagesRegistry,pagesSource);installCatalogText(pagesOperations);if(!waitUntil([&]{return pagesOperations.ready();}))return 2;
  {HistoryStore ledger(pagesOperations.databasePath());const int perDay[]={4,14,9,20,15,6};int serial=0;const auto today=QDateTime::currentDateTime();
   for(int day=0;day<6;++day)for(int j=0;j<perDay[day];++j,++serial){
    Operation op;op.id=QString("synthetic-page-%1").arg(serial,3,10,QChar('0'));const auto created=day==0?today.addSecs(-300-j*900):QDateTime(today.date().addDays(-day),QTime(22,0)).addSecs(-j*1500);op.created=created.toUTC().toString(Qt::ISODateWithMs);op.action=QStringList{"region","window","desktop","clipboard"}[serial%4];op.restore(OperationState::Completed);op.settings=pagesSettings.snapshot();const bool proton=serial%3!=0;op.destination.providerId=proton?"proton-drive":"s3";op.destination.profileId=proton?"synthetic-proton":"synthetic-archive";op.destination.profileRevision="synthetic-revision";
    OperationItem item;item.artifact.id=op.id+"-file";item.artifact.name=QString("Screenshot %1 — %2.png").arg(created.toString("yyyy-MM-dd HH.mm.ss"),QStringList{"Region","Window","Desktop","Clipboard"}[serial%4]);item.artifact.mime="image/png";item.artifact.category="images";item.artifact.bytes=35840+serial*97;item.artifact.previewPath=data.filePath(QString("synthetic-preview-%1.png").arg(serial%8));item.local.status="disabled";
    item.uploadStatus="uploaded";item.remoteStatus="present";item.shareStatus="shared";item.receipt.destination=op.destination;item.receipt.publicationId=op.id;item.receipt.objectReference=QJsonObject{{"fileUid",op.id}};item.receipt.directUrl="https://captures.example.invalid/"+op.id;
    if(serial==2||serial==30){op.restore(OperationState::Partial);item.uploadStatus="failed";item.remoteStatus="not_requested";item.shareStatus="not_requested";item.receipt={};item.error={"synthetic_network","Connection interrupted. Try again.",{}};}
    // #2179: pages sit among the screenshots, one History entry each: an encrypted titled page and an untitled one.
    if(serial==1||serial==3){const bool titled=serial==1;QJsonArray items;qint64 content=4;for(int i=0;i<(titled?7:3);++i){items.append(QJsonObject{{"name",QString("step-%1.png").arg(i+1)},{"type","image/png"},{"size",40960+i*1024},{"caption",titled&&i==0?QStringLiteral("Open Destinations."):QString()}});content+=40960+i*1024;}
     op.action="page";op.destination.providerId="s3";op.destination.profileId="synthetic-archive";item.receipt.destination=op.destination;item.receipt.objectReference=QJsonObject{{"schemaVersion",1},{"key",op.id+".html"},{"versionId",""},{"sha256",QString(64,'a')},{"bytes",36000}};item.artifact.name=titled?QStringLiteral("Reset a destination"):QStringLiteral("Page · 3 items");item.artifact.mime=HistoryModel::pageMime;item.artifact.category="other";item.artifact.bytes=content;if(!titled)item.artifact.previewPath.clear();
     if(titled)item.encrypt={{"status","encrypted"},{"key",QString("v1.")+"synthetic-catalog"+"-key"},{"page",QJsonObject{{"id",op.id+"-page"},{"name","Q7mz2PaX0bLk.html"},{"mime","text/html"},{"bytes",double(content*4/3)}}}};
     item.page=QJsonObject{{"manifest",QJsonObject{{"v",1},{"title",titled?QStringLiteral("Reset a destination"):QString()},{"items",items}}},{"encrypted",titled},{"contentBytes",double(content)},{"pageBytes",double(content*4/3)},{"built",false}};}
    op.items.append(item);if(ledger.saveOperation(op))return 2;}}
  HistoryService pagesHistory(pagesOperations);UiSessionFixture pagesFixture(pagesSettings,pagesOperations,pagesHistory);MainWindow pages(pagesFixture.session);pages.resize(1440,960);pages.show();pages.navigate("history");
  auto* rows=pages.findChild<QListView*>("historyList");auto* model=qobject_cast<HistoryModel*>(rows->model());if(!waitUntil([&]{return !model->busy()&&model->total()==68;}))return 2;
  auto drive=[&](const QJsonObject& params){bool done=false;pages.history()->command(params,[&](Error e,QJsonObject){if(e)qWarning()<<"catalog ui.history"<<params<<e.code;done=true;});waitUntil([&]{return done;});putgd::test::settle(300);return waitUntil([&]{return !model->busy()&&pages.history()->historyState()["countLabel"].toString()!="";});};
  auto shoot=[&](const QString& name){settleForFrame(name);app.processEvents();const auto image=steadyGrab(pages);if(!image.save(catalogShard().path(output,name+".png"))||!writeInventory(output,name,pages))return false;captures.append(QJsonObject{{"file",name+".png"},{"controls",name+".controls.json"},{"width",image.width()},{"height",image.height()}});return true;};
  if(!drive({{"action","inspect"}})||!shoot("history-pages"))return 2;
  // Scrolled into Yesterday: its heading stays pinned over the rows.
  for(int row=0;row<model->rowCount();++row)if(model->data(model->index(row),HistoryModel::DayRole).toString()=="Yesterday"){rows->scrollTo(model->index(row+3),QAbstractItemView::PositionAtTop);break;}
  if(!shoot("history-pinned-day"))return 2;rows->scrollToTop();
  drive({{"action","select"},{"ids",QJsonArray{model->record(1)["operationId"].toString()}}});drive({{"action","closeDetails"}});if(!shoot("history-details-closed"))return 2;
  drive({{"action","select"},{"ids",QJsonArray{model->record(0)["operationId"].toString(),model->record(1)["operationId"].toString(),model->record(3)["operationId"].toString()}}});if(!shoot("history-selection-header"))return 2;
  drive({{"action","clearSelection"}});drive({{"action","openDetails"}});drive({{"action","nextPage"}});if(!shoot("history-page-continued"))return 2;
  drive({{"action","goToPage"},{"page",1}});drive({{"action","setFilter"},{"key","profileId"},{"value","synthetic-proton"}});if(!shoot("history-filter-chips"))return 2;
  for(const auto& [key,value]:QList<std::pair<QString,QString>>{{"from",QDate::currentDate().addDays(-5).toString(Qt::ISODate)},{"to",QDate::currentDate().toString(Qt::ISODate)},{"uploadStatus","uploaded"},{"remoteStatus","available"},{"mime","image/png"},{"localStatus","disabled"},{"includeCanceled","true"}})drive({{"action","setFilter"},{"key",key},{"value",value}});
  pages.resize(1060,680);drive({{"action","inspect"}});if(!shoot("history-filter-chips-more"))return 2;
  drive({{"action","clearFilters"}});pages.resize(1440,960);drive({{"action","setView"},{"view","gallery"}});if(!shoot("history-gallery-days"))return 2;
 }
 }
 // Editor: the same widgets the --edit-image helper shows, over a synthetic capture.
 if(catalogShard().enter("editor",captures)){
 if(!inventoryOnly()&&!editorIcons().save(catalogShard().path(output,"00-editor-icons.png")))return 2;
 {
  editor::EditDocument doc(syntheticCapture(1));QJsonArray created;QString code,message;
  const QJsonArray edits{
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","redact"},{"rect",QJsonArray{61,194,256,40}}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","blur"},{"rect",QJsonArray{337,194,256,130}},{"strength",18}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","arrow"},{"from",QJsonArray{820,520}},{"to",QJsonArray{700,330}}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","rectangle"},{"rect",QJsonArray{605,186,272,146}}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","highlight"},{"rect",QJsonArray{61,348,180,28}}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","text"},{"at",QJsonArray{620,530}},{"text","New total"}}}}};
  if(!editor::Commands::apply(doc,edits,created,code,message)){qCritical("%s",qPrintable(message));return 2;}
  EditorWindow editor(doc);editor.setDestination("Private upload to Project archive","Project archive","private",false);editor.resize(1180,820);editor.show();
  auto grab=[&](const QString& name){settleForFrame(name);app.processEvents();if(!checkSteppers(editor))return false;const auto image=steadyGrab(editor);const auto path=catalogShard().path(output,name+".png");if(!image.save(path))return false;if(!native.step(editor,name)||!writeInventory(output,name,editor))return false;captures.append(QJsonObject{{"file",name+".png"},{"controls",name+".controls.json"},{"width",image.width()},{"height",image.height()}});return true;};
  editor.selectTool(editor::Tool::Redact);if(!grab("20-editor-redact"))return 2;
  editor.selectTool(editor::Tool::Blur);if(!grab("21-editor-blur-warning"))return 2;
  editor.findChild<QWidget*>("blurStrength")->setFocus(Qt::TabFocusReason);if(!grab("21a-editor-blur-focus"))return 2;
  editor.selectTool(editor::Tool::Arrow);if(!grab("22-editor-arrow-style"))return 2;
  // A crop draft over mixed content shows the dual-stroke guides and the crop fields.
  editor.selectTool(editor::Tool::Crop);editor.viewCommand({{"action","geometry"},{"rect",QJsonArray{40,150,640,420}}},code,message);if(!grab("23-editor-crop"))return 2;
  editor.canvas().cancelCrop();editor.resize(900,620);if(!grab("24-editor-compact"))return 2;
  // A selected mark with collapsed geometry, then its expanded fields and Save a copy… feedback.
  editor.resize(1180,820);editor.selectTool(editor::Tool::Select);editor.canvas().select(quint64(created[3].toDouble()));if(!grab("26-editor-selected"))return 2;
  editor.setDestination("Private upload to Production screenshots for customer support, Europe, Middle East and Asia-Pacific teams, release readiness and accessibility reviews","Production screenshots for customer support, Europe, Middle East and Asia-Pacific teams, release readiness and accessibility reviews","private",false);editor.resize(900,620);if(!grab("26g-editor-long-destination"))return 2;
  editor.setDestination("Private upload to Project archive","Project archive","private",false);
  editor.resize(1060,820);if(!grab("26c-editor-1060"))return 2;
  editor.viewCommand({{"action","geometryDetails"}},code,message);if(!grab("26h-editor-geometry-expanded"))return 2;editor.viewCommand({{"action","geometryDetails"}},code,message);
  editor.viewCommand({{"action","keyboardHelp"}},code,message);putgd::test::settle(100);if(!grab("26d-editor-keyboard-help"))return 2;editor.viewCommand({{"action","keyboardHelp"}},code,message);editor.selectTool(editor::Tool::Text);if(!grab("26e-editor-text-stepper-1060"))return 2;editor.selectTool(editor::Tool::Select);editor.canvas().select(quint64(created[3].toDouble()));editor.resize(1180,820);
  {auto* zoom=editor.findChild<QToolButton*>("editorZoom");zoom->menu()->popup(zoom->mapToGlobal(QPoint(0,zoom->height())));putgd::test::settle(100);if(!singleFrame(*zoom->menu()).save(catalogShard().path(output,"26f-editor-zoom-menu.png")))return 2;zoom->menu()->close();}
  editor.activateWindow();editor.canvas().setFocus(Qt::TabFocusReason);QTest::keyClick(&editor.canvas(),Qt::Key_Tab);if(!grab("26a-editor-properties-focus"))return 2;
  {editor::Shape label;label.kind=editor::Shape::Kind::Text;label.text="Edge label";label.fontPixels=20;const QFontMetrics metrics(editor::textFont({},20));label.rect=QRect(QPoint(800,520),QSize(metrics.horizontalAdvance(label.text)+1,metrics.height()));const auto id=doc.add(label);editor.documentEdited();editor.canvas().select(id);auto* size=editor.findChild<QSpinBox*>("textSize");size->setValue(200);if(doc.find(id)->fontPixels>=200||!grab("26j-editor-text-size-at-edge"))return 2;doc.remove(id);editor.documentEdited();}
  {editor::Shape label;label.kind=editor::Shape::Kind::Text;label.rect=QRect(940,580,20,20);label.text="Edge label";const auto id=doc.add(label);editor.documentEdited();editor.canvas().select(id);editor.canvas().setFocus();QTest::keyClick(&editor.canvas(),Qt::Key_Return);auto* field=editor.canvas().findChild<QLineEdit*>("annotationText");if(!field||!field->isVisible())return 2;field->setText("Long annotation text extends past the image edge");if(!grab("26b-editor-text-edge"))return 2;editor.canvas().finishText(false);QApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);label=*doc.find(id);label.rect.moveTopLeft(QPoint(460,420));doc.replace(label);editor.documentEdited();editor.canvas().select(id);editor.canvas().setFocus();QTest::keyClick(&editor.canvas(),Qt::Key_Return);field=editor.canvas().findChild<QLineEdit*>("annotationText");if(!field||!field->isVisible())return 2;field->setText("Review ready");if(!grab("26i-editor-text-anchor"))return 2;editor.canvas().finishText(false);doc.remove(id);editor.documentEdited();editor.canvas().select(quint64(created[3].toDouble()));}
  {editor::Shape label;label.kind=editor::Shape::Kind::Text;label.rect=QRect(940,360,20,20);label.text="Clipped note";const auto first=doc.add(label);label.rect.moveTopLeft({800,500});const auto second=doc.add(label);editor.documentEdited();editor.canvas().select(0);
   editor.viewCommand({{"action","selectAffectedText"}},code,message);if(!grab("26j-editor-affected-text"))return 2;
   editor.selectTool(editor::Tool::Crop);editor.viewCommand({{"action","geometry"},{"rect",QJsonArray{40,150,640,420}}},code,message);editor.viewCommand({{"action","selectAffectedText"}},code,message);if(!grab("26k-editor-affected-crop"))return 2;
   editor.canvas().cancelCrop();doc.remove(first);doc.remove(second);editor.documentEdited();editor.canvas().select(quint64(created[3].toDouble()));}
  editor.showSaved("/home/synthetic/Pictures/put.gd-edit-2026-10-26-14-03-22.png");if(!grab("27-editor-saved"))return 2;editor.resize(900,620);if(!grab("27b-editor-saved-compact"))return 2;editor.resize(1180,820);
  editor.showSavedCopy();if(!grab("27a-editor-folder-failed"))return 2;
  editor.showSaveFailed("/media/synthetic/readonly/put.gd-edit-2026-10-26-14-03-22.png","Permission denied");if(!grab("28-editor-save-failed"))return 2;editor.resize(900,620);if(!grab("28c-editor-save-failed-compact"))return 2;editor.resize(1180,820);
  {auto* target=editor.findChild<Ui::ElidedLabel*>("editorSaveError");editor.findChild<QToolButton*>("editorSaveDetails")->click();if(!target->fullTextPopup())return 2;if(!grab("28a-editor-save-path"))return 2;const auto popup=singleFrame(*target->fullTextPopup());if(!popup.save(catalogShard().path(output,"28b-editor-save-path-popup.png")))return 2;captures.append(QJsonObject{{"file","28b-editor-save-path-popup.png"},{"width",popup.width()},{"height",popup.height()}});target->fullTextPopup()->close();}
  editor.canvas().select(0);editor.resize(900,620);
  // Discard… asks first; the dialog alone, as the desktop shows it over the editor.
  editor.viewCommand({{"action","discard"}},code,message);if(auto* box=editor.findChild<QDialog*>("confirmAction")){putgd::test::settle(450);app.processEvents();if(!saveDialog(output,"19-editor-discard-confirm",*box,captures))return 2;}else return 2;
  editor.viewCommand({{"action","keepEditing"}},code,message);
  // Custom color… opens put.gd's colour picker; captured while it waits, then cancelled.
  {bool captured=false;QTimer::singleShot(450,&app,[&]{if(auto* picker=qobject_cast<QDialog*>(QApplication::activeModalWidget())){captured=saveDialog(output,"19a-editor-custom-color",*picker,captures);picker->reject();}});
   if(auto* custom=editor.findChild<QToolButton*>("customColor"))custom->click();if(!captured)return 2;}
  {QTemporaryDir copy;if(!copy.isValid())return 2;const auto target=copy.filePath("preview-copy.png");if(!editor.writeCopy(target))return 2;
   if(!singleFrame(editor).save(catalogShard().path(output,"29a-editor-saving.png")))return 2;
   captures.append(QJsonObject{{"file","29a-editor-saving.png"},{"width",editor.width()},{"height",editor.height()}});
   if(!waitUntil([&]{return !editor.savingCopy();})||QFileInfo(target).size()<=0)return 2;}
  // The next fixtures retain saved-copy feedback, including its accessible
  // description. Use the same synthetic path in every shard after the save.
  editor.showSaved("/home/synthetic/Pictures/preview-copy.png");
  editor.setBusy("Preparing the edited image…");if(!grab("25-editor-finalizing"))return 2;
  {editor::Shape label;label.kind=editor::Shape::Kind::Text;label.rect=QRect(doc.imageRect().right()-20,doc.imageRect().bottom()-40,20,20);label.text="Annotation beyond the image edge";const auto id=doc.add(label);editor.documentEdited();if(!grab("25a-editor-finalizing-warning"))return 2;doc.remove(id);editor.documentEdited();}
  // A result over the output's limit: editing resumes with the reason, and a
  // destination too long to sit beside the actions wraps above them.
  editor.setDestination("Upload to Production screenshots for customer support (EU) · Shared link","Production screenshots for customer support (EU)","share",true);
  editor.showPreparationFailed("Edited image is 41.3 MB, over the 25 MB limit. The upload didn't start. Crop it and select Upload again, or select Save a copy… instead.");if(!grab("29-editor-preparation-failed"))return 2;
  // Clear state 29's failure and the earlier saved-copy feedback before the swatches.
  editor.viewCommand({{"action","keepEditing"}},code,message);if(!code.isEmpty())return 2;
  editor.viewCommand({{"action","dismissSavedCopy"}},code,message);if(!code.isEmpty())return 2;
  editor.setDestination("Private upload to Project archive","Project archive","private",false);
  const auto clean=editor.viewState();if(!clean["preparationFailure"].isNull()||clean["saveFeedbackVisible"].toBool()||!clean["message"].isNull())return 2;
  editor.selectTool(editor::Tool::Arrow);editor.setRecentColors({"#123456","#abcdef"});if(!grab("29b-editor-recent-colours"))return 2;
  editor.allowClose();editor.close();
 }
 {
  // #1362: step numbers, pen, ellipse, line, pixelate and Copy image.
  editor::EditDocument doc(syntheticCapture(2));QJsonArray created;QString code,message;
  const QJsonArray edits{
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","step"},{"at",QJsonArray{90,112}}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","step"},{"at",QJsonArray{360,236}},{"color","#facc15"}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","step"},{"at",QJsonArray{636,236}},{"color","#3b82f6"}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","ellipse"},{"rect",QJsonArray{600,186,300,150}}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","line"},{"from",QJsonArray{61,470}},{"to",QJsonArray{640,470}},{"color","#22c55e"}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","pen"},{"width",4},{"points",QJsonArray{QJsonArray{70,520},QJsonArray{110,500},QJsonArray{150,530},QJsonArray{195,505},QJsonArray{240,526},QJsonArray{290,498},QJsonArray{340,520}}}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","blur"},{"rect",QJsonArray{337,194,256,130}},{"style","pixelate"},{"strength",14}}}}};
  if(!editor::Commands::apply(doc,edits,created,code,message)){qCritical("%s",qPrintable(message));return 2;}
  EditorWindow editor(doc);editor.setDestination("Private upload to Project archive","Project archive","private",false);editor.resize(1180,820);editor.show();
  auto grab=[&](const QString& name){settleForFrame(name);app.processEvents();if(!checkSteppers(editor))return false;const auto image=steadyGrab(editor);const auto path=catalogShard().path(output,name+".png");if(!image.save(path))return false;if(!native.step(editor,name)||!writeInventory(output,name,editor))return false;captures.append(QJsonObject{{"file",name+".png"},{"controls",name+".controls.json"},{"width",image.width()},{"height",image.height()}});return true;};
  editor.selectTool(editor::Tool::Step);if(!grab("30-editor-step"))return 2;
  editor.selectTool(editor::Tool::Select);editor.canvas().select(quint64(created[1].toDouble()));if(!grab("30a-editor-step-selected"))return 2;
  editor.selectTool(editor::Tool::Pen);if(!grab("30b-editor-pen"))return 2;
  editor.selectTool(editor::Tool::Select);editor.canvas().select(quint64(created[5].toDouble()));if(!grab("30c-editor-pen-selected"))return 2;
  editor.selectTool(editor::Tool::Ellipse);if(!grab("30d-editor-ellipse"))return 2;
  editor.selectTool(editor::Tool::Select);editor.canvas().select(quint64(created[4].toDouble()));if(!grab("30e-editor-line-selected"))return 2;
  editor.selectTool(editor::Tool::Blur);editor.viewCommand({{"action","blurStyle"},{"style","pixelate"}},code,message);if(!code.isEmpty()||!grab("30f-editor-pixelate"))return 2;
  editor.selectTool(editor::Tool::Select);editor.canvas().select(quint64(created[6].toDouble()));if(!grab("30g-editor-pixelate-selected"))return 2;
  editor.canvas().select(0);editor.showCopied();if(!grab("30h-editor-image-copied"))return 2;
  editor.exportForCopy([](const QByteArray&,const QSize&,const QString&){});editor.showCopyFailed("the clipboard is not available");if(!grab("30i-editor-copy-failed"))return 2;
  editor.viewCommand({{"action","dismissSavedCopy"}},code,message);
  editor.selectTool(editor::Tool::Line);editor.resize(900,620);if(!grab("30j-editor-compact-toolbar"))return 2;
  editor.resize(editor.minimumSizeHint().width(),620);if(!grab("30k-editor-minimum-width"))return 2;
  // #1893: the Style tool with Graphite on, then Paper with large padding seen from Select: the canvas shows the frame.
  editor.resize(1180,820);editor.setSavedStyle(CaptureStyle::preset("graphite"));editor.selectTool(editor::Tool::Style);
  editor.applyCommands({QJsonObject{{"op","style"},{"preset","graphite"}}},code,message);if(!code.isEmpty()||!grab("30q-editor-style"))return 2;
  editor.applyCommands({QJsonObject{{"op","style"},{"preset","paper"},{"padding","large"}}},code,message);editor.selectTool(editor::Tool::Select);if(!code.isEmpty()||!grab("30r-editor-style-canvas"))return 2;
  editor.allowClose();editor.close();
 }
 {
  // #1428: Copy text over a synthetic page with a QR code, and Quick redact.
  // A fake stands in for the putgd-ocr helper: it returns the drawn words.
  QImage page(1100,640,QImage::Format_RGB32);page.fill(Qt::white);
  QList<TextWord> words;QList<int> tops;
  {
   QPainter painter(&page);QFont font(Ui::uiFamily());font.setPixelSize(24);painter.setFont(font);painter.setPen(QColor("#1f2328"));const QFontMetrics metrics(font);
   const QStringList lines{"Release checklist for the November build","Send the signed notes to jane.doe@example.com today","Support line: +1 202 555 0143 between 9 and 5","Staging host 10.20.30.40 stays up until Friday"};
   int y=70;
   for(const auto& line:lines){int x=60;tops.append(y-metrics.ascent());for(const auto& word:line.split(' ')){painter.drawText(x,y,word);words.append({word,QRect(x,y-metrics.ascent(),metrics.horizontalAdvance(word),metrics.height()),94});x+=metrics.horizontalAdvance(word+' ');}y+=56;}
   qr::Matrix matrix;qr::encode("https://example.com/notes/november",matrix);painter.drawImage(QPoint(780,320),qr::image(matrix,6));
  }
  TextResult fake;fake.lineTops=tops;fake.words=words;fake.candidates=words;
  {QStringList text;int line=-1;for(const auto& word:words){const int index=int(tops.indexOf(word.rect.top()));if(index!=line){if(line>=0)text.append("\n");line=index;}else text.append(" ");text.append(word.text);}fake.text=text.join("");}
  TextCode code;code.format="QRCode";code.text="https://example.com/notes/november";code.length=code.text.size();code.quad={QPoint(780,320),QPoint(1010,320),QPoint(1010,550),QPoint(780,550)};fake.codes={code};
  editor::EditDocument doc(page);EditorWindow editor(doc);editor.setDestination("Private upload to Project archive","Project archive","private",false);editor.resize(1180,820);
  editor.text().setRunner([fake](const QImage&,const textjob::Options&,Error&,TextJob::Cancel){return fake;});
  editor.show();
  auto grab=[&](const QString& name){settleForFrame(name);app.processEvents();if(!checkSteppers(editor))return false;const auto image=steadyGrab(editor);const auto path=catalogShard().path(output,name+".png");if(!image.save(path))return false;if(!native.step(editor,name)||!writeInventory(output,name,editor))return false;captures.append(QJsonObject{{"file",name+".png"},{"controls",name+".controls.json"},{"width",image.width()},{"height",image.height()}});return true;};
  editor.selectTool(editor::Tool::CopyText);if(!waitUntil([&]{return editor.text().state()=="completed";}))return 2;
  editor.text().layer().select(8,14);editor.textSelectionEdited();if(!grab("30l-editor-copy-text"))return 2;
  editor.selectTool(editor::Tool::Redact);bool redacted=false;editor.quickRedact({"email","phone","ip"},[&](Error error,QJsonObject){redacted=!error;});if(!waitUntil([&]{return redacted;}))return 2;
  editor.canvas().select(0);if(!grab("30m-editor-quick-redact"))return 2;
  // #1618: a selected suggested mark names the kind of text that suggested it in the Redact panel.
  if(doc.shapes().isEmpty()||doc.shapes().first().suggested!="email")return 2;
  editor.canvas().select(doc.shapes().first().id);if(!grab("30p-editor-quick-redact-suggested-selected"))return 2;
  // #1618: the menu with My username and name and My redaction list, the list entry off until Settings has a list, then on; and Remove suggestions once marks were suggested.
  {auto* menu=editor.findChild<QToolButton*>("quickRedact")->menu();
   const auto shot=[&](const QString& name){menu->popup(editor.mapToGlobal(QPoint(40,300)));putgd::test::settle(200);app.processEvents();const auto image=singleFrame(*menu);menu->hide();if(!image.save(catalogShard().path(output,name+".png")))return false;captures.append(QJsonObject{{"file",name+".png"},{"width",image.width()},{"height",image.height()}});return true;};
   if(!menu->findChild<QAction*>("quickRedact_name")||!menu->findChild<QAction*>("quickRedact_list")||!menu->findChild<QAction*>("quickRedact_remove"))return 2;
   if(menu->findChild<QAction*>("quickRedact_list")->isEnabled())return 2; // nothing saved: off, with a tooltip pointing to Settings
   if(!shot("30n-editor-quick-redact-menu-list-off"))return 2;
   editor.setRedactList({"build-host-7","Project Aurora"},{"\\bJIRA-\\d+\\b"});
   if(!menu->findChild<QAction*>("quickRedact_list")->isEnabled())return 2;
   if(!shot("30o-editor-quick-redact-menu"))return 2;}
  editor.allowClose();editor.close();
 }
 {
  // #1428: History's Show QR code window, black on white in both themes.
  QrCodeWindow window("item","screenshot.png","https://example.com/i/Kx7Qm2Zp.png",{});window.show();putgd::test::settle(300);app.processEvents();
  const auto image=steadyGrab(window);if(!image.save(catalogShard().path(output,"69-history-qr-code.png")))return 2;
  captures.append(QJsonObject{{"file","69-history-qr-code.png"},{"width",image.width()},{"height",image.height()}});window.close();
 }
 {
  // #1804: the prompt before an upload whose capture shows sensitive text, and the one for a check that
  // couldn't finish. Synthetic capture: a terminal line with a test card number already covered.
  QImage capture(960,540,QImage::Format_RGB32);capture.fill(QColor("#1e1e1e"));
  {QPainter painter(&capture);painter.setFont(Ui::monoFont(28));painter.setPen(QColor("#e6e6e6"));painter.drawText(40,120,"$ pay --card");painter.fillRect(QRect(240,150,420,44),Qt::black);painter.drawText(40,240,"Payment accepted");}
  const auto prompt=[&](const QString& name,SensitivePrompt::Model model){
   SensitivePrompt window(std::move(model));window.show();putgd::test::settle(300);app.processEvents();
   const auto image=steadyGrab(window);if(!image.save(catalogShard().path(output,name+".png"))||!writeInventory(output,name,window))return false;
   captures.append(QJsonObject{{"file",name+".png"},{"controls",name+".controls.json"},{"width",image.width()},{"height",image.height()}});window.hide();return true;};
  // #2134: a finding offers Not sensitive, as the editor helper offers it.
  SensitivePrompt::Model found;found.findings.found={{"card",1},{"key",1}};found.preview=capture;found.destination="Upload to Project archive · Shared link";found.falseAlarmAllowed=true;
  if(!prompt("70a-sensitive-prompt",found))return 2;
  {
   // #2134: after Not sensitive, the report's line under it; the choices stay.
   SensitivePrompt window(found);window.show();putgd::test::settle(300);window.showFalseAlarm("saved","Report saved for diagnostics.");putgd::test::settle(200);app.processEvents();
   const auto image=steadyGrab(window);if(!image.save(catalogShard().path(output,"70f-sensitive-prompt-report-saved.png"))||!writeInventory(output,"70f-sensitive-prompt-report-saved",window))return 2;
   captures.append(QJsonObject{{"file","70f-sensitive-prompt-report-saved.png"},{"controls","70f-sensitive-prompt-report-saved.controls.json"},{"width",image.width()},{"height",image.height()}});window.hide();
  }
  SensitivePrompt::Model partial;partial.findings.complete=false;partial.findings.reason="truncated";partial.preview=capture;partial.destination=found.destination;
  if(!prompt("70b-sensitive-prompt-incomplete",partial))return 2;
  // PaddleOCR chosen with no model downloaded: the prompt says to download it, not that recognition is unavailable.
  SensitivePrompt::Model noModel=partial;noModel.findings.reason="model_missing";
  if(!prompt("70j-sensitive-prompt-paddle-model-missing",noModel))return 2;
  SensitivePrompt::Model files;files.findings.found={{"card",2}};files.editAllowed=false;files.file="File 2 of 3: receipt.png";files.preview=capture;files.destination=found.destination;files.falseAlarmAllowed=true;
  if(!prompt("70c-sensitive-prompt-files",files))return 2;
  // #1820: card numbers on Redact automatically, email on Warn: the card is covered already, the prompt asks about the email.
  SensitivePrompt::Model mixed;mixed.findings.found={{"email",1}};mixed.covered={{"card",1}};mixed.preview=capture;mixed.destination=found.destination;mixed.falseAlarmAllowed=true;
  if(!prompt("70d-sensitive-prompt-mixed",mixed))return 2;
  // #2179: a page's item, named by its place on the page; Cancel shares nothing and the draft stays.
  SensitivePrompt::Model pageItem;pageItem.findings.found={{"card",1}};pageItem.file="Item 2 of 5: receipt.png";pageItem.page="composer";pageItem.preview=capture;pageItem.destination="Share page to Team bucket (S3)";pageItem.falseAlarmAllowed=true;
  if(!prompt("70g-sensitive-prompt-page",pageItem))return 2;
 }
 {
  // #2183: Capture scrolling region & edit's capture over the editor's 24 MP admission: why, and the capture
  // offered without editing; after Save a copy…, the saved line and Close; on a local-only route, Keep.
  const auto shoot=[&](const QString& name,TooLargePrompt::Model model,const std::function<void(TooLargePrompt&)>& then){
   TooLargePrompt window(std::move(model));window.show();putgd::test::settle(300);if(then)then(window);putgd::test::settle(150);app.processEvents();
   const auto image=steadyGrab(window);if(!image.save(catalogShard().path(output,name+".png"))||!writeInventory(output,name,window))return false;
   captures.append(QJsonObject{{"file",name+".png"},{"controls",name+".controls.json"},{"width",image.width()},{"height",image.height()}});window.hide();return true;};
  TooLargePrompt::Model large;large.width=1600;large.height=22400;large.limitPixels=24000000;large.destination="Upload to Project archive · Shared link";large.sensitiveCheck=true;
  if(!shoot("70g-too-large-to-edit",large,{}))return 2;
  if(!shoot("70h-too-large-to-edit-saved",large,[](TooLargePrompt& window){window.showSaved("/home/user/Pictures/put.gd-scroll-2026-11-30-14-02-11.png");}))return 2;
  TooLargePrompt::Model local=large;local.destination="Save to the local archive";local.uploads=false;
  if(!shoot("70i-too-large-to-edit-local",local,{}))return 2;
 }
 {
  // Dark app content must keep a visible image boundary in either scheme.
  QImage image(960,600,QImage::Format_RGB32);image.fill(QColor("#191919"));
  QPainter painter(&image);painter.fillRect(QRect(0,0,960,44),QColor("#202020"));painter.setFont(Ui::font());painter.setPen(QColor("#F0F0EC"));painter.drawText(QRect(24,0,900,44),Qt::AlignVCenter,"Synthetic dark screenshot");painter.end();
  editor::EditDocument doc(image);EditorWindow editor(doc);editor.setDestination("Private upload to Project archive","Project archive","private",false);editor.resize(1180,820);editor.selectTool(editor::Tool::Select);editor.show();putgd::test::settle(450);
  const auto captured=steadyGrab(editor);if(!captured.save(catalogShard().path(output,"26l-editor-dark-content.png")))return 2;
  captures.append(QJsonObject{{"file","26l-editor-dark-content.png"},{"width",captured.width()},{"height",captured.height()}});editor.allowClose();editor.close();
 }
 {
  // #2134: the editor the sensitive text check opened, in the Redact tool, with Not sensitive beside Quick redact; in a
  // narrow window the two stack instead of clipping.
  QImage image(960,600,QImage::Format_RGB32);image.fill(QColor("#f4f4f2"));
  QPainter painter(&image);painter.setFont(Ui::monoFont(26));painter.setPen(QColor("#202020"));painter.drawText(40,120,"GET /api/v2/orders   200 63292");painter.fillRect(QRect(330,96,190,34),Qt::black);painter.end();
  for(const auto& [name,size]:{std::pair{QStringLiteral("26m-editor-not-sensitive"),QSize(1180,820)},std::pair{QStringLiteral("26n-editor-not-sensitive-narrow"),QSize(760,700)}}){
   editor::EditDocument doc(image);EditorWindow editor(doc);editor.setDestination("Upload to Project archive","Project archive","share",false);editor.resize(size);editor.selectTool(editor::Tool::Redact);editor.offerFalseAlarm(true);editor.show();putgd::test::settle(450);
   const auto captured=steadyGrab(editor);if(!captured.save(catalogShard().path(output,name+".png"))||!writeInventory(output,name,editor))return 2;
   captures.append(QJsonObject{{"file",name+".png"},{"controls",name+".controls.json"},{"width",captured.width()},{"height",captured.height()}});editor.allowClose();editor.close();
  }
 }
 }
 }
#ifdef PUTGD_CATALOG_REVIEW
 if(!editorOnly&&catalogShard().enter("review",captures)){
  // Settings recovery at the supported compact width. The Proton loading strip (#2149)
  // runs while the sign-in waits, so the browser retry pins its clock.
 if(!recordOnly){DataDir temp("pgs");if(!temp.isValid())return 2;SettingsService config(temp.filePath("config.json"),[](auto,auto){return Error{};});auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();auto profile=profiles.first().toObject();profile["provider"]="proton-drive";profile["settings"]=ProtonProvider::defaults();profiles[0]=profile;doc["profiles"]=profiles;if(!config.save(doc,{}))return 2;CredentialStore secrets;UiSessionFixture recovery(config,secrets);JsonReply finish;
  recovery.setup.setProviderSetup([&](const QString&,const Destination&,const QJsonObject&,JsonReply done,auto event){finish=done;event({{"event","auth"},{"url","https://account.proton.me/cli?synthetic-preview"}});});host::setTestOpener([](const QUrl&){});MainWindow recover(recovery.session);recover.resize(1060,680);recover.navigate("destinations");recover.show();putgd::test::settle(100);if(!steadyGrab(recover).save(catalogShard().path(output,"settings-proton-signed-out.png")))return 2;captures.append(QJsonObject{{"file","settings-proton-signed-out.png"},{"width",recover.width()},{"height",recover.height()}});recover.findChild<QPushButton*>("connectProtonAccount")->click();if(!waitUntil([&]{return recover.settings()->saveViewState()["setupJobs"].toArray().size()==1&&recover.findChild<QLabel*>("protonAccountStatus")->text().contains("browser");}))return 2;const auto job=recover.settings()->saveViewState()["setupJobs"].toArray().first().toObject()["setupId"].toString();recover.settings()->protonBrowserFinished(job,{{"opened",false}});putgd::test::settle(100);{auto* strip=recover.findChild<Ui::ActivityStrip*>("protonLoading");if(!strip||!waitUntil([&]{return strip->active()&&strip->height()==strip->sizeHint().height()&&strip->height()>0;})){qCritical("The Proton loading strip did not open for the browser retry");return 2;}strip->setProperty("uiActivityClock",0.42);strip->update();if(!steadyGrab(recover).save(catalogShard().path(output,"settings-proton-browser-retry.png")))return 2;strip->setProperty("uiActivityClock",QVariant());}captures.append(QJsonObject{{"file","settings-proton-browser-retry.png"},{"width",recover.width()},{"height",recover.height()}});finish({"synthetic_cancelled","Synthetic preview finished",{}},{});host::setTestOpener({});
  // The job list can empty before its terminal feedback arrives. Acknowledge
  // that visible result before starting the missing-config capture.
  if(!waitUntil([&]{return recover.settings()->saveViewState()["setupJobs"].toArray().isEmpty()&&recover.findChild<QLabel*>("settingsStatus")->property("errorCode").toString()=="synthetic_cancelled";}))return 2;
  recover.navigate("settings");settingsPage(recover.findChild<QTabWidget*>("settingsTabs"),"Advanced");QFile::remove(config.path());recover.findChild<QPushButton*>("openConfigEditor")->click();auto* scroll=qobject_cast<QScrollArea*>(recover.findChild<QTabWidget*>("settingsTabs")->currentWidget());if(!waitUntil([&]{return recover.findChild<QLabel*>("settingsStatus")->property("errorCode").toString()=="config_missing"&&!recover.findChild<QLabel*>("configEditorFailure")->isHidden();}))return 2;scroll->ensureWidgetVisible(recover.findChild<QLabel*>("configEditorFailure"));if(!steadyGrab(recover).save(catalogShard().path(output,"settings-config-editor-failure.png")))return 2;captures.append(QJsonObject{{"file","settings-config-editor-failure.png"},{"width",recover.width()},{"height",recover.height()}});
 }
 // #1613: the private review in the mock's four states (open; editing with a
 // trim, a cut and two covers; compact 1100×700 with the Edits overlay open on
 // a selected cut; the light theme), over a synthetic frame and synthetic
 // filmstrip tiles (no clip exists here), and the ready control bar.
  record::ReviewWindow::Options o;o.workingClip=catalogShard().path(output,"no-clip.mkv");o.destination="Project archive";o.sharingMode="share";o.links=true;o.uploadSummary="Upload to Project archive · Shared link";o.durationUs=32000000;o.canvas=QSize(960,600);o.availableSize=record::ReviewWindow::defaultSize();o.formats={"mp4","webm","gif","webp"};o.codecs=QJsonObject{{"mp4",QJsonArray{"h264","h265"}},{"webm",QJsonArray{"vp9"}}};
  RecordingConfig config;config.format="mp4";config.codec="h264";config.fps=30;config.audio.system=true;o.audioRecorded=true;
  // No clip exists: hold the frame refresh so the synthetic frame stays until a state asks for one.
  qputenv("PUTGD_RECORD_REVIEW_DELAY_MS","3600000");
  record::ReviewWindow review(o,config);review.resize(record::ReviewWindow::defaultSize());review.show();
  QList<QImage> tileImages;for(int i=0;i<8;++i)tileImages.append(syntheticCapture(i).scaled(128,80,Qt::KeepAspectRatioByExpanding,Qt::SmoothTransformation));
  if(auto* strip=review.findChild<record::FilmstripTimeline*>())strip->setTileSource([&tileImages](qint64 at){return tileImages.value(int(at/4000000)%8);});
  // The frame the resident would decode: the synthetic picture with the covers active at that time.
  RecordingEdit shown;
  auto frameAt=[&](qint64 at){auto image=syntheticCapture(2);QPainter p(&image);for(const auto& m:shown.masks){if(!(m.start<=at&&at<m.end))continue;if(m.annotation())record::paintAnnotation(p,m);else if(m.kind=="solid")p.fillRect(m.rect,Qt::black);else p.drawImage(m.rect,image.copy(m.rect).scaled(std::max(1,m.rect.width()/12),std::max(1,m.rect.height()/12)).scaled(m.rect.size(),Qt::IgnoreAspectRatio,Qt::SmoothTransformation));}return image;};
  auto shot=[&](QWidget& w,const QString& name){
   auto* r=qobject_cast<record::ReviewWindow*>(&w);
   if(r)if(auto* view=r->findChild<record::FrameView*>();view&&view->previewError().isEmpty()){
    const auto at=qint64(r->inspect()["playheadUs"].toDouble());view->setFrame(frameAt(at),at);
   }
   const auto checkLayout=[&]{
    if(r){
     const auto problem=putgd::test::reviewFooterProblem(*r);
     if(!problem.isEmpty()){
      qCritical()<<name<<problem;
      if(!inventoryOnly())w.grab().save(catalogShard().path(output,name+"-failed.png"));
      return false;
     }
    }
    return checkSteppers(w);
   };
   // For inventory, check the layout that passed steadyGrab's successive
   // control and text samples. Renders still check before grabbing pixels.
   if(!inventoryOnly())settleForFrame(name);
   app.processEvents();
   if(!inventoryOnly()&&!checkLayout())return false;
   const auto image=steadyGrab(w);
   if(inventoryOnly()&&!checkLayout())return false;
   if(!image.save(catalogShard().path(output,name+".png")))return false;
   if(!native.step(w,name)||!writeInventory(output,name,w))return false;
   captures.append(QJsonObject{{"file",name+".png"},{"controls",name+".controls.json"},{"width",image.width()},{"height",image.height()}});return true;
  };
  // Each review state also keeps the window's own state (inspect).
  auto inspected=[&](record::ReviewWindow& r,const QString& name){QSaveFile f(catalogShard().path(output,name+".json"));return f.open(QIODevice::WriteOnly)&&f.write(QJsonDocument(r.inspect()).toJson())>0&&f.commit();};
  if(!shot(review,"30-review")||!inspected(review,"30-review"))return 2;
  RecordingEdit edit;edit.revision=2;edit.canUndo=true;edit.trimStart=2600000;edit.trimEnd=29400000;edit.cuts={RecordingCut{"c-wait",13000000,19500000}};
  RecordingMask solid;solid.id="m-solid";solid.kind="solid";solid.rect=QRect(61,194,256,40);solid.start=8200000;solid.end=12600000;
  RecordingMask blur=solid;blur.id="m-blur";blur.kind="blur";blur.rect=QRect(613,194,256,130);blur.start=22100000;blur.end=24900000;
  edit.masks={solid,blur};shown=edit;review.setEdit(edit);
  review.drive({{"action","selectMask"},{"maskId","m-solid"}});review.drive({{"action","seek"},{"time",10400000}});
  if(!shot(review,"31-review-edit")||!inspected(review,"31-review-edit"))return 2;
  {
   RecordingMask label;label.kind="text";label.id="label";label.rect=QRect(350,150,180,40);label.start=9000000;label.end=12200000;
   label.mark.text="Check here";label.mark.size=28;label.mark.color="#dc2626";
   shown.masks.append(label);shown.revision++;review.setEdit(shown);
   review.drive({{"action","selectMask"},{"maskId","label"}});
   if(!shot(review,"31c-review-annotation")||!inspected(review,"31c-review-annotation"))return 2;
   shown=edit;review.setEdit(edit);
  }
  // The edit picture's insets: placing a redaction over a time selection, and Blur's warning.
  {auto* strip=review.findChild<record::FilmstripTimeline*>();emit strip->timeSelected(8200000,12600000);QTest::keyClick(&review,Qt::Key_X);
   if(!shot(review,"31a-review-placing")||!inspected(review,"31a-review-placing"))return 2;QTest::keyClick(&review,Qt::Key_Escape);
   review.drive({{"action","selectMask"},{"maskId","m-blur"}});if(!shot(review,"31b-review-blur-selected")||!inspected(review,"31b-review-blur-selected"))return 2;}
  {auto* strip=review.findChild<record::FilmstripTimeline*>();review.resize(1100,700);putgd::test::settle(100);emit strip->cutSelected("c-wait");review.drive({{"action","seek"},{"time",19500000}});
   auto* toggle=review.findChild<QToolButton*>("editsToggle");if(!toggle||!toggle->isVisible())return 2;toggle->click();
   if(!shot(review,"32-review-compact")||!inspected(review,"32-review-compact"))return 2;
   toggle->click();review.resize(record::ReviewWindow::defaultSize());}
  {const auto scheme=Theme::scheme();Theme::setScheme(Theme::Scheme::Light);review.drive({{"action","selectMask"},{"maskId","m-solid"}});review.drive({{"action","seek"},{"time",10400000}});
   const bool ok=shot(review,"33-review-light")&&inspected(review,"33-review-light");Theme::setScheme(scheme);if(!ok)return 2;}
  // Discard… asks first; the dialog alone, as the desktop shows it over the review.
  review.drive({{"action","discard"}});if(auto* box=review.findChild<QMessageBox*>("confirmAction")){if(!shot(*box,"41-review-discard-confirm"))return 2;}else return 2;review.drive({{"action","keepReviewing"}});
  // An export failure's Details: put.gd's error dialog over the review window.
  review.showExportError("The encoder stopped before the clip was finished (synthetic).");review.drive({{"action","showAdvice"}});
  if(auto* advice=review.findChild<QDialog*>("reviewAdvice")){putgd::test::settle(200);app.processEvents();if(!saveDialog(output,"41a-review-error-advice",*advice,captures))return 2;advice->close();}else return 2;
  review.showError({});
  // A clip over its destination's limit, said above Upload before anything exports: with a saved
  // destination that takes it (the switcher and "Upload to Litterbox instead"), and with none, after
  // the exact export was refused (Upload off), each in both themes.
  {constexpr qint64 mib=1024*1024;
   const auto rules=[](qint64 maximum){return QJsonObject{{"maximumObjectBytes",double(maximum)},{"refusedTypes",QJsonArray{"exe","scr","cpl","doc*","jar"}}};};
   const QJsonObject litterbox{{"profileId","synthetic-litterbox"},{"label","Litterbox"},{"fileRules",rules(1024*mib)},{"summary","Upload to Litterbox · Shared link"},{"sharingMode","share"},{"links",true},{"encrypt",false}};
   for(const bool alternative:{true,false}){
    auto lo=o;lo.destination="Catbox";lo.uploadSummary="Upload to Catbox · Shared link";lo.workingBytes=416*mib;
    lo.upload=QJsonObject{{"profileId","synthetic-catbox"},{"label","Catbox"},{"fileRules",rules(200*mib)},{"alternatives",alternative?QJsonArray{litterbox}:QJsonArray{}}};
    record::ReviewWindow limit(lo,config);limit.resize(record::ReviewWindow::defaultSize());limit.show();
    if(auto* strip=limit.findChild<record::FilmstripTimeline*>())strip->setTileSource([&tileImages](qint64 at){return tileImages.value(int(at/4000000)%8);});
    RecordingEdit whole;whole.revision=1;shown=whole;limit.setEdit(whole);
    // With none to offer, the exact export was refused: the resident reopens the review with its size.
    if(!alternative)limit.reopen({},false,QJsonObject{{"bytes",double(287*mib)},{"revision",1},{"config",config.toJson()}});
    const auto name=alternative?QStringLiteral("43-review-upload-limit"):QStringLiteral("43b-review-upload-limit-none");
    if(!shot(limit,name)||!inspected(limit,name))return 2;
    const auto scheme=Theme::scheme();Theme::setScheme(Theme::Scheme::Light);
    const auto light=alternative?QStringLiteral("43a-review-upload-limit-light"):QStringLiteral("43c-review-upload-limit-none-light");
    const bool ok=shot(limit,light)&&inspected(limit,light);Theme::setScheme(scheme);if(!ok)return 2;
    limit.hide();
   }
   shown=edit;}
  qunsetenv("PUTGD_RECORD_REVIEW_DELAY_MS");
  // The review window's own frame under real input (compact header).
  // Alone on the backdrop, so the driver locates and drives only this window.
  window.hide();review.resize(record::ReviewWindow::defaultSize());review.showNormal();if(!native.chrome(review,"91-review-chrome"))return 2;
  review.hide();window.show();
  record::ControlBar::Options bar;bar.targetLabel="Region · 960 × 600";bar.formats=o.formats;bar.codecs=o.codecs;bar.audioSupported=true;
  // A 1366×768 laptop decides one row or two (two at 150% text).
  record::ControlBar ready(bar,config);ready.fitTo(QRect(0,0,1366,768));ready.show();if(!shot(ready,"33-record-ready-bar"))return 2;
  auto* barFormats=ready.findChild<QComboBox*>("format");if(!barFormats)return 2;
  for(int i=0;i<barFormats->count();++i)if(barFormats->itemData(i).toStringList().first()=="gif"){barFormats->setCurrentIndex(i);break;}
  if(!shot(ready,"33a-record-gif-requested-audio"))return 2;
  for(int i=0;i<barFormats->count();++i)if(barFormats->itemData(i).toStringList()==QStringList{"mp4","h264"}){barFormats->setCurrentIndex(i);break;}
  if(!shot(ready,"33b-record-restored-audio"))return 2;
  ready.setState("recording");ready.setRetained(12300000);if(!shot(ready,"34-record-recording-bar"))return 2;
  ready.setState("paused");if(!shot(ready,"35-record-paused-bar"))return 2;
  ready.setState("recording");if(auto* cancel=ready.findChild<QPushButton*>("cancel"))cancel->click();if(!ready.confirming()||!shot(ready,"36-record-discard-confirm"))return 2;
  ready.findChild<QPushButton*>("keepRecording")->click();ready.setState("paused");if(auto* cancel=ready.findChild<QPushButton*>("cancel"))cancel->click();if(!ready.confirming()||!shot(ready,"42-record-paused-discard-confirm"))return 2;
  ready.findChild<QPushButton*>("keepRecording")->click();ready.setState("ready");ready.setRetained(0);ready.fitTo(QRect(0,0,1024,768));if(!shot(ready,"37-record-ready-narrow"))return 2;
  ready.hide();
  {
   // #1515: every state of the scrolling capture's bar, one size for all.
   record::ScrollBar scroll;
   scroll.setFinishKey("Esc");
   for(const auto& state:QStringList{"ready","waiting","following","lost","scrollingToTop","autoScrolling","resuming","finishing"}){
    scroll.setState(state);scroll.setHeight(state=="ready"||state=="waiting"?950:12340);scroll.setPicture(state!="ready");scroll.setAutoScroll(state=="autoScrolling"||state=="scrollingToTop");scroll.show();
    if(!shot(scroll,"scroll-bar-"+state))return 2;
   }
   // Auto-scroll handed the wheel back: the user moved the mouse, scrolled, or nothing scrolled under the wheel.
   scroll.setHeight(12340);scroll.setAutoScroll(false);
   for(const auto& by:QStringList{"pointer","scrolled","no_movement","lost"}){scroll.setPaused(by);if(!shot(scroll,"scroll-bar-paused-"+by))return 2;}
   // Auto-scroll went back five times and did not find the page (it lays itself out anew).
   scroll.setState("lost","lost");if(!shot(scroll,"scroll-bar-lost-auto-gave-up"))return 2;
   // X11 with a `scroll` hotkey bound: Esc and the key, within the bar's one size.
   scroll.setFinishKey("Esc\nCtrl+Shift+F7");scroll.setState("following");if(!shot(scroll,"scroll-bar-following-x11-keys"))return 2;
   // Wayland with no `scroll` hotkey bound: no key to name.
   scroll.setFinishKey(QString());scroll.setState("following");if(!shot(scroll,"scroll-bar-following-no-key"))return 2;
   scroll.hide();
  }
  // #1364: the microphone toggle with its meter, the state without a microphone, and a recording that lost it.
  {
   auto withMicrophone=bar;withMicrophone.microphoneAvailable=true;withMicrophone.microphoneLabel="Example USB Microphone";
   record::ControlBar off(withMicrophone,config);off.fitTo(QRect(0,0,1366,768));off.show();if(!shot(off,"72-record-ready-microphone-off"))return 2;off.hide();
   auto narrated=config;narrated.audio.microphone=true;narrated.clickHighlights=true;withMicrophone.clickHighlights=true;
   record::ControlBar on(withMicrophone,narrated);on.fitTo(QRect(0,0,1366,768));on.show();on.setMicrophoneLevel(0.55f);if(!shot(on,"72a-record-ready-microphone-on"))return 2;
   on.setState("recording");on.setRetained(8400000);on.setMicrophoneLevel(0.35f);if(!shot(on,"72b-record-recording-microphone"))return 2;
   on.setMicrophoneLost("The microphone was disconnected");on.setMicrophoneLevel(0);if(!shot(on,"72c-record-microphone-lost"))return 2;on.hide();
   auto none=bar;none.microphoneUnavailable="No microphone is connected.";
   record::ControlBar absent(none,narrated);absent.fitTo(QRect(0,0,1366,768));absent.show();if(!shot(absent,"72d-record-ready-no-microphone"))return 2;absent.hide();
  }
  // Pin each reference's hint phase: initial for entire-display/keyboard,
  // expired for the later drag. Rendering speed must not choose those pixels.
  RegionHintFade::setElapsedForTesting(0);
  auto resetHint=qScopeGuard([]{RegionHintFade::setElapsedForTesting();});
  const auto screen=QGuiApplication::primaryScreen()->geometry();
  CaptureFrame selectionFrame{"fixture",screen,screen,1,0,{}};
  RegionOverlay screenshot({selectionFrame},nullptr,"Uploads right away to Team Drive · Shared link");screenshot.start();
  for(auto* w:QApplication::topLevelWidgets())if(w->isVisible()&&w->objectName()=="putgd-region-overlay"){if(!shot(*w,"46-region-entire-display"))return 2;QTest::keyClick(w,Qt::Key_Right);if(!shot(*w,"44-region-keyboard"))return 2;RegionHintFade::setElapsedForTesting(regionHintHoldMs+regionHintFadeMs);QTest::mousePress(w,Qt::LeftButton,{},QPoint(w->width()/2-200,8));QTest::mouseMove(w,QPoint(w->width()/2+200,220));if(!shot(*w,"44a-region-badge-outside-selection"))return 2;break;}
  screenshot.cancel();
  // Delayed capture (#1363): the countdown pill, as every desktop's surface draws it.
  {CountdownPill countdown(5,[](bool){});countdown.setWindowFlags(Qt::FramelessWindowHint);countdown.show();if(!shot(countdown,"46a-capture-countdown"))return 2;}
  RegionHintFade::setElapsedForTesting(0);
  record::SelectionOverlay selector;selector.start();
  for(auto* w:QApplication::topLevelWidgets())if(w->isVisible()&&w->objectName()=="putgd-record-select"){if(!shot(*w,"47-record-entire-display"))return 2;QTest::keyClick(w,Qt::Key_Right);if(!shot(*w,"45-record-region-keyboard"))return 2;RegionHintFade::setElapsedForTesting(regionHintHoldMs+regionHintFadeMs);QTest::mousePress(w,Qt::LeftButton,{},QPoint(w->width()/2-200,8));QTest::mouseMove(w,QPoint(w->width()/2+200,220));if(!shot(*w,"45a-record-badge-outside-selection"))return 2;break;}
  selector.cancel();
 }
#endif
 if(!recordOnly&&!editorOnly&&catalogShard().enter("about",captures)){
  AboutWindow about(fixture.session.build(),&window);Ui::styleWindow(about);about.show();
  auto grabAbout=[&](const QString& name){app.processEvents();const auto image=steadyGrab(about);if(!image.save(catalogShard().path(output,name+".png"))||!native.step(about,name)||!writeInventory(output,name,about))return false;captures.append(QJsonObject{{"file",name+".png"},{"controls",name+".controls.json"},{"width",image.width()},{"height",image.height()}});return true;};
  if(!grabAbout("about"))return 2;auto* details=about.findChild<QToolButton*>("buildDetails");if(!details)return 2;details->click();if(!grabAbout("about-build-details"))return 2;about.findChild<QPushButton*>("copyBuildDetails")->click();if(!grabAbout("about-build-details-copied"))return 2;about.close();
  // #2179 Share as one page: the composer over fixed draft answers (composerStates, above).
  {
   const auto grabComposer=[&](const QString& name,const QJsonObject& answer,const std::function<void(PageComposer&)>& prepare={},const std::function<void(PageComposer&)>& shown={}){
    PageComposer composer(fixture.session);composer.setLive(false);composer.setScreenRoom(pagecatalog::screenRoom);composer.apply(answer);if(prepare)prepare(composer);composer.show();
    if(!waitUntil([&]{return !composer.previewsLoading();}))return false;putgd::test::settle(200);app.processEvents();
    if(shown){shown(composer);putgd::test::settle(200);app.processEvents();}
    const auto image=steadyGrab(composer);if(!image.save(catalogShard().path(output,name+".png"))||!native.step(composer,name)||!writeInventory(output,name,composer))return false;
    captures.append(QJsonObject{{"file",name+".png"},{"controls",name+".controls.json"},{"width",image.width()},{"height",image.height()}});composer.hide();return true;};
   if(!composerStates(grabComposer))return 2;
  }
 }
 // The custom frame under real input: the driver moves, maximizes, restores,
 // resizes and finally closes the main window.
 window.resize(1060,680);window.showNormal();if(!native.chrome(window,"90-chrome"))return 2;
 // Every main-window page at four window widths, at the default and at enlarged text: two more
 // runs of this catalog, each from a fresh window, so the images don't depend on the shard.
 if(QGuiApplication::platformName()=="offscreen"&&!recordOnly&&!editorOnly&&catalogShard().enter("widths",captures)){
  // The two scales have separate fixture and output directories. Only the
  // inventory overlaps them. Keep each window's state transitions in order.
  struct WidthRun {
   QString scale,folder;
   QString dir{};
   QProcess child{};
   QElapsedTimer started{};
  };
  WidthRun runs[]={{"1","widths"},{"1.5","widths-large-text"}};
  const auto startWidth=[&](WidthRun& run){
   auto& [scale,folder,dir,child,started]=run;
   auto environment=QProcessEnvironment::systemEnvironment();environment.insert("PUTGD_TEXT_SCALE",scale);environment.insert("PUTGD_CATALOG_WIDTHS_ONLY","1");environment.remove("PUTGD_CATALOG_PARTS");
   if(inventoryOnly())environment.insert("PUTGD_CATALOG_INVENTORY_CHILD",folder);
   if(const auto root=environment.value("PUTGD_CATALOG_DATA_DIR");!root.isEmpty())environment.insert("PUTGD_CATALOG_DATA_DIR",QDir(root).filePath(folder));
   child.setProcessEnvironment(environment);child.setProcessChannelMode(QProcess::ForwardedChannels);
   dir=catalogShard().path(output,folder);
   if(inventoryOnly())started.start();
   child.start(QCoreApplication::applicationFilePath(),{dir});
  };
  auto stopWidths=qScopeGuard([&]{
   // A failed child or unreadable ledger can leave its sibling running.
   if(!inventoryOnly())return;
   for(auto& run:runs)if(run.child.state()!=QProcess::NotRunning){
    run.child.kill();
    run.child.waitForFinished();
   }
  });
  if(inventoryOnly())for(auto& run:runs)startWidth(run);
  // Always append default text before large text, regardless of finish order.
  for(auto& run:runs){
   if(!inventoryOnly())startWidth(run);
   const auto& folder=run.folder;const auto& dir=run.dir;auto& child=run.child;
   // Time spent waiting for the first child counts against the second's limit.
   const auto remaining=inventoryOnly()?120000-run.started.elapsed():120000;
   if((child.state()!=QProcess::NotRunning&&(remaining<=0||!child.waitForFinished(int(remaining))))||child.error()==QProcess::FailedToStart||child.exitStatus()!=QProcess::NormalExit||child.exitCode()!=0){qCritical("The %s window-width render failed",qPrintable(folder));return 2;}
   QFile listed(QDir(dir).filePath("widths-captures.json"));if(!listed.open(QIODevice::ReadOnly))return 2;for(const auto& value:QJsonDocument::fromJson(listed.readAll()).array()){// Images only, as for large-text.
    auto capture=value.toObject();capture.remove("controls");capture["file"]=folder+"/"+capture["file"].toString();captures.append(capture);}
  }
 }
 // The command band at enlarged text: a second run of this catalog, since the
 // text scale is read once per process (Ui::textScale).
 if(QGuiApplication::platformName()=="offscreen"&&!recordOnly&&!editorOnly&&catalogShard().enter("large-text",captures)){
  // #2179: the page surfaces against #2259's overflow rule at this text size; the child below checks them enlarged.
  if(!pageSurfacesGate())return 2;
  auto environment=QProcessEnvironment::systemEnvironment();environment.insert("PUTGD_TEXT_SCALE","1.5");environment.insert("PUTGD_CATALOG_BAR_ONLY","1");environment.remove("PUTGD_CATALOG_PARTS");
  if(inventoryOnly())environment.insert("PUTGD_CATALOG_INVENTORY_CHILD","large-text");
  if(const auto root=environment.value("PUTGD_CATALOG_DATA_DIR");!root.isEmpty())environment.insert("PUTGD_CATALOG_DATA_DIR",QDir(root).filePath("large-text"));
  QProcess child;child.setProcessEnvironment(environment);child.setProcessChannelMode(QProcess::ForwardedChannels);const auto large=catalogShard().path(output,"large-text");child.start(QCoreApplication::applicationFilePath(),{large});
  if(!child.waitForFinished(180000)||child.exitStatus()!=QProcess::NormalExit||child.exitCode()!=0){qCritical("The enlarged-text command band render failed");return 2;}
  QFile listed(QDir(large).filePath("large-text-captures.json"));if(!listed.open(QIODevice::ReadOnly))return 2;for(const auto& value:QJsonDocument::fromJson(listed.readAll()).array()){// Images only: inventories are read from the catalog's own folder, and these repeat the default ones.
  auto capture=value.toObject();capture.remove("controls");capture["file"]="large-text/"+capture["file"].toString();captures.append(capture);}
 }
 QJsonObject document{{"kind","synthetic-ui-catalog"},{"build",sourceBuild()},{"qtVersion",QString::fromLatin1(qVersion())},{"desktopAcceptance",false},{"platform",QGuiApplication::platformName()},{"networkActions",0},{"credentialFixture","synthetic session only"},{"sourceReads",source.reads},{"captures",captures},{"skippedCaptures",skippedCaptures},
  // What this run covered, and every image it wrote (not all are captures),
  // so a partial render cannot pass for a complete one.
  {"scope",QJsonObject{{"review",
#ifdef PUTGD_CATALOG_REVIEW
   true
#else
   false
#endif
  },{"recordOnly",recordOnly},{"editorOnly",editorOnly},{"handshake",native.active()}}},
  {"images",QJsonArray::fromStringList(QDir(output).entryList({"*.png"},QDir::Files,QDir::Name))}};
 // A shard's manifest names its parts, so it never passes for a complete render.
 if(catalogShard().active()){catalogShard().describe(document,captures);auto scope=document["scope"].toObject();scope["parts"]=QJsonArray::fromStringList(catalogShard().kept());document["scope"]=scope;}
 if(inventoryOnly()){
  document["kind"]="synthetic-ui-inventory";
  if(catalogShard().failed()||!inventoryShard(output,document))return 2;
  const auto digest=inventoryDigest(output,document);if(digest.isEmpty())return 2;
  document["inventoryShardSha256"]=digest;
 }
 QSaveFile manifest(QDir(output).filePath("manifest.json"));if(!manifest.open(QIODevice::WriteOnly)||manifest.write(QJsonDocument(document).toJson(QJsonDocument::Indented))<=0||!manifest.commit())return 2;
 return source.reads==0&&!catalogShard().failed()?0:2;
}
