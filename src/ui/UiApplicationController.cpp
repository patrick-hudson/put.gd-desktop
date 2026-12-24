#include "UiApplicationController.h"
#include "core/Log.h"
#include "Theme.h"
#include <QSettings>
#include "ClosingFade.h"
#include "Dialog.h"
#include "FileDialog.h"
#include "SettingsWindow.h"
#include "HistoryWindow.h"
#include "MainWindow.h"
#include "AboutWindow.h"
#include "PageComposer.h"
#include "PopupBlank.h"
#include "ViewState.h"
#include "WindowActivation.h"
#include <QApplication>
#include <QJsonDocument>
#include <QJsonArray>
#include <QCloseEvent>
#include <QMessageBox>
#include <QPushButton>
#include <QWindow>
#include <QTimer>
#include <memory>
#include <utility>
#include "putgd/strings/core.h"
#include "putgd/strings/ui.h"
namespace putgd {
UiApplicationController::UiApplicationController(UiSession& session,UiControl& control,QJsonObject state,QObject* parent)
 :QObject(parent),session_(session),control_(control),saved_(std::move(state)),popupWatch_(std::make_unique<PopupBlank>(menuClosed_)) {
 captureDelay_.setSingleShot(true);captureDelay_.setTimerType(Qt::PreciseTimer);connect(&captureDelay_,&QTimer::timeout,this,&UiApplicationController::invokeAction);
 actionDelay_.setSingleShot(true);actionDelay_.setInterval(40);connect(&actionDelay_,&QTimer::timeout,this,&UiApplicationController::prepareAction);
 quitDelay_.setSingleShot(true);quitDelay_.setInterval(40);connect(&quitDelay_,&QTimer::timeout,this,&UiApplicationController::requestQuit);
 recordingDeadline_.setSingleShot(true);recordingDeadline_.setInterval(12000);
 connect(&recordingDeadline_,&QTimer::timeout,this,[this]{
  // A timeout is not evidence of suspension: discard capture and restore via
  // the ordered private pipe. The supervisor also restores if this pipe dies.
  control_.send("shortcutRecording",{{"active",false}});
  finishShortcutRecordingRequests({"shortcut_recording_timeout",putgd::strings::ui::ui_application_controller::hotkeys_could_not_be_paused(),{}});
 });
 // #60: the setting picks the scheme and "system" follows the desktop live;
 // CLI/MCP patches arrive through the same accepted revisions.
 // The view state reports the appearance, so every change reaches a checkpoint.
 connect(&appearance_,&Appearance::changed,this,[this]{dirtyCheckpoint_=true;checkpointDelay_.start();});
 followAppearance();
 connect(&session_,&UiSession::accepted,this,&UiApplicationController::followAppearance);
 connect(&session_,&UiSession::statusChanged,this,&UiApplicationController::followAppearance);
 session_.setShortcutRecordingHandler([this](bool active,std::function<void(Error)> reply){
  if(exiting_){reply({"ui_stopping",putgd::strings::ui::ui_application_controller::the_interface_is_closing(),{}});return;}
  const auto sequence=control_.send("shortcutRecording",{{"active",active}});
  if(sequence.isEmpty()){reply({"ui_unavailable",putgd::strings::ui::ui_application_controller::the_interface_connection_is_unavailable(),{}});return;}
  recordingRequests_.insert(sequence,{active,std::move(reply)});recordingDeadline_.start();
 });
 connect(&control_,&UiControl::failed,this,[this](Error error){finishShortcutRecordingRequests(error);});
 checkpointDelay_.setSingleShot(true);checkpointDelay_.setInterval(250);
 closeDeadline_.setSingleShot(true);closeDeadline_.setInterval(5000);
 connect(&checkpointDelay_,&QTimer::timeout,this,&UiApplicationController::checkpoint);
 connect(&closeDeadline_,&QTimer::timeout,this,[this]{
  // A local timeout cannot prove the resident has not accepted the old draft.
  // Keep editing disabled until the resident acknowledges cancellation.
  if(closeSequence_.isEmpty()){
   if(closing_){if(closing_==main_.get())mainClosedByUser_=false;closing_->setEnabled(true);closing_->show();openViews_.insert(closing_);}
   closing_.clear();notify({"ui_checkpoint_timeout",putgd::strings::ui::ui_application_controller::still_saving_window_state_your(),{}});return;
  }
  closeCancelSequence_=control_.send("closeCancel",{{"replyTo",closeSequence_}});
 });
 connect(&control_,&UiControl::frame,this,&UiApplicationController::receive);
}
UiApplicationController::~UiApplicationController(){
 exiting_=true;session_.setShortcutRecordingHandler({});finishShortcutRecordingRequests({"ui_stopping",putgd::strings::ui::ui_application_controller::the_interface_is_closing(),{}});actionDelay_.stop();captureDelay_.stop();checkpointDelay_.stop();closeDeadline_.stop();
 disconnect(&control_,nullptr,this,nullptr);
 // QWidget destruction emits hide events. Remove filters and callbacks before
 // state/timer members are destroyed, then let the view owners release widgets.
 for(auto* window:QList<QWidget*>{main_.get(),about_.get(),page_.get()})
  if(window){window->removeEventFilter(this);disconnect(window,nullptr,this,nullptr);}
}
PageComposer* UiApplicationController::composer(){
 if(page_)return page_.get();
 page_=std::make_unique<PageComposer>(session_);page_->installEventFilter(this);
 connect(page_.get(),&PageComposer::historyRequested,this,[this]{if(auto* window=view("history")){openViews_.insert(window);window->show();window->raise();window->activateWindow();}});
 // Council 2026-12-02: the composer's Add images… opens the picker; files dropped on it go in as the picker's do.
 connect(page_.get(),&PageComposer::addImagesRequested,this,&UiApplicationController::chooseAlbumImages);
 connect(page_.get(),&PageComposer::imagesDropped,this,&UiApplicationController::addAlbumImages);
 // Open Destinations: that destination's Encrypted links card, focused on what the reason needs; with no
 // destination that can show a page, the Destinations tab.
 connect(page_.get(),&PageComposer::destinationsRequested,this,[this](const QString& profileId,const QString& focus){
  auto* window=view("destinations");if(!window)return;
  if(!profileId.isEmpty()){main_->showDestination(profileId);main_->settings()->showEncryptedLinks(profileId,focus=="passphrase"?focus:QString());}
  openViews_.insert(window);
  if(window==main_.get())mainClosedByUser_=false;window->show();window->raise();window->activateWindow();
 });
 return page_.get();
}
void UiApplicationController::chooseAlbumImages(){
 if(exiting_||quitting_||closing_)return;
 // The picker needs put.gd's window to exist; view() makes it (hidden) and comes back here.
 if(!main_){view("albumImages");return;}
 main_->chooseAlbumImages(page_&&page_->isVisible()?static_cast<QWidget*>(page_.get()):nullptr);
}
void UiApplicationController::uploadFiles(const QStringList& paths,bool encrypt){
 if(exiting_||quitting_||closing_||paths.isEmpty())return;
 // A person chose these files, so a sensitive text finding asks them (#1804).
 QJsonObject params{{"paths",QJsonArray::fromStringList(paths)},{"sensitiveText","prompt"}};if(encrypt)params["encrypt"]=QJsonObject{{"enabled",true}};
 session_.request("upload.files",params,this,[this](Error error,QJsonObject){if(error&&!exiting_)uploadRefused(error);});
}
void UiApplicationController::requestUploadFiles(bool encrypt){
 if(exiting_||quitting_||closing_||uploadFilesWaiting_)return;
 // Sol L3: as prepareAction, a pending settings autosave is waited for, and one that can't be saved refuses Upload files….
 if(main_&&main_->existingSettings()&&!main_->existingSettings()->flushAutosave()){
  uploadFilesWaiting_=true;QTimer::singleShot(actionDelay_.interval(),this,[this,encrypt]{uploadFilesWaiting_=false;requestUploadFiles(encrypt);});return;}
 if(main_&&main_->existingSettings())if(const auto error=main_->existingSettings()->actionSaveError();error){notify(error);return;}
 QJsonObject params{{"view","uploadFiles"}};if(encrypt)params["encrypt"]=true;
 session_.request("ui.show",params,this,[this](Error error,QJsonObject){if(error&&!exiting_&&error.code!="encrypt_check_required")uploadRefused(error);});
}
void UiApplicationController::showOtherUploads(const QString& profileId){
 if(!main_)return;
 bool saved=false;for(const auto& value:session_.document()["profiles"].toArray())saved|=!profileId.isEmpty()&&value.toObject()["id"].toString()==profileId;
 if(!saved){main_->navigate("destinations");return;}
 main_->showDestination(profileId);main_->settings()->showOtherUploads(profileId);
}
QMessageBox* UiApplicationController::showUploadRefused(QWidget* parent,const QString& message,const QString& profileId){
 // Not an error (image-only council 2026-12-08): the neutral dialog, with "Choose what happens" where Other uploads can fix it.
 auto* box=Ui::notice(parent,putgd::strings::core::window::title(putgd::strings::ui::ui_application_controller::upload_didnt_start_topic()),message,Ui::DialogTone::Neutral);
 box->setObjectName("uploadRefusedNotice");box->setWindowModality(Qt::NonModal);
 if(!profileId.isEmpty()){
  auto* choose=box->addButton(putgd::strings::ui::ui_application_controller::choose_what_happens(),QMessageBox::AcceptRole);choose->setObjectName("uploadRefusedChoose");
  // Never uploads or replays anything: it opens the setting.
  connect(choose,&QPushButton::clicked,this,[this,profileId]{if(auto* window=view("destinations")){openViews_.insert(window);window->show();window->raise();window->activateWindow();}showOtherUploads(profileId);});
  box->setDefaultButton(choose);
 }
 box->show();return box;
}
void UiApplicationController::uploadRefused(const Error& error){
 // A destination rule's refusal is not an error: the neutral dialog instead of "Error — put.gd".
 if(isRuleRefusal(error)){
  QWidget* parent=QApplication::activeWindow();if(!parent)parent=main_.get();
  showUploadRefused(parent,error.message,otherUploadsFixes(error.details)?error.details.value("profileId").toString():QString());
  return;
 }
 // #2118/#2119: the destination's Encrypted links card says why and offers Test upload and link; nothing uploaded.
 if(error.code=="encrypt_check_required"){const auto id=error.details.value("profileId").toString();if(auto* window=id.isEmpty()?nullptr:view("encryptedLinks:"+id)){openViews_.insert(window);window->show();window->raise();window->activateWindow();return;}}
 notify(error);
}
void UiApplicationController::showComposer(){auto* page=composer();openViews_.insert(page);page->show();page->raise();page->activateWindow();}
// Council 2026-12-02: images from this computer go into the unfinished album; the composer opens or is raised at once
// and says what is happening.
void UiApplicationController::addAlbumImages(const QStringList& paths){
 if(paths.isEmpty()||exiting_||quitting_)return;
 composer()->addImages(paths);showComposer();
 // After the picker or a drop the desktop may give focus back to put.gd's window (the picker's parent) only after this,
 // or refuse an activation that comes without input of its own (KWin), leaving the composer behind History. One that
 // isn't active shortly after is mapped again on Wayland, which desktops focus, as the editor's prompt does on labwc.
 whenActivated(page_.get(),400,[page=QPointer<QWidget>(page_.get())](bool active){
  if(active||!page||!page->isVisible()||!QGuiApplication::platformName().startsWith(QLatin1String("wayland")))return;
  const QPointer<QWidget> focused=page->focusWidget();page->hide();page->show();page->raise();page->activateWindow();if(focused)focused->setFocus(Qt::ActiveWindowFocusReason);});
}
QWidget* UiApplicationController::view(const QString& name){
 if(name.startsWith("historyCancelAll:")||name=="historyFailed"||name.startsWith("actionRecovery:")||name.startsWith("errors:")||name.startsWith("encryptedLinks:")||name.startsWith("otherUploads:")||name.startsWith("uploadRefused:")||QStringList{"settings","updates","history","activity","destinations","editFile","captureSettings","errors","uploadFiles","uploadFiles:encrypted","albumImages"}.contains(name)){
  if(!main_){
   main_=std::make_unique<MainWindow>(session_);
   connect(main_.get(),&MainWindow::settingsCreated,this,[this](SettingsWindow* settings){
    connect(settings,&SettingsWindow::appearancePreview,this,[this](const QString& theme){themePreview_=theme;followAppearance();});
    if(saved_.contains("settings")&&!settings->restoreViewState(saved_["settings"].toObject()))notify({"ui_state_invalid",putgd::strings::ui::ui_application_controller::couldnt_restore_your_saved_settings(),{}});
   });
   // Pending drafts and destination setup keep their existing eager lifecycle.
   // Clean retained settings can wait until navigation or an agent command;
   // restoreViewState reconciles them with the latest resident configuration.
   const auto settingsState=saved_.value("settings").toObject();
   bool active=settingsState["dirty"].toBool()||settingsState["conflict"].toBool()||settingsState["autosaveBlocked"].toBool()||!settingsState["setupJobs"].toArray().isEmpty()||!settingsState["provisionalProfile"].toObject().isEmpty();
   for(const auto& editor:settingsState["profileEditors"].toArray())active|=editor.toObject()["providers"].toObject().size()>1;
   if(active)main_->settings();
   {
    // Only the layout survives a resident restart. Searches, item IDs and
    // selection belong exclusively to the live session checkpoint.
    auto* layout=new QSettings(logging::stateRoot()+"/history.ini",QSettings::IniFormat,main_.get());
    auto* history=main_->history();
    if(!saved_.contains("history")){
     const auto mode=layout->value("view").toString();
     if(mode=="gallery"||mode=="filmstrip")history->chooseView(mode);
     history->startWithDetails(layout->value("details",true).toBool());
    }
    connect(history,&HistoryWindow::viewChosen,layout,[layout](const QString& mode){layout->setValue("view",mode);});
    connect(history,&HistoryWindow::detailsChosen,layout,[layout](bool wanted){layout->setValue("details",wanted);});
   }
   if(saved_.contains("history")&&!main_->history()->restoreViewState(saved_["history"].toObject()))notify({"ui_state_invalid",putgd::strings::ui::ui_application_controller::couldnt_restore_your_saved_history(),{}});
   if(saved_.contains("main"))main_->restoreViewState(saved_["main"].toObject(),name=="editFile");
   main_->installEventFilter(this);connect(main_.get(),&MainWindow::viewStateChanged,this,[this]{dirtyCheckpoint_=true;checkpointDelay_.start();});
   // A Wayland window may never report a move: checkpoint once it exists, so
   // ui.viewState carries the appearance in use (#60).
   dirtyCheckpoint_=true;checkpointDelay_.start();
   connect(main_.get(),&MainWindow::quitRequested,this,&UiApplicationController::requestQuit);
   connect(main_.get(),&MainWindow::actionRequested,this,[this](const QString& action){requestAction(action);});
   connect(main_.get(),&MainWindow::editRequested,this,&UiApplicationController::requestEdit);
   // Council 2026-12-02: Capture region (encrypted), Upload files…, Make an album from images… and dropped images.
   connect(main_.get(),&MainWindow::encryptedActionRequested,this,[this](const QString& action){requestAction(action,{{"encrypt",true}});});
   // The resident decides what Upload files… opens (OperationService::uploadFilesView), as for the tray and agents;
   // a check that must pass first has opened its card already.
   connect(main_.get(),&MainWindow::uploadFilesRequested,this,&UiApplicationController::requestUploadFiles);
   connect(main_.get(),&MainWindow::filesChosenForUpload,this,&UiApplicationController::uploadFiles);
   connect(main_.get(),&MainWindow::albumImagesRequested,this,&UiApplicationController::chooseAlbumImages);
   connect(main_.get(),&MainWindow::albumImagesChosen,this,&UiApplicationController::addAlbumImages);
   connect(main_.get(),&MainWindow::aboutRequested,this,[this]{if(auto* about=view("about")){openViews_.insert(about);about->show();about->raise();about->activateWindow();}});
   // #2179: History's Share as one page / Add to page draft, Page draft (N), Edit page and Edit as new page.
   // #2288: the composer takes the added rows before it shows, so it opens at their size.
   connect(main_.get(),&MainWindow::pageDraftAdded,this,[this](const QJsonObject& answer){composer()->showAdded(answer);showComposer();});
   connect(main_.get(),&MainWindow::pageDraftRequested,this,[this]{showComposer();});
   // #2288: a closed composer shows once the page's rows are in the draft, so it opens at their size, and within 300 ms
   // whatever the answer (a press answers within 400 ms). An open one is raised at once.
   connect(main_.get(),&MainWindow::pageEditRequested,this,[this](const QString& id){
    auto* page=composer();if(page->isVisible()){showComposer();page->editPage(id);return;}
    // Never while the interface is closing (Sol S4). While a screen capture has the windows hidden, the composer waits
    // with them: a capture that doesn't go ahead shows it as it shows them (cubic). Before they are hidden, and for
    // actions that hide nothing, it shows at once; a capture that hides windows later hides it too (Sol S7).
    const auto show=[this,shown=std::make_shared<bool>(false)]{if(std::exchange(*shown,true)||exiting_||quitting_||closing_)return;
     if(!actionWindows_.isEmpty()){if(!actionWindows_.contains(page_.get()))actionWindows_.append(page_.get());return;}showComposer();};
    QTimer::singleShot(300,this,show);page->editPage(id,[show](Error){show();});
   });
  }
  // The tray's "Edit image > From a file" shows the main window, then its picker.
  if(name=="editFile"){QTimer::singleShot(0,main_.get(),[main=QPointer<MainWindow>(main_.get())]{if(main)main->chooseImageToEdit();});return main_.get();}
  // Council 2026-12-02: Upload files… (the resident checked its route first) and Make an album from images…, as editFile.
  if(name.startsWith("uploadFiles")){uploadPickerPending_=true;QTimer::singleShot(0,main_.get(),[this,main=QPointer<MainWindow>(main_.get()),encrypt=name.endsWith(":encrypted")]{uploadPickerPending_=false;if(main)main->chooseFilesToUpload(encrypt);});return main_.get();}
  if(name=="albumImages"){albumPickerPending_=true;QTimer::singleShot(0,this,[this]{albumPickerPending_=false;chooseAlbumImages();});return main_.get();}
  // Scrolled once the window is shown and laid out, as editFile opens its picker.
  if(name=="captureSettings"){main_->navigate("settings");QTimer::singleShot(0,main_.get(),[main=QPointer<MainWindow>(main_.get())]{if(main)main->showCaptureSettings();});return main_.get();}
  if(name=="updates"){main_->navigate("settings");QTimer::singleShot(0,main_.get(),[main=QPointer<MainWindow>(main_.get())]{if(main)main->settings()->showUpdates();});return main_.get();}
  // #2118: "encryptedLinks:<profile id>" opens that destination at its Encrypted links card and its Test.
  // A destination that isn't there (removed meanwhile) refuses the activation rather than show another.
  if(name.startsWith("encryptedLinks:")){const auto id=name.mid(15);main_->showDestination(id);if(!main_->settings()->showEncryptedLinks(id))return nullptr;return main_.get();}
  // "Choose what happens" (image-only council 2026-12-08): "otherUploads:<profile id>" opens that destination with its
  // Other uploads "Go to" box focused; a destination removed meanwhile opens Destinations.
  if(name.startsWith("otherUploads:")){showOtherUploads(name.mid(13));return main_.get();}
  // A destination rule's refusal no notification server could show: the non-error dialog, over the main window.
  if(name.startsWith("uploadRefused:")){const auto data=QJsonDocument::fromJson(name.mid(14).toUtf8()).object();QTimer::singleShot(0,this,[this,data]{if(main_)showUploadRefused(main_.get(),data["message"].toString(),data["profileId"].toString());});return main_.get();}
  if(name=="historyFailed"){main_->navigate("history");main_->history()->showFailedUploads();return main_.get();}
  // Settings → Error log (#1753); "errors:<target JSON>" opens it on one entry.
  if(name=="errors"||name.startsWith("errors:")){const auto target=name=="errors"?QJsonObject{}:QJsonDocument::fromJson(name.mid(7).toUtf8()).object();main_->navigate("settings");QTimer::singleShot(0,main_.get(),[main=QPointer<MainWindow>(main_.get()),target]{if(main)main->showErrorLog(target);});return main_.get();}
  if(name.startsWith("historyCancelAll:")){QStringList ids;for(const auto& id:QJsonDocument::fromJson(name.mid(17).toUtf8()).array())if(id.isString())ids<<id.toString();main_->navigate("history");QTimer::singleShot(0,main_.get(),[main=QPointer<MainWindow>(main_.get()),ids]{if(main)main->history()->confirmUploads(ids);});return main_.get();}
  if(name.startsWith("actionRecovery:")){const auto data=QJsonDocument::fromJson(name.mid(15).toUtf8()).object();main_->showActionFailure(data["action"].toString(),{data["code"].toString(),data["message"].toString(),{}});return main_.get();}
  main_->navigate(name);return main_.get();
 }
 // #2179: the page composer. "page:edit:<history id>" only opens it: ui.page editPage, sent right after, loads the
 // page (with asNew), so the page isn't loaded twice. "page:returned" says the draft came back from a page that
 // didn't share.
 if(name=="page"||name=="page:returned"||name.startsWith("page:edit:")){
  auto* page=composer();if(name=="page:returned")page->showReturned();else page->load();return page;
 }
 if(name=="about"){
  if(!about_){about_=std::make_unique<AboutWindow>(session_.build());about_->installEventFilter(this);}
  return about_.get();
 }
 return nullptr;
}
void UiApplicationController::followAppearance(){
 const auto accepted=session_.document()["preferences"].toObject()["appearance"].toObject()["theme"].toString("system");
 // Settings ends the preview once its save settles: accepted, refused or discarded.
 appearance_.setPreference(themePreview_.isEmpty()?accepted:themePreview_);
}
QJsonObject UiApplicationController::snapshot()const{
 auto state=saved_;state["schemaVersion"]=1;state["appearance"]=appearance_.state();
 if(main_){
  if(auto* settings=main_->existingSettings())state["settings"]=settings->saveViewState();
  else if(state.contains("settings")){
   // Keep the recoverable clean draft, but no longer claim its old widget
   // projection describes Settings that have not been constructed this time.
   auto retained=state["settings"].toObject();retained.remove("captureRouting");state["settings"]=retained;
  }
  state["history"]=main_->history()->saveViewState();state["main"]=main_->saveViewState();
 }
 return state;
}
void UiApplicationController::checkpoint(){
 if(exiting_||closing_)return;
 if(!checkpointSequence_.isEmpty()){dirtyCheckpoint_=true;return;}
 const auto state=snapshot();
 // Reject unclassified data locally before it can cross the private pipe.
 if(validateUiState(state))return;
 dirtyCheckpoint_=false;
 checkpointSequence_=control_.send("checkpoint",{{"state",state}});
}
void UiApplicationController::notify(const Error& error){
 QWidget* parent=closing_?closing_.data():QApplication::activeWindow();
 if(!parent)parent=main_?static_cast<QWidget*>(main_.get()):about_.get();
 errorNotice(parent,error)->show();
}
QMessageBox* UiApplicationController::errorNotice(QWidget* parent,const Error& error){
 auto* notice=Ui::notice(parent,putgd::strings::core::window::title(putgd::strings::ui::ui_application_controller::error_topic()),error.message,Ui::DialogTone::Error);
 notice->setObjectName("errorNotice");notice->setWindowModality(Qt::NonModal);return notice;
}
void UiApplicationController::allowClose(){
 exiting_=true;actionDelay_.stop();captureDelay_.stop();pendingAction_.clear();checkpointDelay_.stop();closeDeadline_.stop();
 if(main_&&main_->existingSettings())main_->existingSettings()->clearCredentialInputs();
 if(main_)main_->history()->releasePreview();
 emit exitRequested();
}
void UiApplicationController::finishShortcutRecordingRequests(Error error){
 recordingDeadline_.stop();auto requests=std::exchange(recordingRequests_,{});
 for(auto& request:requests)if(request.reply)request.reply(error);
}
void UiApplicationController::receive(const QString& type,const QString& sequence,const QJsonObject& payload){
 if(exiting_)return;
 if(type=="shutdown"){allowClose();return;}
 if(type=="shortcutRecordingChanged"){
  auto it=recordingRequests_.find(payload["replyTo"].toString());if(it==recordingRequests_.end())return;
  const auto request=std::move(it.value());recordingRequests_.erase(it);if(recordingRequests_.isEmpty())recordingDeadline_.stop();
  const auto value=payload["error"].toObject();Error error{value["code"].toString(),value["message"].toString(),value["details"].toObject()};
  if(!error&&payload["active"]!=request.active)error={"ui_protocol",putgd::strings::ui::ui_application_controller::unexpected_reply_pausing_restoring_hotkeys(),{}};
  if(request.reply)request.reply(error);
  return;
 }
 if(type=="activate"){
  const auto name=payload["view"].toString();
  // Sol L4: Upload files… and Make an album from images… open their picker; while it is already open the activation is
  // refused, never acknowledged for a picker that won't open (or one opened for the other kind of upload).
  if(main_&&!closing_&&pendingAction_.isEmpty()&&((name.startsWith("uploadFiles")&&(uploadPickerPending_||main_->uploadFilesDialog().isOpen()))||(name=="albumImages"&&(albumPickerPending_||main_->albumImagesDialog().isOpen())))){
   control_.send("activationFailed",{{"replyTo",sequence},{"view",name},{"error",QJsonObject{{"code","file_dialog_open"},{"message",putgd::strings::ui::ui_application_controller::a_file_chooser_is_already()}}}});return;}
  auto* window=closing_||!pendingAction_.isEmpty()?nullptr:view(name);
  if(!window){control_.send("activationFailed",{{"replyTo",sequence},{"view",name}});return;}
  openViews_.insert(window);
  if(window==main_.get())mainClosedByUser_=false;
  // A tray click's xdg-activation token lets Wayland bring the window forward (#657).
  putgd::activateWindow(window,payload["activationToken"].toString());
  control_.send("shown",{{"replyTo",sequence},{"view",name}});return;
 }
 if(type=="command"){
  // Agent control of an open view; unknown commands are refused, not ignored.
  const auto name=payload["command"].toString();const auto params=payload["params"].toObject();
  auto answer=[guard=QPointer<UiApplicationController>(this),sequence](Error error,QJsonObject result){if(guard&&!guard->exiting_)guard->control_.send("commandResult",{{"replyTo",sequence},{"error",error.toJson()},{"result",result}});};
  Error error;QJsonObject result;
  if(payload["version"]!=1)error={"ui_command_unsupported",putgd::strings::ui::ui_application_controller::window_does_not_support_that(),{{"version",payload["version"]}}};
  else if(name=="handoverCheck"){
   // Live check before AppImage handover (#2976): refuses handover when the UI
   // holds unsaved edits, typed credentials, an open dialog or a pending action.
   QString busyPart;
   if(exiting_||quitting_||closing_||!pendingAction_.isEmpty()||actionDispatching_||uploadFilesWaiting_||!recordingRequests_.isEmpty())
    busyPart=QStringLiteral("ui_action");
   else if(uploadPickerPending_||albumPickerPending_||QApplication::activeModalWidget()||QGuiApplication::modalWindow())
    busyPart=QStringLiteral("open_dialog");
   if(busyPart.isEmpty()){
    for(auto* widget:QApplication::topLevelWidgets())
     if(auto* dialog=qobject_cast<QDialog*>(widget);dialog&&dialog!=about_.get()&&dialog->isVisible()){busyPart=QStringLiteral("open_dialog");break;}
   }
   if(busyPart.isEmpty()){
    for(auto* root:QList<QWidget*>{main_.get(),about_.get(),page_.get()}){
     if(!root)continue;
     for(auto* chooser:root->findChildren<FileDialog*>())if(chooser->isOpen()){busyPart=QStringLiteral("open_dialog");break;}
     if(!busyPart.isEmpty())break;
    }
   }
   if(busyPart.isEmpty()){
    if(main_&&main_->existingSettings()){
     if(main_->existingSettings()->hasUnsavedEdits())busyPart=QStringLiteral("unsaved_settings");
    }else{
     const auto settingsState=saved_.value("settings").toObject();
     bool unsaved=settingsState["dirty"].toBool()||settingsState["conflict"].toBool()||settingsState["autosaveBlocked"].toBool()||!settingsState["provisionalProfile"].toObject().isEmpty();
     for(const auto& editor:settingsState["profileEditors"].toArray())unsaved|=editor.toObject()["providers"].toObject().size()>1;
     if(unsaved)busyPart=QStringLiteral("unsaved_settings");
    }
   }
   if(busyPart.isEmpty()&&page_&&page_->hasUnsavedEdits())busyPart=QStringLiteral("unsaved_album");
   QJsonObject out{{"busy",!busyPart.isEmpty()}};
   if(!busyPart.isEmpty())out["part"]=busyPart;
   answer({},out);return;
  }
  else if(!QStringList{"moveDestination","diagnostics","historySaveDiagnostics","history","historyQr","fileDialog","customUploader","r2Destination","davDestination","sftpDestination","gcsDestination","gdriveDestination","dropboxDestination","catboxDestination","protonDestination","errorLog","encryptedLinks","settingsPage","hotkeys","page","uguuDestination","imgurDestination"}.contains(name))error={"ui_command_unknown",putgd::strings::ui::ui_application_controller::unsupported_window_command(),{}};
  // #2179: ui.page drives the composer; the resident opens it first for open and editPage.
  else if(name=="page"){
   if(closing_||!page_||!page_->isVisible()){answer({"ui_view_closed",putgd::strings::ui::ui_application_controller::open_the_album_before_driving(),{}},{});return;}
   page_->command(params,answer);return;
  }
  // Make an album from images… also opens from the composer, with put.gd's window closed.
  else if(name=="fileDialog"&&params["dialog"]=="albumImages"&&!closing_&&((main_&&main_->isVisible())||(page_&&page_->isVisible()))){
   const auto action=params["action"].toString();
   // No picker has opened while put.gd's window was never made; open makes it (hidden) and opens the picker next.
   if(!main_){if(action=="open")chooseAlbumImages();answer({},{{"dialog","albumImages"},{"open",action=="open"},{"mode","openMany"},{"last",QJsonValue::Null}});return;}
   auto& chooser=main_->albumImagesDialog();
   if(action=="open"&&chooser.isOpen()){answer({"file_dialog_open",putgd::strings::ui::ui_application_controller::make_an_album_from_images(),{}},chooser.state());return;}
   if(action=="open")chooseAlbumImages();else if(action=="cancel")chooser.cancel();
   auto state=chooser.state();state["dialog"]="albumImages";answer({},state);return;
  }
  else if(!main_||!main_->isVisible()||closing_)error={"ui_view_closed",name=="historySaveDiagnostics"||name=="history"||name=="historyQr"?putgd::strings::ui::ui_application_controller::open_history_before_driving_it():putgd::strings::ui::ui_application_controller::open_put_gds_window_before(),{}};
  // #259: the open, save and folder choosers, as their buttons open them.
  else if(name=="fileDialog"){
   const auto dialog=params["dialog"].toString(),action=params["action"].toString();
   auto withDialog=[answer,dialog](Error e,QJsonObject r){if(!e)r["dialog"]=dialog;answer(e,r);};
   if(dialog=="editImage"){
    auto& chooser=main_->editImageDialog();
    if(action=="open"&&chooser.isOpen()){withDialog({"file_dialog_open",putgd::strings::ui::ui_application_controller::edit_an_image_file_is(),{}},{});return;}
    if(action=="open")main_->chooseImageToEdit();else if(action=="cancel")chooser.cancel();
    withDialog({},chooser.state());return;
   }
   // Council 2026-12-02: Upload files…; ui.show uploadFiles encrypt opens the encrypted one after its check.
   if(dialog=="uploadFiles"){
    auto& chooser=main_->uploadFilesDialog();
    if(action=="open"&&chooser.isOpen()){withDialog({"file_dialog_open",putgd::strings::ui::ui_application_controller::upload_files_is_already_open(),{}},chooser.state());return;}
    if(action=="open")main_->chooseFilesToUpload(false);else if(action=="cancel")chooser.cancel();
    auto state=chooser.state();state["encrypt"]=main_->uploadFilesEncrypted();withDialog({},state);return;
   }
   if(dialog=="historySaveAs"){main_->history()->saveAsDialogCommand(action,params["id"].toString(),withDialog);return;}
   if(action=="open"&&dialog=="outputFolder")main_->navigate("settings");
   main_->settings()->fileDialogCommand(dialog,action,params["field"].toString(),withDialog);return;
  }
  // These finish asynchronously (a session request) and answer through `answer`.
  else if(name=="diagnostics"){main_->settings()->diagnosticsCommand(params,answer);return;}
  else if(name=="historySaveDiagnostics"){main_->history()->saveDiagnosticsFor(params["id"].toString(),answer);return;}
  else if(name=="history"){main_->history()->command(params,answer);return;}
  // #1753: Settings → Error log, its rows, filters, next steps and Clear.
  else if(name=="errorLog"){if(params["action"]!="inspect")main_->navigate("settings");main_->settings()->errorLogCommand(params,answer);return;}
  // #2151: a Settings page by key, shown or read as a user sees it; inspect changes nothing on screen.
  else if(name=="settingsPage"){if(params["action"]=="show")main_->navigate("settings");main_->settings()->settingsPageCommand(params,answer);return;}
  // Settings → Hotkeys: inspect rows and page state, or set, clear, restore or check hotkeys through the page's path.
  else if(name=="hotkeys"){main_->settings()->hotkeysCommand(params,answer);return;}
  // #1428: history.qr show, after the resident refreshed the link.
  else if(name=="historyQr"){main_->history()->showQrCode(params,answer);return;}
  // #1361: the Custom uploader form in Destinations; its secret values never leave the window.
  else if(name=="customUploader"){main_->navigate("destinations");main_->settings()->uploaderCommand(params,answer);return;}
  // #1678: the Cloudflare R2 form in Destinations and Move to Cloudflare R2; it carries no credentials.
  // It acts on Destinations as shown, never opening it: inspect changes nothing on screen.
  else if(name=="r2Destination"){main_->settings()->r2Command(params,answer);return;}
  else if(name=="davDestination"){main_->settings()->davCommand(params,answer);return;}
  // #1871: the SFTP form in Destinations; it carries no credentials.
  else if(name=="sftpDestination"){main_->settings()->sftpCommand(params,answer);return;}
  // #2339: the Google Cloud Storage form in Destinations; it carries no credentials.
  else if(name=="gcsDestination"){main_->settings()->gcsCommand(params,answer);return;}
  // #2346: the Google Drive form in Destinations; it carries no credentials.
  else if(name=="gdriveDestination"){main_->settings()->gdriveCommand(params,answer);return;}
  // #2359: the Dropbox form in Destinations; it carries no credentials.
  else if(name=="dropboxDestination"){main_->settings()->dropboxCommand(params,answer);return;}
  // The Uguu form in Destinations; Uguu takes no credentials.
  else if(name=="uguuDestination"){main_->settings()->uguuCommand(params,answer);return;}
  // The Catbox and Litterbox form in Destinations; it carries no userhash.
  else if(name=="catboxDestination"){main_->settings()->catboxCommand(params,answer);return;}
  // The Imgur form and any destination's "Other uploads go to"; Imgur takes no credentials.
  else if(name=="imgurDestination"){main_->settings()->imgurCommand(params,answer);return;}
  // #2149: the Proton page and what its helper is loading; inspect only.
  else if(name=="protonDestination"){main_->settings()->protonCommand(params,answer);return;}
  // #2079: the Encrypted links card of the destination shown; a passphrase is typed in the window only.
  else if(name=="encryptedLinks"){main_->settings()->encryptedLinksCommand(params,answer);return;}
  else error=main_->settings()->moveSelectedDestination(params["direction"].toString()=="up"?-1:1,params["profileId"].toString(),result);
  answer(error,result);return;
 }
 if(type=="invalidated"){
  QPointer<UiApplicationController> guard(this);
  session_.refreshSnapshot([guard,sequence](Error){if(guard&&!guard->exiting_)guard->control_.send("observed",{{"replyTo",sequence}});});return;
 }
 if(type=="checkpointAccepted"||type=="checkpointRejected"){
  if(payload["replyTo"]!=checkpointSequence_)return;
  checkpointSequence_.clear();
  if(closing_&&closeSequence_.isEmpty()){submitClose();return;}
  if(type=="checkpointRejected")dirtyCheckpoint_=true;
  else if(dirtyCheckpoint_)checkpointDelay_.start();
  return;
 }
 if(type=="closeCancelled"){
  if(closeCancelSequence_.isEmpty()||payload["replyTo"]!=closeCancelSequence_)return;
  closeSequence_.clear();closeCancelSequence_.clear();closeDeadline_.stop();
  if(closing_){if(closing_==main_.get())mainClosedByUser_=false;closing_->setEnabled(true);closing_->show();openViews_.insert(closing_);}
  closing_.clear();notify({"ui_close_cancelled",putgd::strings::ui::ui_application_controller::closing_took_too_your_draft(),{}});return;
 }
 if(type=="closeAccepted"||type=="closeRejected"){
  if(closeSequence_.isEmpty()||payload["replyTo"]!=closeSequence_)return;
  if(!closeCancelSequence_.isEmpty())return; // Cancellation wins locally; wait for its acknowledgement.
  closeDeadline_.stop();const auto request=closeSequence_;closeSequence_.clear();
  if(type=="closeAccepted"){
   exiting_=true;control_.send("closeConfirmed",{{"replyTo",request}});allowClose();return;
  }
  if(closing_){if(closing_==main_.get())mainClosedByUser_=false;closing_->setEnabled(true);closing_->show();openViews_.insert(closing_);}
  closing_.clear();
  const auto error=payload["error"].toObject();
  notify({error["code"].toString(),error["message"].toString(putgd::strings::ui::ui_application_controller::couldnt_save_your_draft_keep()),{}});
 }
}
bool UiApplicationController::eventFilter(QObject* object,QEvent* event){
 auto* window=qobject_cast<QWidget*>(object);
 if(!window||exiting_)return QObject::eventFilter(object,event);
 if(event->type()==QEvent::Show&&!event->spontaneous()&&window->isWindow()&&window->windowOpacity()<1)window->setWindowOpacity(1);
 if(event->type()==QEvent::Move||event->type()==QEvent::Resize||event->type()==QEvent::WindowStateChange){dirtyCheckpoint_=true;checkpointDelay_.start();}
 if(event->type()==QEvent::Hide&&window==about_.get()&&!event->spontaneous()&&openViews_.remove(window)){
  // QDialog::accept/reject hides directly, bypassing QCloseEvent. Defer until
  // that dispatch unwinds before attempting the same final-close handshake.
  QTimer::singleShot(0,this,[this,window]{if(exiting_||closing_)return;if(openViews_.isEmpty())requestClose(window);else checkpointDelay_.start();});
 }
 if(event->type()!=QEvent::Close)return QObject::eventFilter(object,event);
 auto* close=static_cast<QCloseEvent*>(event);
 if(window==main_.get()&&!actionDispatching_&&!pendingAction_.isEmpty())clearPendingAction(true);
 if(closing_){close->ignore();return true;}
 if(window==main_.get()&&main_->existingSettings()&&!main_->existingSettings()->flushAutosave()){close->ignore();QTimer::singleShot(40,this,[guard=QPointer<QWidget>(window)]{if(guard)guard->close();});return true;}
 // Native dialogs and transient children must finish before their owning view.
 if(QApplication::activeModalWidget()||QGuiApplication::modalWindow()){close->ignore();return true;}
 for(auto* child:window->findChildren<QWidget*>())if(child->isWindow()&&child->isVisible()){close->ignore();return true;}
 if(auto* native=window->windowHandle())for(auto* child:QGuiApplication::allWindows())
  if(child->isVisible())for(auto* parent=child->transientParent();parent;parent=parent->transientParent())
   if(parent==native){close->ignore();return true;}
 if(window==main_.get()){if(!closingForAction_)mainClosedByUser_=true;if(auto* settings=main_->existingSettings())settings->clearCredentialInputs();main_->history()->releasePreview();}
 if(openViews_.size()>(openViews_.contains(window)?1:0)){
  openViews_.remove(window);dirtyCheckpoint_=true;checkpointDelay_.start();return QObject::eventFilter(object,event);
 }
 close->ignore();requestClose(window);return true;
}
void UiApplicationController::clearPendingAction(bool restore){
 actionDelay_.stop();captureDelay_.stop();pendingAction_.clear();pendingOptions_={};const auto windows=std::exchange(actionWindows_,{});
 if(restore)for(auto window:windows)if(window){openViews_.insert(window);window->show();window->raise();window->activateWindow();}
}
void UiApplicationController::requestAction(const QString& action,const QJsonObject& options){
 if(exiting_||quitting_||closing_||!pendingAction_.isEmpty()||!Settings::invocableActionNames().contains(action))return;
 pendingAction_=action;pendingOptions_=options;prepareAction();
}
void UiApplicationController::requestEdit(const QString& source,const QString& path,bool captureStyle){
 if(exiting_||quitting_||closing_||!pendingAction_.isEmpty()||(source!="clipboard"&&source!="file"))return;
 pendingAction_="edit";pendingOptions_={{"source",source}};if(source=="file")pendingOptions_["path"]=path;
 // #1893: Edit again of a styled capture opens its original with the capture style on.
 if(source=="file"&&captureStyle)pendingOptions_["captureStyle"]=true;
 prepareAction();
}
void UiApplicationController::prepareAction(){
 if(exiting_||quitting_||closing_||pendingAction_.isEmpty()){pendingAction_.clear();return;}
 if(main_&&main_->existingSettings()&&!main_->existingSettings()->flushAutosave()){actionDelay_.start();return;}
 if(main_&&main_->existingSettings())if(const auto error=main_->existingSettings()->actionSaveError();error){pendingAction_.clear();notify(error);return;}
 // Clipboard and file sources capture nothing, so windows stay in place.
 const bool screen=pendingAction_!="clipboard"&&!pendingOptions_.contains("source");
 if(screen&&main_&&main_->existingSettings()&&main_->existingSettings()->hasCredentialInputs()){
  pendingAction_.clear();notify({"credentials_not_stored",putgd::strings::ui::ui_application_controller::save_clear_unfinished_credentials_in(),{}});return;
 }
 if(const auto error=validateUiState(snapshot());error){pendingAction_.clear();notify(error);return;}
 if(!screen){invokeAction();return;}
 for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QDialog*>(widget);dialog&&dialog!=about_.get()&&dialog->isVisible()){
  pendingAction_.clear();dialog->raise();dialog->activateWindow();return;
 }
 for(auto* window:QList<QWidget*>{about_.get(),main_.get(),page_.get()})if(window&&window->isVisible()){
  actionWindows_.append(window);
  // An X11 desktop that fades a closed window out fades nothing when it is
  // transparent already (#3076). The next show makes it opaque again.
  // Qt cannot do this on Wayland.
  if(!QGuiApplication::platformName().startsWith(QLatin1String("wayland")))window->setWindowOpacity(0);
  window->hide();
 }
 // Let the compositor unmap our windows and restore the external focus.
 captureDelay_.start(closingMs());
}
int UiApplicationController::closingMs()const{
 const auto desktop=closingfade::readInputs();
 int wait=qMax(200,closingfade::windowFade(desktop).ms);
 if(menuClosed_.isValid())wait=qMax(wait,closingfade::remainingMs(closingfade::fade(desktop),menuClosed_.elapsed()));
 return wait;
}
void UiApplicationController::invokeAction(){
 if(exiting_||quitting_||closing_||pendingAction_.isEmpty()||actionDispatching_)return;
 actionDispatching_=true;const auto action=pendingAction_;const bool screen=action!="clipboard"&&!pendingOptions_.contains("source");
 auto params=pendingOptions_;params["action"]=action;params["sensitiveText"]="prompt"; // #1804: a person answers the sensitive text prompt
 if(action==Settings::textActionName())params["person"]=session_.personToken(); // #1962: the person's own Copy text
 // The dashboard's captures start after the chosen delay (#1363), as the tray's do.
 if(Settings::delayableAction(action)&&(action!="edit"||Settings::delayableEditSource(params.value("source").toString("region"))))if(const int delay=session_.document()["preferences"].toObject()["captureDelaySeconds"].toInt();delay>0)params["delaySeconds"]=delay;
 session_.request("action.invoke",params,this,[this,screen](Error error,QJsonObject){
  actionDispatching_=false;if(exiting_||quitting_||closing_){clearPendingAction(false);return;}
  if(error){clearPendingAction(true);notify(error);return;}
  clearPendingAction(false);
  if(screen){closingForAction_=true;if(about_)about_->close();if(page_)page_->close();if(main_)main_->close();closingForAction_=false;}
 });
}
void UiApplicationController::requestQuit(){
 if(quitting_||exiting_)return;
 if(!actionDispatching_)clearPendingAction(true);
 if(main_&&main_->existingSettings()&&!main_->existingSettings()->flushAutosave()){quitDelay_.start();return;}
 quitting_=true;
 session_.request("ui.quit",{},this,[this](Error error,QJsonObject){if(error){quitting_=false;notify(error);}});
}
void UiApplicationController::requestClose(QWidget* window){
 const auto state=snapshot();
 if(const auto error=validateUiState(state);error){window->show();openViews_.insert(window);notify(error);return;}
 closing_=window;window->setEnabled(false);checkpointDelay_.stop();
 // One large checkpoint may already fill the bounded output queue. Wait for
 // its acknowledgement before adding the final state, retaining newer edits.
 if(checkpointSequence_.isEmpty())submitClose();else closeDeadline_.start();
}
void UiApplicationController::submitClose(){
 const auto state=snapshot();
 if(const auto error=validateUiState(state);error){
  closeDeadline_.stop();if(closing_){closing_->setEnabled(true);closing_->show();openViews_.insert(closing_);}
  closing_.clear();notify(error);return;
 }
 QJsonObject payload{{"state",state}};if(mainClosedByUser_)payload["mainClosed"]=true;
 closeSequence_=control_.send("closeRequested",payload);
 closeDeadline_.start();
}
}
