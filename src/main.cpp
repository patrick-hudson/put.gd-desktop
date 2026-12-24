#include "ui/Ui.h"
#include "putgd/strings/resident.h"
#include "core/ActivationToken.h"
#include "core/AllocatorPolicy.h"
#include "core/BuildInfo.h"
#include "core/HostEnvironment.h"
#include "core/Log.h"
#include "core/NotificationServer.h"
#include "core/RunMarker.h"
#include "core/SaveFile.h"
#include "core/Update.h"
#include "storage/s3/S3Provider.h"
#include "storage/s3/R2Provider.h"
#include "storage/s3/R2Settings.h"
#include "storage/b2/B2Provider.h"
#include "storage/http/HttpImport.h"
#include "storage/http/HttpProvider.h"
#include "storage/dav/DavProvider.h"
#include "storage/sftp/SftpProvider.h"
#include "storage/gcs/GcsProvider.h"
#include "storage/gdrive/GDriveProvider.h"
#include "storage/dropbox/DropboxProvider.h"
#include "storage/imgur/ImgurProvider.h"
#include "storage/uguu/UguuProvider.h"
#include "storage/catbox/CatboxProvider.h"
#include "storage/proton/ProtonProvider.h"
#include "app/VersionCountService.h"
#include "app/LocalServer.h"
#include "app/DiagnosticsBundle.h"
#include "app/LogService.h"
#include "app/FalseAlarmReports.h"
#include "app/LoginStartup.h"
#include "app/CommandLineTools.h"
#include "app/FileManagerIntegration.h"
#include "app/AppImageWatch.h"
#include "app/FileManagerWatch.h"
#include "app/AppImageHandover.h"
#include "app/ResidentSession.h"
#include "app/UiProcessController.h"
#include "app/UploadClient.h"
#include "app/RecordingHelperBackend.h"
#include "app/ScrollHelperBackend.h"
#include "app/SetupService.h"
#include "app/EncryptCheck.h"
#include "core/DestinationCheck.h"
#include "core/EncryptJob.h"
#include "app/DestinationTestJournal.h"
#include "app/StorageLocations.h"
#include "ui/Appearance.h"
#include "ui/ResidentTheme.h"
#include "ui/ViewState.h"
#include "ui/TrayController.h"
#include <algorithm>
#include <QApplication>
#include <QScreen>
#include "platform/NativeSession.h"
#include <QCommandLineParser>
#include <QStandardPaths>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <QSysInfo>
#include <QJsonDocument>
#include "app/LocalIpc.h"
#include <QUuid>
#include <QTimer>
#include <atomic>
#include <fcntl.h>
#include <unistd.h>
#include <mutex>
#include <memory>
#include <cstdio>
#include <cstring>
#if defined(Q_OS_LINUX) && defined(__GLIBC__)
#include <malloc.h>
#endif
#ifdef Q_OS_LINUX
#include "core/CrashHandler.h"
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusReply>
#endif
#ifdef PUTGD_NATIVE_X11
#include "platform/x11/X11SourceAdapter.h"
#include "platform/x11/X11CoreSourceAdapter.h"
#endif
#ifdef PUTGD_NATIVE_GNOME
#include "platform/gnome/GnomeAdapter.h"
#include "platform/gnome/GnomeExtensionSetup.h"
#endif
#ifdef PUTGD_NATIVE_BUDGIE
#include "platform/budgie/BudgieSourceAdapter.h"
#include "platform/budgie/BudgieClicks.h"
#endif
#ifdef PUTGD_NATIVE_HYPRLAND
#include "platform/hyprland/HyprlandSourceAdapter.h"
#include "platform/hyprland/HyprlandClicks.h"
#endif
#ifdef PUTGD_NATIVE_KDE
#include "platform/kde/KdeSourceAdapter.h"
#include "platform/kde/KWinClickEffect.h"
#include "platform/wayland/DataControlSourceAdapter.h"
#endif
namespace {
// -1 means no connection was made and normal resident startup may proceed.
// Once connected, a failed UI request must never fall through to a second resident.
// Launcher results are for the person or script that started put.gd. Qt
// builds with journald support (Fedora) send qWarning to the journal whenever
// stderr is not a terminal, so write these lines to stderr directly.
void launcherError(const QString& line) {
 const auto bytes=line.toUtf8();std::fwrite(bytes.constData(),1,size_t(bytes.size()),stderr);std::fputc('\n',stderr);std::fflush(stderr);
}
// Shows a launcher-side notice on stderr and through the desktop's notification
// server, falling back to a host dialog in a graphical session when no server
// answers (#2976: older resident warning, handover timeout, post-handover error).
void notifyLauncherNotice(const QString& title,const QString& body,bool urgent) {
 launcherError(title+": "+body);
#ifdef Q_OS_LINUX
 bool sent=false;
 auto bus=QDBusConnection::sessionBus();
 if(bus.isConnected()) {
  const auto cachedIcon=QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)+"/putgd/putgd.svg";
  const auto icon=QFileInfo(cachedIcon).isFile()?cachedIcon:QStringLiteral("putgd");
  auto call=QDBusMessage::createMethodCall("org.freedesktop.Notifications","/org/freedesktop/Notifications","org.freedesktop.Notifications","Notify");
  auto hints=putgd::notifications::noticeHints(urgent);
  hints.insert("desktop-entry","putgd");
  call.setArguments({QStringLiteral("put.gd"),uint(0),icon,title.left(512),body.left(4096),QStringList{},hints,10000});
  const auto reply=bus.call(call,QDBus::Block,5000);
  sent=reply.type()==QDBusMessage::ReplyMessage&&!reply.arguments().isEmpty();
 }
 if(!sent) {
  const auto platform=qEnvironmentVariable("QT_QPA_PLATFORM");
  const bool headless=platform=="offscreen"||platform=="minimal"||
   (qEnvironmentVariableIsEmpty("DISPLAY")&&qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY"));
  if(!headless) {
   const auto text=title+": "+body;
   if(!putgd::host::startDetached("kdialog",{"--title","put.gd",urgent?"--error":"--msgbox",text}))
    if(!putgd::host::startDetached("zenity",{urgent?"--error":"--info","--title=put.gd","--text="+text}))
     putgd::host::startDetached("xmessage",{"-center",text});
  }
 }
#else
 Q_UNUSED(urgent);
#endif
}
bool parseActivationReply(const QByteArray& bytes,const QString& id,bool& ok,QJsonObject& result,QJsonObject& error) {
 QJsonParseError parse;const auto document=QJsonDocument::fromJson(bytes,&parse);
 const auto response=document.object();error=response["error"].toObject();result=response["result"].toObject();
 const bool valid=parse.error==QJsonParseError::NoError&&document.isObject()&&response.size()==5&&
  response["schemaVersion"]==1&&response["requestId"]==id&&response["ok"].isBool()&&
  response["result"].isObject()&&response["error"].isObject()&&error.size()==3&&
  error["code"].isString()&&error["message"].isString()&&error["details"].isObject();
 if(!valid)return false;
 ok=response["ok"].toBool();
 return true;
}
// #490: hand off only to a resident whose login session is still running. One
// left behind by an ended session belongs to that session's X server, and its
// captures fail. The launcher reads the resident's process from the activation
// connection before it sends anything; such a resident is asked to quit, then
// signalled by its exact process, and this process takes its place. replaced
// records what was done, for the log.
// #2976: when a newly opened AppImage reaches a running AppImage resident, ask
// it to hand over atomically while nothing is in progress.
int activateResident(const QString& view,bool background,QJsonObject& replaced,QJsonObject& handedOver,bool allowHandover=true) {
 const auto path=putgd::LocalServer::defaultSocketPath();
 putgd::ResidentSession session;
 const auto admit=[&session](const putgd::LocalPeer& peer){
  if(peer.pid<=0)return true;
  session=putgd::residentSession(*putgd::LoginSessions::system(),peer.pid,QCoreApplication::applicationPid());
  return !session.ended;
 };
 const auto retire=[&](const putgd::LocalPeer& peer){
  const auto retired=putgd::retireResident(path,peer);
  replaced={{"pid",peer.pid},{"session",session.session.id},{"type",session.session.type},{"state",session.session.state},{"reason",session.reason},{"how",retired.done?retired.how:QStringLiteral("failed")}};
  if(retired.done){putgd::handover::refreshAppRunIcons();return -1;}
  launcherError(putgd::strings::resident::main::launcher_error(QStringLiteral("stale_resident"),putgd::strings::resident::main::stale_resident()));
  return 1;
 };
 const auto showExisting=[&]()->int{
  if(background) {
   const auto activation=putgd::activateLocalSession(path,{},admit);
   return activation.refused?retire(activation.peer):activation.connected?0:-1;
  }
  const auto id=QUuid::createUuid().toString(QUuid::WithoutBraces);
  const QJsonObject request{{"schemaVersion",1},{"requestId",id},{"session",path},{"method","ui.show"},{"params",QJsonObject{{"view",view}}}};
  const auto activation=putgd::activateLocalSession(path,QJsonDocument(request).toJson(QJsonDocument::Compact)+'\n',admit);
  if(activation.refused)return retire(activation.peer);
  if(!activation.connected)return -1;
  QString code=activation.errorCode;
  if(code.isEmpty()) {
   bool ok=false;QJsonObject result,error;
   if(!parseActivationReply(activation.response,id,ok,result,error))code="invalid_response";
   else if(ok) {
    if(error["code"].toString().isEmpty()&&result==QJsonObject{{"shown",view}})return 0;
    code="invalid_response";
   } else if(error["code"].toString().isEmpty()||!result.isEmpty())code="invalid_response";
   else {
    // Only known protocol codes are printable; never echo peer messages/details
    // or an arbitrary error-code string into launcher logs.
    const QStringList known{"ui_incompatible","ui_unavailable","ui_start_failed","ui_start_timeout","ui_show_timeout",
     "ui_close_timeout","ui_stopping","ui_busy","ui_crashed","ui_protocol","wrong_session","unsupported_version"};
    code=known.contains(error["code"].toString())?error["code"].toString():QStringLiteral("ui_activation_failed");
   }
  }
  if(code=="ui_incompatible")launcherError(putgd::strings::resident::main::launcher_error(code,putgd::strings::resident::failure::ui_version_mismatch()));
  else launcherError(putgd::strings::resident::main::launcher_error(code,putgd::strings::resident::main::window_not_confirmed()));
  return 1;
 };
 if(allowHandover&&putgd::host::installationClass()==QLatin1String("appimage")) {
  const auto rawImage=qEnvironmentVariable("APPIMAGE");
  if(!rawImage.isEmpty()&&QFileInfo(rawImage).isAbsolute()) {
   const auto canonical=QFileInfo(rawImage).canonicalFilePath();
   const auto image=canonical.isEmpty()?QDir::cleanPath(QFileInfo(rawImage).absoluteFilePath()):canonical;
   const auto build=putgd::update::build(QJsonDocument::fromJson(putgd::buildManifestJson()).object());
   const auto id=QUuid::createUuid().toString(QUuid::WithoutBraces);
   const QJsonObject request{{"schemaVersion",1},{"requestId",id},{"session",path},{"method","app.handover"},
    {"params",QJsonObject{{"image",image},{"version",build.version},{"channel",build.channel},{"view",view},{"background",background}}}};
   const auto activation=putgd::activateLocalSession(path,QJsonDocument(request).toJson(QJsonDocument::Compact)+'\n',admit);
   if(activation.refused)return retire(activation.peer);
   if(!activation.connected)return -1;
   bool ok=false;QJsonObject result,error;
   if(activation.errorCode.isEmpty()&&parseActivationReply(activation.response,id,ok,result,error)) {
    if(ok&&result["handedOver"].toBool()) {
     const auto oldVersion=result["runningVersion"].toString();
     constexpr int handoverExitTimeoutMs=15000;
     if(!putgd::handover::waitForProcessExit(activation.peer.pid,activation.peer.start,handoverExitTimeoutMs)) {
      const auto body=oldVersion.isEmpty()?putgd::strings::resident::handover::timeout_body_unknown_version()
                                          :putgd::strings::resident::handover::timeout_body(oldVersion);
      notifyLauncherNotice(putgd::strings::resident::handover::timeout_title(),body,true);
      return 1;
     }
     const qint64 appRunPid=result["appRunPid"].toInteger();
     const quint64 appRunStart=result["appRunStart"].toString().toULongLong();
     if(appRunPid>0&&appRunStart>0)putgd::handover::waitForProcessExit(appRunPid,appRunStart,5000);
     putgd::handover::refreshAppRunIcons();
     handedOver={{"pid",activation.peer.pid},{"previousVersion",oldVersion},{"reason",result["reason"].toString()}};
     return -1;
    }
    if(ok&&result["busy"].toBool()) {
     const auto oldVersion=result["runningVersion"].toString();
     const auto reason=result["reason"].toString();
     const auto body=oldVersion.isEmpty()?(reason.isEmpty()?putgd::strings::resident::handover::busy_ui_busy():reason)
                                         :putgd::strings::resident::handover::busy_body(oldVersion,reason.isEmpty()?putgd::strings::resident::handover::busy_ui_busy():reason);
     if(result["notified"].toBool())launcherError(body);
     else notifyLauncherNotice(putgd::strings::resident::handover::busy_title(),body,false);
     return 0;
    }
    if(ok&&result["inProgress"].toBool())return 0;
    const auto errorCode=error["code"].toString();
    if(!ok&&(errorCode==QLatin1String("unknown_method")||errorCode==QLatin1String("invalid_request"))) {
     // Older resident (e.g. stable 26.1221.9027) has no atomic handover method
     // and rejects unknown methods with non-empty params as invalid_request
     // before reaching unknown_method. Never send blind ui.quit (which could
     // interrupt an upload or recording); inspect update.status, show the
     // existing window and tell the user clearly.
     const auto statusId=QUuid::createUuid().toString(QUuid::WithoutBraces);
     const QJsonObject statusRequest{{"schemaVersion",1},{"requestId",statusId},{"session",path},{"method","update.status"},{"params",QJsonObject{}}};
     const auto statusReply=putgd::activateLocalSession(path,QJsonDocument(statusRequest).toJson(QJsonDocument::Compact)+'\n');
     putgd::handover::LegacyStatus legacy;
     bool statusOk=false;QJsonObject statusResult,statusError;
     if(statusReply.connected&&statusReply.errorCode.isEmpty()&&parseActivationReply(statusReply.response,statusId,statusOk,statusResult,statusError)&&statusOk)
      legacy=putgd::handover::parseLegacyUpdateStatus(statusResult);
     const int shown=background?0:showExisting();
     if(!statusOk||putgd::handover::shouldWarnLegacyResident(legacy,image,build.version)) {
      const auto body=legacy.version.isEmpty()?putgd::strings::resident::handover::older_body_unknown_version()
                                              :putgd::strings::resident::handover::older_body(legacy.version);
      notifyLauncherNotice(putgd::strings::resident::handover::older_title(),body,false);
     }
     return shown;
    }
    if(!ok&&error["code"].toString()==QLatin1String("ui_stopping")) {
     constexpr int stoppingExitTimeoutMs=15000;
     if(!putgd::handover::waitForProcessExit(activation.peer.pid,activation.peer.start,stoppingExitTimeoutMs)) {
      notifyLauncherNotice(putgd::strings::resident::handover::timeout_title(),putgd::strings::resident::handover::timeout_body_unknown_version(),true);
      return 1;
     }
     putgd::handover::refreshAppRunIcons();
     handedOver={{"pid",activation.peer.pid},{"reason",QStringLiteral("ui_stopping")}};
     return -1;
    }
   }
  }
 }
 return showExisting();
}
// fsync of a file or folder; false when it can't be opened or synced.
bool syncToDisk(const QString& path,bool folder) {
 const int fd=::open(QFile::encodeName(path).constData(),O_RDONLY|O_CLOEXEC|(folder?O_DIRECTORY:0));
 if(fd<0)return false;
 const bool synced=::fsync(fd)==0;
 ::close(fd);
 return synced;
}
putgd::Error checkpointFile(const QString& path,const QJsonObject& data) {
 const auto parent=QFileInfo(path).absolutePath();
 if(!QDir().mkpath(parent)||!QFile::setPermissions(parent,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner))return {"setup_journal_io",putgd::strings::resident::main::couldnt_create_the_destination_test(),{}};
 QJsonArray checkpoints;
 QFile existing(path);
 if(existing.exists()) {
  if(!existing.open(QIODevice::ReadOnly)||existing.size()>1024*1024)return {"setup_journal_io",putgd::strings::resident::main::couldnt_read_the_destination_test(),{}};
  QJsonParseError parse;const auto previous=QJsonDocument::fromJson(existing.readAll(),&parse);
  if(parse.error!=QJsonParseError::NoError||!previous.isObject())return {"setup_journal_io",putgd::strings::resident::main::the_destination_test_log_is(),{}};
  checkpoints=previous.object()["checkpoints"].toArray();
 }
 if(checkpoints.size()>=64)return {"setup_journal_io",putgd::strings::resident::main::the_destination_test_recorded_too(),{}};
 checkpoints.append(data);
 QSaveFile file(path);file.setDirectWriteFallback(false);
 if(!file.open(QIODevice::WriteOnly)||!file.setPermissions(QFile::ReadOwner|QFile::WriteOwner))return {"setup_journal_io",putgd::strings::resident::main::couldnt_open_the_destination_test(),{}};
 const auto bytes=QJsonDocument(QJsonObject{{"schemaVersion",1},{"checkpoints",checkpoints}}).toJson(QJsonDocument::Compact);
 if(file.write(bytes)!=bytes.size()||!putgd::commitSaved(file))return {"setup_journal_io",putgd::strings::resident::main::couldnt_save_the_destination_test(),{}};
 // The record is on disk before the step it records is sent (#1690): the file, the folder that
 // names it, and the data folder that names destination-tests/, every time.
 if(!syncToDisk(path,false)||!syncToDisk(parent,true)||!syncToDisk(QFileInfo(parent).absolutePath(),true))
  return {"setup_journal_io",putgd::strings::resident::main::couldnt_write_the_destination_test(),{}};
 return {};
}
}
int main(int argc,char* argv[]) {
 // A file manager's "Upload with put.gd" (#1105): a short-lived client that
 // hands the selection to the resident. It never becomes the resident.
 if(putgd::UploadClient::requested(argc,argv))return putgd::UploadClient::run(argc,argv);
 // Started by that client: no Settings window for a missing tray this time.
 // An environment variable, not a flag: the GNOME and KDE core-session argument
 // checks would send an unknown flag down the graphical route.
 const bool startedForUpload=qEnvironmentVariableIsSet("PUTGD_STARTED_FOR_UPLOAD");
 qunsetenv("PUTGD_STARTED_FOR_UPLOAD");
 if(argc==2&&std::strcmp(argv[1],"--version-json")==0){
  std::printf("%s\n",putgd::buildManifestJson());return 0;
 }
#ifdef PUTGD_NATIVE_GNOME
 // The GNOME extension copy put.gd installed for an AppImage: removed exactly
 // the way it was added, without touching a copy it didn't create.
 if(argc==2&&std::strcmp(argv[1],"--remove-gnome-extension")==0){
  QCoreApplication removal(argc,argv);
  const auto result=putgd::gnome::removeOwnedUserCopy(putgd::gnome::defaultSetupInputs());
  if(result.needsUser()){std::fprintf(stderr,"put.gd: %s\n",qUtf8Printable(result.message));return 1;}
  std::printf("put.gd: %s\n",qUtf8Printable(result.details["removed"].toBool()?putgd::strings::resident::main::removed_the_gnome_extension_copy():putgd::strings::resident::main::no_put_gd_installed_gnome()));
  return 0;
 }
#endif
 if(argc==2&&(std::strcmp(argv[1],"--version")==0||std::strcmp(argv[1],"-v")==0)) {
  std::printf("putgd %s\n",putgd::buildVersion());return 0;
 }
 bool coreResident=false;
#ifdef PUTGD_NATIVE_X11
 coreResident=putgd::cinnamonCoreSessionEnvironment();
 // Honor an explicit non-X11 QPA request; do not route an offscreen launcher
 // into real desktop services just because its inherited DISPLAY is present.
 for(int i=1;i<argc;++i)if(std::strcmp(argv[i],"-platform")==0)coreResident=false;
#endif
 bool gnomeCoreResident=false;
#ifdef PUTGD_NATIVE_GNOME
 gnomeCoreResident=putgd::gnomeCoreSessionEnvironment()&&putgd::gnomeCoreSessionArguments(argc,argv);
#endif
 bool kdeCoreResident=false;
#ifdef PUTGD_NATIVE_KDE
 kdeCoreResident=putgd::kdeCoreSessionEnvironment()&&putgd::kdeCoreSessionArguments(argc,argv);
#endif
 bool budgieCoreResident=false;
#ifdef PUTGD_NATIVE_BUDGIE
 // The same safe argument set as KDE's Core route.
 budgieCoreResident=putgd::budgieCoreSessionEnvironment()&&putgd::kdeCoreSessionArguments(argc,argv);
#endif
 bool hyprlandCoreResident=false;
#ifdef PUTGD_NATIVE_HYPRLAND
 // The same safe argument set as KDE's Core route (#1275).
 hyprlandCoreResident=putgd::hyprlandCoreSessionEnvironment()&&putgd::kdeCoreSessionArguments(argc,argv);
#endif
#if defined(Q_OS_LINUX) && defined(__GLIBC__)
 // Every resident handles large transient rasters: captures, bridge transfers
 // and Edit & upload staging/handoffs. A fixed mmap threshold returns them on
 // free instead of growing per-thread arenas that malloc_trim cannot shrink.
 // A single arena keeps worker small-chunk churn trimmable too (#560), so the
 // existing idle cleanup gate can return it.
 if(!putgd::applyResidentAllocatorPolicy())
  qWarning("Could not apply the resident allocation policy");
#endif
 std::unique_ptr<QCoreApplication> application;
 if(coreResident||gnomeCoreResident||kdeCoreResident||budgieCoreResident||hyprlandCoreResident)application=std::make_unique<QCoreApplication>(argc,argv);
 else {
  std::unique_ptr<QApplication> graphical;
  {putgd::GenericResidentTheme theme;graphical=std::make_unique<QApplication>(argc,argv);}
  graphical->setDesktopFileName("putgd");
  graphical->setWindowIcon(putgd::Ui::icon("brand"));
  graphical->setQuitOnLastWindowClosed(false);
  application=std::move(graphical);
 }
 auto& app=*application;
 QCoreApplication::setOrganizationName("putgd");QCoreApplication::setApplicationName("putgd");QCoreApplication::setApplicationVersion(putgd::buildVersion());
 QCommandLineParser parser;parser.addHelpOption();parser.addVersionOption();parser.addOption({"background",putgd::strings::resident::main::start_in_tray_after_setup()});parser.addOption({"history",putgd::strings::resident::main::show_upload_history()});parser.addOption({"activity",putgd::strings::resident::main::show_upload_history_same_as()});parser.process(app);
 const auto backgroundOnly=parser.isSet("background")&&!parser.isSet("history")&&!parser.isSet("activity");
 const auto view=parser.isSet("history")?QStringLiteral("history"):parser.isSet("activity")?QStringLiteral("activity"):QStringLiteral("settings");
 QJsonObject replacedResident,handedOverResident;
 const int activation=activateResident(view,backgroundOnly,replacedResident,handedOverResident);if(activation>=0)return activation;
 // Resolve the private roots, moving an earlier putgd/putgd layout into place,
 // before settings or the journal open anything.
 const auto locations=putgd::StorageLocations::prepare();
 if(locations.error) {
  QStringList paths;for(const auto& value:locations.error.details)paths.append(value.toString());
  const auto message=paths.isEmpty()?putgd::strings::resident::main::launcher_error(locations.error.code,locations.error.message):putgd::strings::resident::main::launcher_error_paths(locations.error.code,locations.error.message,paths.join(" -> "));
  if(!handedOverResident.isEmpty())notifyLauncherNotice(putgd::strings::resident::handover::start_failed_title(),putgd::strings::resident::handover::start_failed_body(locations.error.message),true);
  else launcherError(message);
  return 1;
 }
 putgd::CredentialStore credentials;
 putgd::ProviderRegistry providers;
 auto s3=std::make_shared<putgd::S3Provider>(credentials);providers.add("s3",s3);
 auto b2=std::make_shared<putgd::B2Provider>(credentials);providers.add("backblaze-b2",b2);
 auto r2=std::make_shared<putgd::R2Provider>(s3);providers.add(putgd::r2::providerId,r2);
 auto nextcloud=std::make_shared<putgd::DavProvider>(credentials,putgd::dav::nextcloudId);providers.add(putgd::dav::nextcloudId,nextcloud);
 auto proton=std::make_shared<putgd::ProtonProvider>();providers.add("proton-drive",proton);
 auto sftp=std::make_shared<putgd::SftpProvider>(credentials,locations.configRoot+"/ssh/known_hosts");providers.add(putgd::sftp::providerId,sftp);
 auto gcs=std::make_shared<putgd::GcsProvider>(credentials);providers.add(putgd::gcs::providerId,gcs);
 auto gdrive=std::make_shared<putgd::GDriveProvider>(credentials);providers.add(putgd::gdrive::providerId,gdrive);
 auto dropbox=std::make_shared<putgd::DropboxProvider>(credentials);providers.add(putgd::dropbox::providerId,dropbox);
 auto webdav=std::make_shared<putgd::DavProvider>(credentials,putgd::dav::webdavId);providers.add(putgd::dav::webdavId,webdav);
 auto http=std::make_shared<putgd::HttpUploaderProvider>(credentials);providers.add(putgd::http::providerId,http);
 // Uguu: a self-hosted server; it takes no credentials.
 auto uguu=std::make_shared<putgd::UguuProvider>();providers.add(putgd::uguu::providerId,uguu);
 // Catbox and Litterbox: public third-party hosts with one shared helper.
 auto catboxHost=std::make_shared<putgd::CatboxProvider>(credentials,putgd::catbox::catboxId);providers.add(putgd::catbox::catboxId,catboxHost);
 auto litterboxHost=std::make_shared<putgd::CatboxProvider>(credentials,putgd::catbox::litterboxId);providers.add(putgd::catbox::litterboxId,litterboxHost);
 // Imgur: through the user's own browser, one helper (and one browser) per request.
 auto imgur=std::make_shared<putgd::ImgurProvider>();providers.add(putgd::imgur::providerId,imgur);
 // An install whose settings predate this run is not counted as new (VersionCountService).
 const bool olderInstall=QFileInfo::exists(locations.configPath());
 putgd::SettingsService settings(locations.configPath(),[&providers](const auto& id,const auto& value) {return providers.validate(id,value);},nullptr,[&providers](const auto& id,const auto& value){return providers.validateCredentials(id,value);},[&providers](const auto& id,const auto& value){return providers.validateStored(id,value);});
 if(auto* graphical=qobject_cast<QApplication*>(&app))putgd::Ui::apply(*graphical);
 auto gdriveProfilesMutex=std::make_shared<std::mutex>();
 auto gdriveProfiles=std::make_shared<QJsonArray>();
 auto syncGDriveProfiles=[&settings,gdriveProfilesMutex,gdriveProfiles]{
  QJsonArray next;
  for(const auto& entry:settings.snapshot().document["profiles"].toArray())
   if(entry.toObject()["provider"].toString()==putgd::gdrive::providerId)
    next.append(entry.toObject());
  std::lock_guard lock(*gdriveProfilesMutex);
  *gdriveProfiles=std::move(next);
 };
 syncGDriveProfiles();
 QObject::connect(&settings,&putgd::SettingsService::accepted,&settings,[syncGDriveProfiles](const QString&){syncGDriveProfiles();});
 gdrive->setCurrentReferenceLookup([gdriveProfilesMutex,gdriveProfiles](const putgd::Destination& dest) -> std::optional<putgd::GDriveProvider::ResolvedCredential> {
  QJsonArray profiles;
  {
   std::lock_guard lock(*gdriveProfilesMutex);
   profiles=*gdriveProfiles;
  }
  const auto matched=putgd::Settings::profileForDestination(dest.toJson(),profiles);
  if(matched.isEmpty())return std::nullopt;
  return putgd::GDriveProvider::ResolvedCredential{matched["id"].toString(),matched["credentials"].toObject()};
 });
 auto dropboxProfilesMutex=std::make_shared<std::mutex>();
 auto dropboxProfiles=std::make_shared<QJsonArray>();
 auto syncDropboxProfiles=[&settings,dropboxProfilesMutex,dropboxProfiles]{
  QJsonArray next;
  for(const auto& entry:settings.snapshot().document["profiles"].toArray())
   if(entry.toObject()["provider"].toString()==putgd::dropbox::providerId)
    next.append(entry.toObject());
  std::lock_guard lock(*dropboxProfilesMutex);
  *dropboxProfiles=std::move(next);
 };
 syncDropboxProfiles();
 QObject::connect(&settings,&putgd::SettingsService::accepted,&settings,[syncDropboxProfiles](const QString&){syncDropboxProfiles();});
 dropbox->setCurrentReferenceLookup([dropboxProfilesMutex,dropboxProfiles](const putgd::Destination& dest) -> std::optional<putgd::DropboxProvider::ResolvedCredential> {
  QJsonArray profiles;
  {
   std::lock_guard lock(*dropboxProfilesMutex);
   profiles=*dropboxProfiles;
  }
  const auto matched=putgd::Settings::profileForDestination(dest.toJson(),profiles);
  if(matched.isEmpty())return std::nullopt;
  return putgd::DropboxProvider::ResolvedCredential{matched["id"].toString(),matched["credentials"].toObject()};
 });
 std::unique_ptr<putgd::SourceAdapter> source;
 std::function<void()> bindSource;
 const auto bindings=[&settings]{QHash<QString,QString> result;const auto snapshot=settings.snapshot();for(auto i=snapshot.actions.cbegin();i!=snapshot.actions.cend();++i)result.insert(i.key(),i.value().shortcut);return result;};
 const auto wayland=gnomeCoreResident||kdeCoreResident||budgieCoreResident||hyprlandCoreResident||(!coreResident&&QGuiApplication::platformName().startsWith("wayland")&&qEnvironmentVariable("XDG_SESSION_TYPE")=="wayland");
 const auto desktop=qEnvironmentVariable("XDG_CURRENT_DESKTOP").split(':',Qt::SkipEmptyParts);

#ifdef PUTGD_NATIVE_X11
 putgd::X11SourceAdapter* native=nullptr;
 putgd::X11CoreSourceAdapter* coreNative=nullptr;
 if(coreResident){auto adapter=std::make_unique<putgd::X11CoreSourceAdapter>();coreNative=adapter.get();source=std::move(adapter);}
 if(!coreResident&&!gnomeCoreResident&&!kdeCoreResident&&!budgieCoreResident&&!hyprlandCoreResident&&QGuiApplication::platformName()=="xcb"&&qEnvironmentVariable("XDG_SESSION_TYPE")!="wayland"&&qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")) {
  auto adapter=std::make_unique<putgd::X11SourceAdapter>();native=adapter.get();source=std::move(adapter);
 }
#endif
#ifdef PUTGD_NATIVE_GNOME
 putgd::GnomeAdapter* gnome=nullptr;
 // A Budgie session may carry a GNOME token; Budgie wins (decision 2, #1275).
 if(wayland&&desktop.contains("GNOME",Qt::CaseInsensitive)&&!putgd::desktopNamesBudgie()){auto adapter=std::make_unique<putgd::GnomeAdapter>();gnome=adapter.get();source=std::move(adapter);bindSource=[gnome,bindings]{gnome->bindShortcuts(bindings());};}
#endif
#ifdef PUTGD_NATIVE_KDE
 putgd::KdeSourceAdapter* kde=nullptr;
 if(wayland&&desktop.contains("KDE",Qt::CaseInsensitive)&&!putgd::desktopNamesBudgie()){auto adapter=std::make_unique<putgd::KdeSourceAdapter>();kde=adapter.get();source=std::move(adapter);bindSource=[kde,bindings,&settings]{kde->setResourceLimits(settings.snapshot().limits);kde->bindShortcuts(bindings());};}
#endif
#ifdef PUTGD_NATIVE_BUDGIE
 putgd::BudgieSourceAdapter* budgie=nullptr;
 if(budgieCoreResident){auto adapter=std::make_unique<putgd::BudgieSourceAdapter>();budgie=adapter.get();source=std::move(adapter);bindSource=[budgie,bindings,&settings]{budgie->setResourceLimits(settings.snapshot().limits);budgie->bindShortcuts(bindings());};}
#endif
#ifdef PUTGD_NATIVE_HYPRLAND
 putgd::HyprlandSourceAdapter* hyprland=nullptr;
 if(hyprlandCoreResident){auto adapter=std::make_unique<putgd::HyprlandSourceAdapter>();hyprland=adapter.get();source=std::move(adapter);bindSource=[hyprland,bindings,&settings]{hyprland->setResourceLimits(settings.snapshot().limits);hyprland->bindShortcuts(bindings());};}
#endif
#ifdef PUTGD_NATIVE_KDE
 // Any other Wayland desktop has no capture, but may still offer the clipboard.
 putgd::DataControlSourceAdapter* dataControl=nullptr;
 if(!source&&wayland){auto adapter=std::make_unique<putgd::DataControlSourceAdapter>();dataControl=adapter.get();source=std::move(adapter);}
#endif
 if(!source)source=std::make_unique<putgd::UnavailableSource>();
 const auto dataRoot=locations.dataRoot;
#ifdef PUTGD_NATIVE_KDE
 if(kde)kde->setShortcutStatePath(dataRoot+"/shortcut-state.json");
#endif
 putgd::OperationService operations(dataRoot,settings,providers,*source);
 operations.setShortenerCredentials(&credentials);
 operations.setLocations(locations.report);
 // The recording helper is probed lazily; a missing binary reports recording_helper_missing.
 auto recordingBackend=std::make_unique<putgd::RecordingHelperBackend>();
 // #198: putgd-record's overlays use the interface's resolved scheme. The
 // resident resolves the setting against the desktop the way putgd-ui does,
 // without restyling itself, and passes the result to each helper.
 putgd::Appearance appearance(nullptr,putgd::Appearance::Role::Resolver);
 {
  auto* backend=recordingBackend.get();
  const auto follow=[&appearance,&settings,&operations,&source,backend]{appearance.setPreference(settings.snapshot().appearanceTheme);putgd::Theme::setScheme(appearance.scheme());source->setCaptureAppearance(appearance.state());backend->setAppearance(putgd::Theme::name(appearance.scheme()));operations.setEditorAppearance(putgd::Theme::name(appearance.scheme()));};
  follow();
  QObject::connect(&settings,&putgd::SettingsService::accepted,&appearance,follow);
  QObject::connect(&appearance,&putgd::Appearance::changed,&appearance,follow);
 }
 operations.setRecordingBackend(std::move(recordingBackend));
 if(QFileInfo(QCoreApplication::applicationDirPath()+"/putgd-record").isExecutable()){
  auto scrollBackend=std::make_unique<putgd::ScrollHelperBackend>();
  auto* scrollHelper=scrollBackend.get();
  const auto followScroll=[&appearance,scrollHelper]{scrollHelper->setAppearance(putgd::Theme::name(appearance.scheme()));};
  followScroll();
  QObject::connect(&appearance,&putgd::Appearance::changed,&appearance,followScroll);
  operations.setScrollBackend(std::move(scrollBackend));
 }else operations.setScrollBackend(std::make_unique<putgd::UnavailableScrollBackend>());
#ifdef PUTGD_NATIVE_GNOME
 // GNOME keeps clients from placing their own windows: the Shell extension
 // selects recording regions, frames them and moves the control bar.
 if(gnome)operations.scroll().setShell(gnome->scrollShell());
 if(gnome)operations.recording().setShell(gnome);
 // Window recordings follow a window Mutter names by id (#1278).
 if(gnome)operations.recording().setWindows(gnome);
 // Click highlights (#1364): the extension reports presses; the recorder draws the rings.
 if(gnome)operations.recording().setClicks(gnome);
#endif
#ifdef PUTGD_NATIVE_KDE
 // KWin streams a window by its UUID; the adapter lists them (#1278).
 if(kde)operations.recording().setWindows(kde);
 // Click highlights (#1364): KWin's own Mouse Click Animation effect, on for the recording.
 if(kde)operations.recording().setClicks(new putgd::KWinClickEffect(QCoreApplication::instance()));
#endif
#ifdef PUTGD_NATIVE_BUDGIE
 if(budgie)operations.recording().setWindows(budgie);
 // Click highlights (#1364): labwc mouse binds for the length of a recording; the helper knows the pointer's place.
 if(budgie)operations.recording().setClicks(new putgd::BudgieClicks(QCoreApplication::instance()));
#endif
#ifdef PUTGD_NATIVE_HYPRLAND
 // Window recordings follow a window by Hyprland's stableId, put.gd's own refused by PID (#1275).
 if(hyprland)operations.recording().setWindows(hyprland);
 // Click highlights (#1364): non-consuming runtime mouse binds report each press on the event socket.
 if(hyprland)operations.recording().setClicks(new putgd::HyprlandClicks(QCoreApplication::instance()));
#endif
 putgd::HistoryService history(operations);
 putgd::LocalServer server(settings,operations,history);
 // Share as one page (#2179): the page draft and page.* methods.
 putgd::PageService pages(operations);server.setPageService(&pages);
 // The error log (#1753): what failed, kept for Settings → Error log. Fed by operation
 // results, deletions, sharing changes, setup jobs, session methods and the tray.
 putgd::ErrorLog errorLog(operations);server.setErrorLog(&errorLog);
 QObject::connect(&history,&putgd::HistoryService::deletionFinished,&errorLog,&putgd::ErrorLog::deletionFinished);
 QObject::connect(&history,&putgd::HistoryService::sharingFinished,&errorLog,&putgd::ErrorLog::sharingFinished);
 QObject::connect(&history,&putgd::HistoryService::recordsForgotten,&errorLog,&putgd::ErrorLog::historyForgotten);
 const auto listening=server.listen();if(!listening) {
  if(listening.error.code=="session_running"){
   QJsonObject ignoredHandover;
   const int retry=activateResident(view,backgroundOnly,replacedResident,ignoredHandover,false);
   if(retry==0)return 0;
   if(!handedOverResident.isEmpty())notifyLauncherNotice(putgd::strings::resident::handover::start_failed_title(),putgd::strings::resident::handover::start_failed_body(listening.error.message.isEmpty()?listening.error.code:listening.error.message),true);
   return retry>=0?retry:1;
  }
  if(!handedOverResident.isEmpty())notifyLauncherNotice(putgd::strings::resident::handover::start_failed_title(),putgd::strings::resident::handover::start_failed_body(listening.error.message.isEmpty()?listening.error.code:listening.error.message),true);
  else launcherError(listening.error.code);
  return 1;
 }
 // This process now owns the session: open its persistent log (#74) and the
 // running marker. Helpers inherit QT_FORCE_STDERR_LOGGING, so their Qt
 // warnings reach the stderr pipe the resident collects instead of the journal.
 // Host programs it starts get the value it had (#326).
 putgd::host::keep("QT_FORCE_STDERR_LOGGING");
 qputenv("QT_FORCE_STDERR_LOGGING","1");
 const auto stateRoot=putgd::logging::stateRoot();
 putgd::logging::open(stateRoot+"/logs",{settings.snapshot().logDays,settings.snapshot().logBytes},"putgd");
 putgd::RunMarker::begin(stateRoot,putgd::buildVersion());
 // The crash handler (#124) writes this resident's record to running.crash;
 // the next start turns it into a log record. Modules loaded after startup
 // (the S3 module, Qt plugins) join its map once the session has settled.
#ifdef Q_OS_LINUX
 putgd::crash::setOutput(putgd::RunMarker::crashOutput());
 QTimer::singleShot(15000,&app,[]{putgd::crash::refreshModules();});
#endif
 // #2134: false-alarm reports beside the logs, under the same retention.
 // Static: a report still being written on a worker at exit keeps its folder object.
 static putgd::FalseAlarmReports falseAlarms(stateRoot+"/false-alarms");operations.setFalseAlarmReports(&falseAlarms);
 putgd::LogService logService(settings,stateRoot);logService.setFalseAlarmReports(&falseAlarms);logService.apply();
 putgd::DiagnosticsBundles bundles(operations,stateRoot);server.setDiagnosticsBundles(&bundles);
 // The daily update check runs putgd-cli as a child (#293); this process never loads TLS for it.
 putgd::UpdateService updates(settings,stateRoot,QDir(QCoreApplication::applicationDirPath()).filePath("putgd-cli"));server.setUpdateService(&updates);
 // The anonymous version count, once a day through the same child; off in Settings, at build time or with PUTGD_VERSION_COUNT=0.
 putgd::VersionCountService versionCount(settings,stateRoot,QDir(QCoreApplication::applicationDirPath()).filePath("putgd-cli"),olderInstall);
 updates.setVersionCountStatus([&versionCount]{return versionCount.status();});
 // On-demand PaddleOCR model downloads run in putgd-cli (#2364); resident never loads QtNetwork or ORT.
 putgd::OcrModelService ocrModels(settings,QDir(QCoreApplication::applicationDirPath()).filePath("putgd-cli"));
 operations.setOcrModelService(&ocrModels);server.setOcrModelService(&ocrModels);
 QJsonObject portalStatus;
 QObject::connect(&app,&QCoreApplication::aboutToQuit,&logService,[]{putgd::logging::info(putgd::logApp(),"Resident stopping");});
#ifdef PUTGD_NATIVE_X11
 if(coreNative) {
  const auto bind=[&] {coreNative->bindShortcuts(bindings());};
  bind();QObject::connect(&settings,&putgd::SettingsService::accepted,&app,bind);
 }
 if(native) {
  const auto bind=[&] {native->bindShortcuts(bindings());};
  bind();QObject::connect(&settings,&putgd::SettingsService::accepted,&app,bind);
 }
#endif
 if(bindSource){bindSource();QObject::connect(&settings,&putgd::SettingsService::accepted,&app,bindSource);}
 putgd::SetupService* setupPtr=nullptr;
 auto testStorage=[&](const QString& profileId,const QJsonObject& profile,std::optional<putgd::Credentials> overrideCredentials,std::function<void(putgd::Error)> reply) {
  const auto provider=profile["provider"].toString();
  if(provider!="s3"&&provider!="backblaze-b2"&&provider!=putgd::r2::providerId&&provider!=putgd::gcs::providerId){reply({"test_unsupported",putgd::strings::resident::main::destination_doesnt_support_connection_tests(),{}});return;}
  const putgd::Destination destination{provider,profileId,settings.revision(),profile["settings"].toObject(),profile["credentials"].toObject()};
  // Journal recovery first takes the journal lock and rewrites earlier tests' journals without
  // signed links (#1680). A History database recovery can't finish doesn't hold tests back.
  // A test that never reached the provider leaves the last check as it was (#1692).
  if(!operations.destinationTestsReady()){auto error=operations.notReadyError();error.details["notAttempted"]=true;reply(error);return;}
  const auto path=dataRoot+"/destination-tests/"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".json";
  // The storage test journal boundary (#1680): whatever the worker sends, and whatever its
  // receipts say they are, no storage test journal keeps a link's query. The Custom uploader's
  // test writes its journal on its own path below.
  auto trail=std::make_shared<putgd::DestinationTestTrail>();
  auto checkpoint=[path,trail](const QJsonObject& data,std::function<void(putgd::Error)> ack){
   const auto written=putgd::withoutSignedTestLinks(data);
   auto error=checkpointFile(path,written);
   // Only a checkpoint on disk counts as acknowledged (#1690).
   if(!error)trail->record(written);
   ack(error);
  };
  auto finished=[path,trail,reply](QJsonObject result,putgd::Error error){
   // A test refused before it recorded or sent anything leaves no journal and the last check (#1692).
   if(result.isEmpty()&&error.details.value("notAttempted").toBool()){reply(error);return;}
   // A worker that ended mid-test sent no outcome: each step keeps what its own checkpoints show,
   // and one they don't show finished is unknown, never nothing (#1690).
   result=trail->completed(result);
   auto journalError=checkpointFile(path,putgd::withoutSignedTestLinks({{"schemaVersion",1},{"phase","finished"},{"result",result},{"error",error.toJson()}}));
   if(!error&&journalError)error=journalError;
   if(!error&&(!result["publicReachable"].toBool()||!QStringList{"removed","missing"}.contains(result["cleanupStatus"].toString())))error={"destination_test_incomplete",putgd::strings::resident::main::the_test_file_may_not(),{}};
   reply(error);
  };
  if(provider=="s3"){s3->testDestination(destination,checkpoint,finished,std::move(overrideCredentials));return;}
  if(provider==putgd::r2::providerId){r2->testDestination(destination,checkpoint,finished,std::move(overrideCredentials));return;}
  if(provider==putgd::gcs::providerId){
   const auto cancellation=setupPtr?setupPtr->cancellation(profileId,QStringLiteral("testDestination")):std::shared_ptr<std::atomic_bool>{};
   operations.background([gcs,destination,checkpoint,cancellation,overrideCredentials=std::move(overrideCredentials)](putgd::Error& error){
    QJsonObject out;gcs->testDestination(destination,checkpoint,[&](QJsonObject result,putgd::Error e){out=result;error=e;},cancellation,overrideCredentials);return out;
   },[finished](putgd::Error error,QJsonObject result){finished(result,error);});
   return;
  }
  // The B2 helper call blocks; it runs on an operations worker, never this thread (#282).
  operations.background([b2,destination,checkpoint,overrideCredentials=std::move(overrideCredentials)](putgd::Error& error){
   QJsonObject out;b2->testDestination(destination,checkpoint,[&](QJsonObject result,putgd::Error e){out=result;error=e;},overrideCredentials);return out;
  },[finished](putgd::Error error,QJsonObject result){finished(result,error);});
 };
 auto tester=[&](const QString& profileId,const QJsonObject& profile,std::function<void(putgd::Error)> reply) {
  testStorage(profileId,profile,std::nullopt,std::move(reply));
 };
 QJsonObject loginStatus,fileManagerStatus,encryptedEntryStatus,commandLineToolsStatus;
 // Each destination's last check (#1692): what a Test found, new credentials, and what
 // uploads found, kept in the data folder so Settings shows it after a restart.
 putgd::DestinationStatus destinationStatus(dataRoot+"/destination-status.json",settings);
 // The destinations whose keys a session-mode check would outlive: the ones SetupService stores keys for.
 destinationStatus.setUsesCredentials([](const QJsonObject& profile){QStringList names;return putgd::SetupService::storesKeys(profile)||profile["provider"]==putgd::gcs::providerId||profile["provider"]==putgd::gdrive::providerId||profile["provider"]==putgd::dropbox::providerId||putgd::catbox::usesUserhash(profile["provider"].toString(),profile["settings"].toObject())||(!putgd::http::namedCredentials(profile,{},&names)&&!names.isEmpty());});
 // #2118: an SFTP destination's checks are the session's only while the session holds its password or passphrase.
 destinationStatus.setHoldsSessionSecret([&credentials](const QString& profileId,const QJsonObject& profile){
  const auto held=credentials.cached(profileId,profile["credentials"].toObject());
  return held&&(!held->values.value(putgd::sftp::passwordKey()).isEmpty()||!held->values.value(putgd::sftp::passphraseKey()).isEmpty());});
 destinationStatus.load();destinationStatus.prune();destinationStatus.follow(operations);
 credentials.setKeychainKnown([&destinationStatus](const QString& reference){return destinationStatus.keychainSaved(reference);});
 server.setDestinationStatus(&destinationStatus);
 putgd::SetupService setup(settings,credentials,tester);
 setupPtr=&setup;
 setup.setDestinationStatus(&destinationStatus);
 QObject::connect(&setup,&putgd::SetupService::changed,&errorLog,[&setup,&errorLog](const QString& id){
  setup.inspect(id,[guard=QPointer<putgd::ErrorLog>(&errorLog)](putgd::Error error,QJsonObject job){if(guard&&!error)guard->setupFinished(job);});
 });
 const auto testOverrideCredentials=[](const QJsonObject& input)->std::optional<putgd::Credentials>{
  if(input.isEmpty())return std::nullopt;
  putgd::Credentials value;
  value.generation=putgd::nextEphemeralCredentialGeneration();
  if(input.contains("values")){
   const auto values=input["values"].toObject();
   for(auto it=values.begin();it!=values.end();++it)value.values.insert(it.key(),it.value().toString());
   return value;
  }
  value.accessKey=input["accessKey"].toString();
  value.secretKey=input["secretKey"].toString();
  value.sessionToken=input["sessionToken"].toString();
  return value;
 };
 const auto providerSetup=[&](const QString& kind,const putgd::Destination& destination,const QJsonObject& input,putgd::JsonReply reply,std::function<void(QJsonObject)> event){
  // Nextcloud and WebDAV (#1872): sign-in, sign-out, account and folder steps, and a Test whose
  // result (warnings, the account) comes back with it. Share tokens never reach its journal.
  if(putgd::dav::isDav(destination.providerId)){
   const auto dav=destination.providerId==putgd::dav::nextcloudId?nextcloud:webdav;
   // A sign-in or a binding is kept only while the destination still exists with the server it was for.
   const auto current=[&settings](const putgd::Destination& d){const auto p=settings.snapshot().profiles.value(d.profileId);const auto s=p["settings"].toObject();return p["provider"]==d.providerId&&s["server"]==d.settings["server"]&&s["address"]==d.settings["address"]&&p["credentials"].toObject()==d.credentialReference;};
   const putgd::DavProvider::Background background=[&operations](auto work,auto done){operations.background(std::move(work),std::move(done));};
   if(kind!="testDestination"){dav->setup(kind,destination,input,background,std::move(reply),std::move(event),setup.cancellation(destination.profileId,kind),current);return;}
   // Journal recovery first, as for S3, B2 and R2: a test that never reached the provider leaves the last check as it was.
   if(!operations.destinationTestsReady()){auto error=operations.notReadyError();error.details["notAttempted"]=true;reply(error,{});return;}
   const auto path=dataRoot+"/destination-tests/"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".json";
   auto trail=std::make_shared<putgd::DestinationTestTrail>();
   auto checkpoint=[path,trail](const QJsonObject& data,std::function<void(putgd::Error)> ack){
    // A share link's token is a secret in its path: no journal keeps one (#1872).
    const auto written=putgd::dav::redactShareTokensIn(QJsonValue(putgd::withoutSignedTestLinks(data))).toObject();auto error=checkpointFile(path,written);if(!error)trail->record(written);ack(error);
   };
   const auto overrideCreds=testOverrideCredentials(input);
   auto runDavTest=[&operations,dav,destination,checkpoint,path,trail,overrideCreds,reply=std::move(reply)](putgd::Error bound)mutable{
    if(bound){reply(bound,{});return;}
    operations.background([dav,destination,checkpoint,overrideCreds](putgd::Error& error){
     QJsonObject out;dav->testDestination(destination,checkpoint,[&](QJsonObject result,putgd::Error e){out=result;error=e;},overrideCreds);return out;
    },[path,trail,reply=std::move(reply)](putgd::Error error,QJsonObject result){
     result=trail->completed(result);
     auto journalError=checkpointFile(path,putgd::dav::redactShareTokensIn(QJsonValue(putgd::withoutSignedTestLinks({{"schemaVersion",1},{"phase","finished"},{"result",result},{"error",error.toJson()}}))).toObject());
     if(!error&&journalError)error=journalError;
     if(!error&&(!result["publicReachable"].toBool()||!QStringList{"removed","missing"}.contains(result["cleanupStatus"].toString())))error={"destination_test_incomplete",putgd::strings::resident::main::the_test_file_may_not(),{}};
     reply(error,result);
    });
   };
   // An app password stored by hand is bound to its account first, as an inspection does; ephemeral typed credentials inspect in memory without saving.
   if(overrideCreds)runDavTest({});
   else dav->bindThen(destination,background,current,std::move(runDavTest));
   return;
  }
  if(kind=="testDestination"&&(destination.providerId=="s3"||destination.providerId=="backblaze-b2"||destination.providerId==putgd::r2::providerId||destination.providerId==putgd::gcs::providerId)){
   const QJsonObject profile{{"provider",destination.providerId},{"settings",destination.settings},{"credentials",destination.credentialReference}};
   testStorage(destination.profileId,profile,testOverrideCredentials(input),[reply=std::move(reply)](putgd::Error error){reply(error,{});});return;
  }
  // Uguu: the test uploads nothing (a file put.gd can't delete again); it asks the server's
  // upload route for Uguu's own "no file" answer. Its journal says so.
  if(kind=="testDestination"&&destination.providerId==putgd::uguu::providerId){
   const auto path=dataRoot+"/destination-tests/"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".json";
   operations.background([uguu,destination](putgd::Error& error){
    QJsonObject out;uguu->testDestination(destination,[&](QJsonObject result,putgd::Error e){out=result;error=e;});return out;
   },[path,reply=std::move(reply)](putgd::Error error,QJsonObject result){
    auto journalError=checkpointFile(path,{{"schemaVersion",1},{"phase","finished"},{"result",result},{"error",error.toJson()}});
    if(!error&&journalError)error=journalError;
    reply(error,result);
   });
   return;
  }
  // A custom uploader's test says what it did: the link it got and whether the
  // server offered deletion (#1361). The helper call blocks, so it runs on a worker.
  if(kind=="testDestination"&&destination.providerId==putgd::http::providerId){
   const auto path=dataRoot+"/destination-tests/"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".json";
   auto trail=std::make_shared<putgd::DestinationTestTrail>();
   auto checkpoint=[path,trail](const QJsonObject& data,std::function<void(putgd::Error)> ack){
    auto error=checkpointFile(path,data);
    // Only a checkpoint on disk counts (#1690).
    if(!error)trail->record(data);
    ack(error);
   };
   const auto overrideCreds=testOverrideCredentials(input);
   operations.background([http,destination,checkpoint,overrideCreds](putgd::Error& error){
    QJsonObject out;http->testDestination(destination,checkpoint,[&](QJsonObject result,putgd::Error e){out=result;error=e;},overrideCreds);return out;
   },[path,trail,reply=std::move(reply)](putgd::Error error,QJsonObject result){
    result=trail->completed(result);
    auto journalError=checkpointFile(path,{{"schemaVersion",1},{"phase","finished"},{"result",result},{"error",error.toJson()}});
    if(!error&&journalError)error=journalError;
    reply(error,result);
   });
   return;
  }
  // Catbox and Litterbox: the test uploads nothing (a host put.gd can't always clean up),
  // so it only checks that the service answers and the userhash's shape. Its journal says so.
  if(kind=="testDestination"&&putgd::catbox::isCatboxFamily(destination.providerId)){
   const auto host=destination.providerId==putgd::catbox::catboxId?catboxHost:litterboxHost;
   const auto path=dataRoot+"/destination-tests/"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".json";
   const auto overrideCreds=testOverrideCredentials(input);
   operations.background([host,destination,overrideCreds](putgd::Error& error){
    QJsonObject out;host->testDestination(destination,[&](QJsonObject result,putgd::Error e){out=result;error=e;},overrideCreds);return out;
   },[path,reply=std::move(reply)](putgd::Error error,QJsonObject result){
    auto journalError=checkpointFile(path,{{"schemaVersion",1},{"phase","finished"},{"result",result},{"error",error.toJson()}});
    if(!error&&journalError)error=journalError;
    reply(error,result);
   });
   return;
  }
  // SFTP (#1871): its test writes its own journal, as the custom uploader's does; Settings and
  // agents also resolve the connection, trust a host key and create the folder. Each blocks on a worker.
  if(destination.providerId==putgd::sftp::providerId){
   if(kind=="testDestination"){
    const auto path=dataRoot+"/destination-tests/"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".json";
    auto checkpoint=[path](const QJsonObject& data,std::function<void(putgd::Error)> ack){ack(checkpointFile(path,data));};
    const auto overrideCreds=testOverrideCredentials(input);
    operations.background([sftp,destination,checkpoint,event,overrideCreds](putgd::Error& error){
     QJsonObject out;sftp->testDestination(destination,checkpoint,[&](QJsonObject result,putgd::Error e){out=result;error=e;},[event](const QString& message){event({{"event","notice"},{"message",message}});},overrideCreds);return out;
    },[path,reply=std::move(reply)](putgd::Error error,QJsonObject result){
     auto journalError=checkpointFile(path,{{"schemaVersion",1},{"phase","finished"},{"result",result},{"error",error.toJson()}});
     if(!error&&journalError)error=journalError;
     reply(error,result);
    });
    return;
   }
   if(kind=="trustHostKey"){
    // The resident records the trusted key in the destination itself, only while the configuration is
    // still the one the trust began with; the record changes its check, so an earlier Test no longer vouches.
    operations.background([sftp,kind,destination,input](putgd::Error& error){return sftp->setup(kind,destination,input,error);},
     [&settings,destination,reply=std::move(reply)](putgd::Error error,QJsonObject result){
      if(error){reply(error,result);return;}
      auto document=settings.document();auto profiles=document["profiles"].toArray();bool found=false;
      for(qsizetype i=0;i<profiles.size();++i){auto p=profiles[i].toObject();if(p["id"]!=destination.profileId||p["provider"]!=putgd::sftp::providerId)continue;auto s=p["settings"].toObject();s["hostKeyFingerprint"]=result["fingerprint"];p["settings"]=s;profiles[i]=p;found=true;}
      if(!found){reply({"profile_not_found",putgd::strings::resident::main::the_destination_was_removed_its(),{}},result);return;}
      document["profiles"]=profiles;
      settings.saveAsync(document,destination.profileRevision,[reply,result](putgd::Result saved){
       if(saved.error){auto e=saved.error;e.message=putgd::strings::resident::main::host_key_not_saved(e.message);reply(e,result);return;}
       reply({},result);
      });
     });
    return;
   }
   operations.background([sftp,kind,destination,input](putgd::Error& error){return sftp->setup(kind,destination,input,error);},std::move(reply));
   return;
  }
  if(destination.providerId==putgd::gdrive::providerId){
   const auto current=[&settings](const putgd::Destination& d){
    const auto p=settings.snapshot().profiles.value(d.profileId);
    const auto s=p["settings"].toObject();
    return p["provider"]==d.providerId&&s["apiUrl"]==d.settings["apiUrl"]&&p["credentials"].toObject()==d.credentialReference;
   };
   const putgd::GDriveProvider::SharedGrantCheck sharesGrant=[&settings,&credentials](const QString& profileId,const QString& accountId,const QString& clientId){
    if(accountId.isEmpty())return false;
    const auto profiles=settings.snapshot().profiles;
    for(auto it=profiles.cbegin();it!=profiles.cend();++it){
     if(it.key()==profileId||it.value()["provider"]!=putgd::gdrive::providerId)continue;
     const QString savedAccount=it.value()["settings"].toObject()["accountId"].toString();
     const auto otherCred=credentials.cached(it.key(),it.value()["credentials"].toObject());
     if(otherCred){
      const auto otherSession=putgd::gdrive::parseOAuthSessionJson(otherCred->values.value(putgd::gdrive::oauthSessionKey()));
      if(otherSession){
       if(otherSession->accountId==accountId&&(clientId.isEmpty()||otherSession->clientId==clientId))return true;
       continue;
      }
      if(savedAccount==accountId)return true;
      continue;
     }
     if(savedAccount==accountId)return true; // Conservatively preserve grant if other destination's credentials aren't loaded.
    }
    return false;
   };
   const putgd::GDriveProvider::SharedReferenceCheck sharesReference=[&settings](const QString& profileId,const QJsonObject& ref){
    if(ref["mode"].toString()!="keychain"||ref["reference"].toString().isEmpty())return false;
    const auto target=ref["reference"].toString();
    const auto profiles=settings.snapshot().profiles;
    for(auto it=profiles.cbegin();it!=profiles.cend();++it){
     if(it.key()==profileId)continue;
     const auto otherRef=it.value()["credentials"].toObject();
     if(otherRef["mode"].toString()=="keychain"&&otherRef["reference"].toString()==target)return true;
    }
    return false;
   };
   const putgd::GDriveProvider::DetachReference detachReference=[&settings,expectedApiUrl=destination.settings["apiUrl"]](const QString& profileId,const QJsonObject& expectedRef,const QJsonObject& newRef) -> putgd::Result {
    auto doc=settings.document();
    const auto rev=settings.revision();
    if(auto err=putgd::GDriveProvider::detachProfileInDocument(doc,profileId,expectedRef,expectedApiUrl,newRef))return {err,false,false};
    return settings.save(doc,rev);
   };
   const putgd::GDriveProvider::Background background=[&operations](auto work,auto done){operations.background(std::move(work),std::move(done));};
   if(kind!="testDestination"){
    gdrive->setup(kind,destination,input,background,std::move(reply),std::move(event),setup.cancellation(destination.profileId,kind),current,sharesGrant,sharesReference,detachReference);
    return;
   }
   if(!operations.destinationTestsReady()){auto error=operations.notReadyError();error.details["notAttempted"]=true;reply(error,{});return;}
   if(const auto overrideCreds=testOverrideCredentials(input)){
    const auto typedClient=overrideCreds->values.value(putgd::gdrive::oauthClientKey()).trimmed();
    const auto session=putgd::gdrive::parseOAuthSessionJson(overrideCreds->values.value(putgd::gdrive::oauthSessionKey()));
    if(!typedClient.isEmpty()&&session){
     const bool allowLoopback=putgd::gdrive::isLoopbackUrl(destination.settings["apiUrl"].toString());
     putgd::Error parseErr;
     const auto parsed=putgd::gdrive::parseOAuthClientJson(typedClient,allowLoopback,&parseErr);
     if(!parsed){reply(parseErr,{});return;}
     if(parsed->clientId!=session->clientId){reply({"credential_setup_required",putgd::strings::resident::setup_service::test_gdrive_client_mismatch(),{{"reason","binding"}}},{});return;}
    }
   }
   const auto path=dataRoot+"/destination-tests/"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".json";
   auto trail=std::make_shared<putgd::DestinationTestTrail>();
   auto checkpoint=[path,trail](const QJsonObject& data,std::function<void(putgd::Error)> ack){
    const auto written=putgd::gdrive::redactSensitiveTestFields(QJsonValue(putgd::withoutSignedTestLinks(data))).toObject();
    auto error=checkpointFile(path,written);if(!error)trail->record(written);ack(error);
   };
   const auto cancellation=setup.cancellation(destination.profileId,QStringLiteral("testDestination"));
   operations.background([gdrive,destination,checkpoint,cancellation](putgd::Error& error){
    QJsonObject out;gdrive->testDestination(destination,checkpoint,[&](QJsonObject result,putgd::Error e){out=result;error=e;},cancellation);return out;
   },[path,trail,cancellation,reply=std::move(reply)](putgd::Error error,QJsonObject result){
    result=trail->completed(result);
    auto journalError=checkpointFile(path,putgd::gdrive::redactSensitiveTestFields(QJsonValue(putgd::withoutSignedTestLinks({{"schemaVersion",1},{"phase","finished"},{"result",result},{"error",error.toJson()}}))).toObject());
    if(!error&&journalError)error=journalError;
    const auto resumable=result["resumable"].toObject();
    const bool resumableOk=resumable["start"].toString()==QLatin1String("ok")&&resumable["cancel"].toString()==QLatin1String("ok");
    if(!error&&(cancellation&&cancellation->load()))
     error={"cancelled",putgd::strings::resident::main::the_destination_test_was_cancelled(),{}};
    if(!error&&(!result["publicReachable"].toBool()||!QStringList{"removed","missing"}.contains(result["cleanupStatus"].toString())||!resumableOk))
     error={"destination_test_incomplete",putgd::strings::resident::main::drive_test_warning(),{}};
    reply(error,result);
   });
   return;
  }
  if(destination.providerId==putgd::dropbox::providerId){
   const auto current=[&settings](const putgd::Destination& d){
    const auto p=settings.snapshot().profiles.value(d.profileId);
    const auto s=p["settings"].toObject();
    return p["provider"]==d.providerId&&s["apiUrl"]==d.settings["apiUrl"]&&p["credentials"].toObject()==d.credentialReference;
   };
   const putgd::DropboxProvider::SharedGrantCheck sharesGrant=[&settings,&credentials](const QString& profileId,const QString& accountId,const QString& appKey){
    const auto profiles=settings.snapshot().profiles;
    for(auto it=profiles.cbegin();it!=profiles.cend();++it){
     if(it.key()==profileId||it.value()["provider"]!=putgd::dropbox::providerId)continue;
     const QString savedAccount=it.value()["settings"].toObject()["accountId"].toString();
     const auto otherCred=credentials.cached(it.key(),it.value()["credentials"].toObject());
     if(accountId.isEmpty()){
      if(otherCred){
       const auto otherSession=putgd::dropbox::parseOAuthSessionJson(otherCred->values.value(putgd::dropbox::oauthSessionKey()));
       if(otherSession&&(appKey.isEmpty()||otherSession->appKey==appKey))return true;
       continue;
      }
      if(!savedAccount.isEmpty())return true;
      continue;
     }
     if(otherCred){
      const auto otherSession=putgd::dropbox::parseOAuthSessionJson(otherCred->values.value(putgd::dropbox::oauthSessionKey()));
      if(otherSession){
       if(otherSession->accountId==accountId&&(appKey.isEmpty()||otherSession->appKey==appKey))return true;
       continue;
      }
      if(savedAccount==accountId)return true;
      continue;
     }
     if(savedAccount==accountId)return true;
    }
    return false;
   };
   const putgd::DropboxProvider::SharedReferenceCheck sharesReference=[&settings](const QString& profileId,const QJsonObject& ref){
    if(ref["mode"].toString()!="keychain"||ref["reference"].toString().isEmpty())return false;
    const auto target=ref["reference"].toString();
    const auto profiles=settings.snapshot().profiles;
    for(auto it=profiles.cbegin();it!=profiles.cend();++it){
     if(it.key()==profileId)continue;
     const auto otherRef=it.value()["credentials"].toObject();
     if(otherRef["mode"].toString()=="keychain"&&otherRef["reference"].toString()==target)return true;
    }
    return false;
   };
   const putgd::DropboxProvider::DetachReference detachReference=[&settings,expectedApiUrl=destination.settings["apiUrl"]](const QString& profileId,const QJsonObject& expectedRef,const QJsonObject& newRef) -> putgd::Result {
    auto doc=settings.document();
    const auto rev=settings.revision();
    if(auto err=putgd::DropboxProvider::detachProfileInDocument(doc,profileId,expectedRef,expectedApiUrl,newRef))return {err,false,false};
    return settings.save(doc,rev);
   };
   const putgd::DropboxProvider::Background background=[&operations](auto work,auto done){operations.background(std::move(work),std::move(done));};
   if(kind!="testDestination"){
    dropbox->setup(kind,destination,input,background,std::move(reply),std::move(event),setup.cancellation(destination.profileId,kind),current,sharesGrant,sharesReference,detachReference);
    return;
   }
   if(!operations.destinationTestsReady()){auto error=operations.notReadyError();error.details["notAttempted"]=true;reply(error,{});return;}
   if(const auto overrideCreds=testOverrideCredentials(input)){
    const auto typedAppKey=overrideCreds->values.value(putgd::dropbox::appKeyKey()).trimmed();
    const auto session=putgd::dropbox::parseOAuthSessionJson(overrideCreds->values.value(putgd::dropbox::oauthSessionKey()));
    if(!typedAppKey.isEmpty()&&session&&typedAppKey!=session->appKey){
     reply({"credential_setup_required",putgd::strings::resident::setup_service::test_dropbox_app_key_mismatch(),{{"reason","binding"}}},{});return;
    }
   }
   const auto path=dataRoot+"/destination-tests/"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".json";
   auto trail=std::make_shared<putgd::DestinationTestTrail>();
   auto checkpoint=[path,trail](const QJsonObject& data,std::function<void(putgd::Error)> ack){
    const auto written=putgd::dropbox::redactSensitiveTestFields(QJsonValue(putgd::withoutSignedTestLinks(data))).toObject();
    auto error=checkpointFile(path,written);if(!error)trail->record(written);ack(error);
   };
   const auto cancellation=setup.cancellation(destination.profileId,QStringLiteral("testDestination"));
   operations.background([dropbox,destination,checkpoint,cancellation](putgd::Error& error){
    QJsonObject out;dropbox->testDestination(destination,checkpoint,[&](QJsonObject result,putgd::Error e){out=result;error=e;},cancellation);return out;
   },[path,trail,cancellation,reply=std::move(reply)](putgd::Error error,QJsonObject result){
    result=trail->completed(result);
    auto journalError=checkpointFile(path,putgd::dropbox::redactSensitiveTestFields(QJsonValue(putgd::withoutSignedTestLinks({{"schemaVersion",1},{"phase","finished"},{"result",result},{"error",error.toJson()}}))).toObject());
    if(!error&&journalError)error=journalError;
    if(!error&&(cancellation&&cancellation->load()))
     error={"cancelled",putgd::strings::resident::main::the_destination_test_was_cancelled(),{}};
    if(!error&&(!result["publicReachable"].toBool()||!QStringList{"removed","missing"}.contains(result["cleanupStatus"].toString())||result["shareCleanupStatus"].toString()==QLatin1String("unconfirmed")))
     error={"destination_test_incomplete",putgd::strings::resident::main::dropbox_test_warning(),{}};
    reply(error,result);
   });
   return;
  }
  // Imgur: Test uploads a synthetic image, fetches its link back and deletes it and its album;
  // inspectAccount opens the page without uploading; connectAccount opens a visible window to sign in
  // (its own Sign in), and signOut deletes the destination's browser profile.
  if(destination.providerId==putgd::imgur::providerId){
   const auto path=dataRoot+"/destination-tests/"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".json";
   const auto cancellation=setup.cancellation(destination.profileId,kind);
   if(kind=="testDestination"&&!operations.destinationTestsReady()){auto error=operations.notReadyError();error.details["notAttempted"]=true;reply(error,{});return;}
   if(!QStringList{"testDestination","inspectAccount","connectAccount","signOut"}.contains(kind)){reply({"setup_unsupported",putgd::strings::resident::main::imgur_has_no_setup_step(),{}},{});return;}
   operations.background([imgur,kind,destination,cancellation](putgd::Error& error){
    QJsonObject out;const auto take=[&](QJsonObject result,putgd::Error e){out=result;error=e;};
    if(kind=="testDestination")imgur->testUpload(destination,take);
    else if(kind=="inspectAccount"){imgur->testDestination(destination,take);QJsonObject found;putgd::Error ignored;imgur->detectBrowsers([&](QJsonObject r,putgd::Error e){found=r;ignored=e;});out["browsers"]=found.value("browsers");}
    else if(kind=="connectAccount")imgur->signIn(destination,cancellation,take);
    else imgur->signOut(destination,take);
    return out;
   },[path,kind,reply=std::move(reply)](putgd::Error error,QJsonObject result){
    // The journal keeps what the test found; the image's delete keys are never in it.
    if(kind=="testDestination"){auto journalError=checkpointFile(path,{{"schemaVersion",1},{"phase","finished"},{"result",result},{"error",error.toJson()}});if(!error&&journalError)error=journalError;}
    if(kind=="testDestination"&&!error&&(!result.value("uploaded").toBool()||result.value("linkAfterDelete").toString()!="missing"))
     error={"destination_test_incomplete",putgd::strings::resident::main::the_test_image_may_not(),{}};
    reply(error,result);
   });
   return;
  }
  if(destination.providerId!="proton-drive"){reply({"setup_unsupported",putgd::strings::resident::main::provider_has_no_account_setup(),{}},{});return;}
  const auto method=kind=="connectAccount"?QString("connect"):kind=="storeSharePassword"?QString("storeSharePassword"):kind;
  operations.background([proton,method,destination,input,event](putgd::Error& error){return proton->setup(method,destination,input,error,event);},std::move(reply));
 };
 setup.setProviderSetup(providerSetup);
 // Encrypted links (#2079): a passed Test also checks the destination serves an encrypted page as a
 // page, on a worker; the record ties the result to the connection the test checked.
 setup.setEncryptChecker([&operations,&providers,&destinationStatus,&settings,stateRoot](const QString& profileId,const QJsonObject& profile,std::shared_ptr<std::atomic_bool> cancelled,std::function<void(QJsonObject)> done){
  auto provider=providers.find(profile["provider"].toString());
  // The revision the request carries, as every other request does: workers refuse one without it.
  const auto destination=putgd::encryptCheckDestination(profileId,profile,settings.revision());
  if(!provider||!provider->capabilities(destination).encryptUnavailable.isEmpty()){
   const auto reason=provider?provider->capabilities(destination).encryptUnavailable:putgd::strings::resident::failure::destination_unavailable();
   destinationStatus.encryptChecked(profileId,putgd::destinationcheck::fingerprint(profile),false,reason);
   done({{"state","unsupported"},{"reason",reason}});return;
  }
  const auto fingerprint=putgd::destinationcheck::fingerprint(profile);
  const auto revision=destinationStatus.credentialRevision(profileId);
  const auto cli=QDir(QCoreApplication::applicationDirPath()).filePath("putgd-cli");
  operations.background([provider,destination,stateRoot,cli,cancelled](putgd::Error&){return putgd::runEncryptCheck(*provider,destination,stateRoot+"/encrypt-check",cli,cancelled);},
   [&destinationStatus,profileId,fingerprint,revision,done,cancelled](putgd::Error,QJsonObject encrypt){
    // A cancelled check records nothing, and neither does one that ran while new keys were stored.
    if(destinationStatus.credentialRevision(profileId)!=revision){done({{"state","untested"},{"reason",putgd::strings::resident::main::credentials_were_stored_during_the()}});return;}
    if(!(cancelled&&cancelled->load()))destinationStatus.encryptChecked(profileId,fingerprint,encrypt["state"]=="passed",encrypt["reason"].toString());
    done(encrypt);
   });
 });
 operations.setEncryptHooks([&destinationStatus](const QString& profileId,const QJsonObject& profile){return destinationStatus.encryptCheckFor(profileId,putgd::destinationcheck::fingerprint(profile));},
  [&credentials](const QString& profileId,const QJsonObject& profile)->QString{
   const auto reference=profile.value("encrypt").toObject().value("passphraseCredentials").toObject();
   if(reference.isEmpty())return {};
   const auto cached=credentials.cached(putgd::encryptPassphraseId(profileId),reference);
   return cached?cached->values.value("passphrase"):QString();
  });
 setup.setNamedCredentials([](const QJsonObject& profile,const QMap<QString,QString>& values,QStringList* names){return profile["provider"]==putgd::sftp::providerId?putgd::sftp::namedCredentials(profile,values,names):profile["provider"]==putgd::gcs::providerId?putgd::gcs::namedCredentials(profile,values,names):profile["provider"]==putgd::gdrive::providerId?putgd::gdrive::namedCredentials(profile,values,names):profile["provider"]==putgd::dropbox::providerId?putgd::dropbox::namedCredentials(profile,values,names):putgd::catbox::isCatboxFamily(profile["provider"].toString())?putgd::catbox::namedCredentials(profile,values,names):putgd::http::namedCredentials(profile,values,names);});
 setup.setCredentialBinding([](const QJsonObject& profile){const auto provider=profile["provider"].toString();return putgd::dav::isDav(provider)?putgd::dav::binding(profile["settings"].toObject(),provider):QString();});
 server.setSetupService(&setup);
 server.setUploaderImport([&settings,&credentials](const QJsonObject& params,putgd::JsonReply reply){putgd::http::importUploaderFile(settings,credentials,params,std::move(reply));});
 // A diagnostics package uploads only to a destination whose Test connection
 // passes now, with the credentials already loaded (#123).
 // A Test connection that passes in Settings clears an earlier failed upload's block.
 QObject::connect(&setup,&putgd::SetupService::changed,&bundles,[&setup,&bundles](const QString& id){
  setup.inspect(id,[&bundles](putgd::Error error,QJsonObject job){
   if(!error&&job["kind"]=="testDestination"&&job["state"]=="completed"&&!job["result"].toObject()["ephemeralCredentials"].toBool())bundles.destinationTested(job["profileId"].toString());
  });
 });
 // Through SetupService, so it takes the destination's one setup slot like any other Test (#1872).
 bundles.setDestinationTest([&settings,&setup](const QString& profileId,std::function<void(putgd::Error)> done){
  setup.start("testDestination",profileId,settings.revision(),{},[&setup,done](putgd::Error error,QJsonObject started){
   if(error){done(error);return;}
   const auto id=started["setupId"].toString();auto connection=std::make_shared<QMetaObject::Connection>();
   *connection=QObject::connect(&setup,&putgd::SetupService::changed,&setup,[&setup,id,done,connection](const QString& changed){
    if(changed!=id)return;
    setup.inspect(id,[done,connection](putgd::Error e,QJsonObject job){
     if(!e&&job["state"]=="running")return;
     QObject::disconnect(*connection);
     const auto failed=job["error"].toObject();
     done(e?e:putgd::Error{failed["code"].toString(),failed["message"].toString(),failed["details"].toObject()});
    });
   });
  });
 });
 // After the tray settles, read saved S3 credentials once so uploads work
 // without a manual Unlock; a locked keyring shows its own prompt here.
 // A resident started for a file-manager upload reads them at once, and the
 // upload waits until it has (#1105): it would otherwise reach the destination
 // with no credentials and fail.
 QTimer::singleShot(startedForUpload?0:3000,&setup,[&setup]{setup.unlockSavedCredentials();});
 // With a Proton destination configured, check its bundled runtime once in the background,
 // so the first upload does not wait for the hash of a 110 MB file.
 const auto prepareProton=[&settings,proton]{
  const auto profiles=settings.snapshot().profiles;
  if(std::any_of(profiles.cbegin(),profiles.cend(),[](const QJsonObject& profile){return profile["provider"]=="proton-drive";}))proton->prepare();
 };
 QTimer::singleShot(startedForUpload?0:3000,&app,prepareProton);QObject::connect(&settings,&putgd::SettingsService::accepted,&app,prepareProton);
 operations.setUploadGate([&setup]()->putgd::Error{return setup.savedCredentialsSettled()?putgd::Error{}:putgd::Error{"initializing",putgd::strings::resident::main::put_gd_is_reading_its(),{}};});
 const auto helperPath=QDir(QCoreApplication::applicationDirPath()).filePath("putgd-ui");
 bool recordingShortcut=false;
 putgd::UiProcessController ui(server.socketPath(),server.residentEpoch(),helperPath,putgd::validateUiState);
 ui.setPersonToken(server.personToken());
 ui.setShortcutRecordingHandler([&](bool active,std::function<void(putgd::Error)> reply){
  // Gate dispatch before asking native services to release their registrations.
  // The adapter acknowledgement, not this flag, makes capture safe to start.
  recordingShortcut=active;
#ifdef PUTGD_NATIVE_X11
  if(coreNative){coreNative->setShortcutRecording(active,std::move(reply));return;}
  if(native){native->setShortcutRecording(active,std::move(reply));return;}
#endif
#ifdef PUTGD_NATIVE_GNOME
  if(gnome){gnome->setShortcutRecording(active,std::move(reply));return;}
#endif
#ifdef PUTGD_NATIVE_KDE
  if(kde){kde->setShortcutRecording(active,std::move(reply));return;}
#endif
#ifdef PUTGD_NATIVE_BUDGIE
  if(budgie){budgie->setShortcutRecording(active,std::move(reply));return;}
#endif
#ifdef PUTGD_NATIVE_HYPRLAND
  if(hyprland){hyprland->setShortcutRecording(active,std::move(reply));return;}
#endif
  reply(active?putgd::Error{"shortcut_recording_unavailable",putgd::strings::resident::failure::hotkeys_unavailable(),{}}:putgd::Error{});
 });
 QObject::connect(&ui,&putgd::UiProcessController::helperPidChanged,&app,[&](qint64 pid){source->setUiProcess(pid);if(!pid)operations.requestHeapReclamation();});
 const auto refreshSettingsDiagnostics=[&]{ui.invalidate();};
#ifdef PUTGD_NATIVE_X11
 if(native)QObject::connect(native,&putgd::X11SourceAdapter::capabilitiesChanged,&ui,refreshSettingsDiagnostics);
 if(coreNative)QObject::connect(coreNative,&putgd::X11CoreSourceAdapter::capabilitiesChanged,&ui,refreshSettingsDiagnostics);
#endif
#ifdef PUTGD_NATIVE_GNOME
 if(gnome)QObject::connect(gnome,&putgd::GnomeAdapter::capabilitiesChanged,&ui,refreshSettingsDiagnostics);
 // A timed retry for an unavailable extension maps D-Bus pages again; releasing
 // them after it keeps the resident at its quiet size (#1187).
 if(gnome)QObject::connect(gnome,&putgd::GnomeAdapter::discoveryRetried,&operations,&putgd::OperationService::requestImagePageRelease);
#endif
#ifdef PUTGD_NATIVE_KDE
 if(kde)QObject::connect(kde,&putgd::KdeSourceAdapter::capabilitiesChanged,&ui,refreshSettingsDiagnostics);
 if(dataControl)QObject::connect(dataControl,&putgd::DataControlSourceAdapter::capabilitiesChanged,&ui,refreshSettingsDiagnostics);
#endif
#ifdef PUTGD_NATIVE_BUDGIE
 if(budgie)QObject::connect(budgie,&putgd::BudgieSourceAdapter::capabilitiesChanged,&ui,refreshSettingsDiagnostics);
#endif
#ifdef PUTGD_NATIVE_HYPRLAND
 if(hyprland)QObject::connect(hyprland,&putgd::HyprlandSourceAdapter::capabilitiesChanged,&ui,refreshSettingsDiagnostics);
#endif
 bool handingOver=false,handoverChecking=false;
 // Deletions stop first, before the UI helper is waited for: none is admitted from here
 // on, and running ones have their helpers killed (#1602).
 const auto quitApplication=[&]{handingOver=true;history.stopDeletions();ui.shutdown([&]{app.quit();});};
 QTimer startupRecovery,loginTrayGrace;startupRecovery.setSingleShot(true);startupRecovery.setTimerType(Qt::PreciseTimer);loginTrayGrace.setSingleShot(true);loginTrayGrace.setTimerType(Qt::PreciseTimer);
 // A window that refuses to open (a picker already open) says why in the tray, as the tray's other refusals do. A helper
 // that failed already reports through ui.failure below, and one that is stopping is put.gd quitting: neither repeats.
 putgd::TrayController tray(operations,[&](const QString& requested,const QString& activationToken){if(handingOver)return;startupRecovery.stop();
  ui.activate(requested,[&](putgd::Error error){const auto state=ui.status().value("state").toString();if(error&&state!="failed"&&state!="stopping")tray.notifyFailure(error);},activationToken);},quitApplication);
 // Native shortcuts use the tray feedback with selection-safe re-entry handling.
 const auto requested=[&tray,&recordingShortcut,&handingOver](const QString& action){if(!recordingShortcut&&!handingOver)tray.invokeShortcut(action);};
#ifdef PUTGD_NATIVE_X11
 if(coreNative||native)tray.setActivationTokens(&putgd::X11Shortcuts::activationToken);
 if(coreNative)QObject::connect(coreNative,&putgd::X11CoreSourceAdapter::actionRequested,&tray,requested);
 if(native)QObject::connect(native,&putgd::X11SourceAdapter::actionRequested,&tray,requested);
#endif
#ifdef PUTGD_NATIVE_GNOME
 if(gnome)QObject::connect(gnome,&putgd::GnomeAdapter::actionRequested,&tray,requested);
 if(gnome)QObject::connect(gnome,&putgd::GnomeAdapter::setupNotice,&tray,&putgd::TrayController::notifyDesktopSetup);
 if(gnome)gnome->setOwnNotificationIdsProvider([&tray]{return tray.openNotificationIds();});
 if(gnome)operations.setBannerGate([&tray](const QString& source,std::function<void()> ready){return tray.dismissOwnBannersForCapture(source,std::move(ready));});
#endif
#ifdef PUTGD_NATIVE_KDE
 if(kde)QObject::connect(kde,&putgd::KdeSourceAdapter::actionRequested,&tray,requested);
 if(kde)operations.setBannerGate([&tray](const QString& source,std::function<void()> ready){return tray.dismissOwnBannersForCapture(source,std::move(ready));});
#endif
#ifdef PUTGD_NATIVE_BUDGIE
 if(budgie)QObject::connect(budgie,&putgd::BudgieSourceAdapter::actionRequested,&tray,[&tray,&recordingShortcut,&handingOver,budgie](const QString& action){if(!recordingShortcut&&!handingOver)tray.invokeShortcut(action,budgie->lastShortcutActivationToken());});
 // Budgie's settings and rc.xml keep nothing of put.gd once it quits.
 if(budgie)QObject::connect(&app,&QCoreApplication::aboutToQuit,budgie,[budgie]{budgie->clearShortcuts();});
#endif
#ifdef PUTGD_NATIVE_HYPRLAND
 if(hyprland)tray.setActivationTokens(&putgd::hyprlandActivationToken,true);
 if(hyprland)QObject::connect(hyprland,&putgd::HyprlandSourceAdapter::actionRequested,&tray,requested);
 if(hyprland)operations.setBannerGate([&tray](const QString& source,std::function<void()> ready){return tray.dismissOwnBannersForCapture(source,std::move(ready));});
 // Runtime binds are put.gd's until it quits; a reload restores the desktop's own.
 if(hyprland)QObject::connect(&app,&QCoreApplication::aboutToQuit,hyprland,[hyprland]{hyprland->clearShortcuts();});
#endif
 server.setUiQuit(quitApplication);
 // AppImage handover (#2976): snapshot this resident's AppImage identity once at
 // startup and keep every busy probe in one central table.
 putgd::handover::RunningAppImage runningAppImage;
 {
  const auto build=putgd::update::build(QJsonDocument::fromJson(putgd::buildManifestJson()).object());
  runningAppImage.isAppImage=putgd::host::installationClass()==QLatin1String("appimage");
  runningAppImage.version=build.version;
  runningAppImage.channel=build.channel;
  if(runningAppImage.isAppImage) {
   const auto rawImage=qEnvironmentVariable("APPIMAGE");
   if(!rawImage.isEmpty()&&QFileInfo(rawImage).isAbsolute()) {
    const auto canonical=QFileInfo(rawImage).canonicalFilePath();
    runningAppImage.imagePath=canonical.isEmpty()?QDir::cleanPath(QFileInfo(rawImage).absoluteFilePath()):canonical;
    runningAppImage.startupIdentity=putgd::handover::fileIdentity(runningAppImage.imagePath);
    runningAppImage.updateInfo=putgd::LoginStartup::appImageUpdateInformation(runningAppImage.imagePath);
   }
   const auto parent=putgd::handover::verifiedAppRunParent();
   runningAppImage.appRunPid=parent.pid;
   runningAppImage.appRunStart=parent.start;
  }
 }
 const putgd::handover::BusyProbes handoverProbes{
  [&]{return operations.recording().active();},
  [&]{return operations.scroll().active();},
  [&]{return operations.hasActiveEditor();},
  [&]{return operations.hasActiveCaptureOrSelection();},
  [&]{return operations.hasActiveSensitiveCheck();},
  [&]{return operations.hasActiveUploads();},
  [&]{return operations.text().active();},
  [&]{return history.active();},
  [&]{return pages.busy();},
  [&]{return setup.busy();},
  [&]{return updates.installing();},
  [&]{return ocrModels.downloading();},
  [&]{return bundles.busy();},
  [&]{return operations.hasActiveClipboardWork();},
  [&]{return operations.manualCleanupRunning();},
  [&]{return ui.shortcutRecording()||recordingShortcut;},
  [&]{return ui.busyTransitionOrCommand();},
  // When the live UI helper is running, checkHandoverBusy() asks SettingsWindow directly
  // so an already-saved edit isn't blocked by a stale checkpoint debounce.
  [&]{return !ui.helperReady()&&ui.hasUnsavedCheckpoint();},
 };
 const auto deferHandoverBusy=[&](const putgd::handover::CandidateAppImage& candidate,const QString& part,const QString& reason,putgd::JsonReply reply){
  const auto body=putgd::strings::resident::handover::busy_body(runningAppImage.version,reason);
  const bool notified=tray.notifyHandoverDeferred(putgd::strings::resident::handover::busy_title(),body);
  if(!candidate.background){startupRecovery.stop();ui.activate(candidate.view,[](putgd::Error){});}
  putgd::logging::info(putgd::logApp(),"Deferred AppImage handover because work is in progress",{{"part",part},{"candidateVersion",candidate.version},{"runningVersion",runningAppImage.version}});
  reply({},{{"handedOver",false},{"eligible",true},{"busy",true},{"part",part},{"reason",reason},{"runningVersion",runningAppImage.version},{"notified",notified}});
 };
 const auto commitHandover=[&](const putgd::handover::CandidateAppImage& candidate,const QString& eligibilityReason,putgd::JsonReply reply){
  handingOver=true;
  server.setStopping(true);
  history.stopDeletions();
  putgd::logging::info(putgd::logApp(),"Handing over to another AppImage",{{"reason",eligibilityReason},{"candidateVersion",candidate.version},{"runningVersion",runningAppImage.version}});
  QJsonObject out{{"handedOver",true},{"eligible",true},{"reason",eligibilityReason},{"runningVersion",runningAppImage.version},{"pid",QCoreApplication::applicationPid()}};
  if(runningAppImage.appRunPid>0&&runningAppImage.appRunStart>0){out["appRunPid"]=runningAppImage.appRunPid;out["appRunStart"]=QString::number(runningAppImage.appRunStart);}
  reply({},out);
  QTimer::singleShot(0,&app,quitApplication);
 };
 server.setHandoverHandler([&](const QJsonObject& params,putgd::JsonReply reply){
  const putgd::handover::CandidateAppImage candidate{
   params["image"].toString(),params["version"].toString(),params["channel"].toString(),
   params["view"].toString(),params["background"].toBool()
  };
  if(handingOver){reply({"ui_stopping",putgd::strings::resident::handover::stopping(),{}},{});return;}
  if(handoverChecking){reply({},{{"handedOver",false},{"eligible",true},{"busy",false},{"inProgress",true},{"runningVersion",runningAppImage.version}});return;}
  const auto eligibility=putgd::handover::evaluateEligibility(runningAppImage,candidate);
  if(!eligibility.eligible){
   reply({},{{"handedOver",false},{"eligible",false},{"reason",eligibility.reason},{"runningVersion",runningAppImage.version}});
   return;
  }
  if(const auto busy=putgd::handover::checkBusy(handoverProbes);busy.busy){deferHandoverBusy(candidate,busy.part,busy.reason,std::move(reply));return;}
  if(!ui.helperReady()){commitHandover(candidate,eligibility.reason,std::move(reply));return;}
  handoverChecking=true;
  ui.checkHandoverBusy([&,eligibility,candidate,reply=std::move(reply)](QString uiPart)mutable{
   handoverChecking=false;
   if(handingOver){reply({"ui_stopping",putgd::strings::resident::handover::stopping(),{}},{});return;}
   if(!uiPart.isEmpty()){deferHandoverBusy(candidate,uiPart,putgd::handover::busyReasonForUiPart(uiPart),std::move(reply));return;}
   // Re-check every resident probe atomically right before committing so work
   // started while waiting for the UI helper can never be interrupted.
   if(const auto busy=putgd::handover::checkBusy(handoverProbes);busy.busy){deferHandoverBusy(candidate,busy.part,busy.reason,std::move(reply));return;}
   commitHandover(candidate,eligibility.reason,std::move(reply));
  });
 });
 // A file-manager upload with no destination to go to opens Destinations (#1105).
 QObject::connect(&operations,&putgd::OperationService::destinationRequired,&app,[&]{startupRecovery.stop();ui.activate("destinations",{});});
 // An encrypted file-manager upload to a destination that hasn't passed Test upload and link opens
 // that destination's Encrypted links card, as the tray's encrypted capture does (#2118, #2119).
 QObject::connect(&operations,&putgd::OperationService::encryptCheckRequired,&app,[&](const QString& profileId){startupRecovery.stop();ui.activate("encryptedLinks:"+profileId,{});});
 // A capture, the editor or a recording asked for by any route counts as
 // activation too: Settings must not open over its window (#1252).
 QObject::connect(&operations,&putgd::OperationService::explicitRequest,&startupRecovery,&QTimer::stop);
 // #490: the resident ends with its login session, whatever the session manager
 // does with its autostart entries: when logind reports the session closing,
 // or when the X server it shortcuts and captures through goes away.
 putgd::SessionWatch sessionWatch;
 bool sessionEnded=false;
 const auto endSession=[&](const QString& reason,const QJsonObject& session){
  if(std::exchange(sessionEnded,true))return;
  putgd::logging::info(putgd::logApp(),"Resident session ended",{{"reason",reason},{"session",session}});
  quitApplication();
 };
 QObject::connect(&sessionWatch,&putgd::SessionWatch::ended,&app,endSession);
#ifdef PUTGD_NATIVE_X11
 const auto displayLost=[&]{endSession("display_lost",sessionWatch.status());};
 if(coreNative)QObject::connect(coreNative,&putgd::X11CoreSourceAdapter::displayLost,&app,displayLost);
 if(native)QObject::connect(native,&putgd::X11SourceAdapter::displayLost,&app,displayLost);
#endif
 // An AppImage update install or restart waits for recordings and uploads (#293 phase 3).
 updates.setBusy([&]()->QString{
  if(operations.scroll().active())return putgd::strings::resident::main::a_scrolling_capture_is_running();
  if(operations.recording().active())return putgd::strings::resident::main::a_recording_is_running_install();
  if(!operations.activeObservations().isEmpty()||operations.storageActive())return putgd::strings::resident::main::an_upload_is_running_install();
  return {};
 });
 updates.setQuit(quitApplication);
 QObject::connect(&ui,&putgd::UiProcessController::failure,&tray,[&tray](const putgd::Error& error){tray.notifyFailure(error);});
 server.setUiActivation([&](const QString& requested,std::function<void(putgd::Error)> reply){startupRecovery.stop();ui.activate(requested,std::move(reply));});
 server.setUiViewState([&]{return ui.viewState();});
 server.setUiCommand([&](const QString& name,const QJsonObject& params,putgd::JsonReply reply){ui.command(name,params,std::move(reply));});
 server.setShortcutControl([&](const QString& op,const QString& action,putgd::JsonReply reply){
  auto done=[reply=std::move(reply),&source](putgd::Error error={})mutable{reply(error,{{"shortcuts",source->capabilities()["shortcuts"]}});};
  if(op=="check"){
#ifdef PUTGD_NATIVE_KDE
   if(kde){kde->rebindShortcuts(std::move(done));return;}
#endif
#ifdef PUTGD_NATIVE_GNOME
   if(gnome){gnome->rebindShortcuts(std::move(done));return;}
#endif
#ifdef PUTGD_NATIVE_BUDGIE
   if(budgie){budgie->rebindShortcuts();done({});return;}
#endif
#ifdef PUTGD_NATIVE_HYPRLAND
   if(hyprland){hyprland->rebindShortcuts();done({});return;}
#endif
#ifdef PUTGD_NATIVE_X11
   if(coreNative){coreNative->bindShortcuts(bindings());done({});return;}
   if(native){native->bindShortcuts(bindings());done({});return;}
#endif
   done({});return;
  }
  if(op=="restore"){
#ifdef PUTGD_NATIVE_KDE
   if(kde){kde->restoreShortcut(action,std::move(done));return;}
#endif
#ifdef PUTGD_NATIVE_BUDGIE
   if(budgie){budgie->restoreShortcut(action,std::move(done));return;}
#endif
   done({"unsupported",putgd::strings::resident::main::desktop_does_not_support_restoring(),{}});return;
  }
  if(op=="clear"){
#ifdef PUTGD_NATIVE_KDE
   if(kde){kde->clearShortcut(action,std::move(done));return;}
#endif
#ifdef PUTGD_NATIVE_BUDGIE
   if(budgie){budgie->clearShortcut(action,std::move(done));return;}
#endif
   done({});return;
  }
  done({"invalid_request",putgd::strings::resident::main::unknown_shortcut_control_action(),{}});
 });
 // Save diagnostics for a failed upload from its notification, into the folder Settings last chose (#122).
 tray.setDiagnosticsSaver([&](const QString& id,putgd::JsonReply reply){putgd::BundleRequest request;request.operationId=id;const auto folder=operations.settingsSnapshot().document["preferences"].toObject()["diagnostics"].toObject()["packageFolder"].toString();if(QFileInfo(folder).isDir())request.output=folder;bundles.create(request,std::move(reply));});
 server.setLinkOpener([](const QUrl& link,std::function<void(const QJsonObject&)> done){putgd::TrayController::openLink(link,"history-link",std::move(done));});
 // Imgur with no browser put.gd can drive: its upload page opens in the default browser, the image on the clipboard.
 QObject::connect(&operations,&putgd::OperationService::browserHandoff,&app,[&tray](const QUrl& page,bool copied){
  putgd::TrayController::openLink(page,"imgur-handoff",[](const QJsonObject&){});
  // Said, not assumed: the clipboard didn't take the image (something else was copied since, or copying failed).
  if(!copied)tray.notifyFailure({"imgur_handoff_not_copied",putgd::strings::resident::main::put_gd_opened_imgur_com(),{}});
 });
 server.setDiagnosticsNotifications([&](const QJsonObject& result){tray.notifyDiagnosticsSaved(result);},[&](const QString& path){return putgd::TrayController::revealPackage(path,bundles.saved(path));});
 const auto trayKnown=[&]{return tray.available()||(tray.availabilityKnown()&&!loginTrayGrace.isActive());};
 const auto noTrayNoticePath=stateRoot+"/no-tray-notice-shown";
 bool noTrayNoticeShown=QFile::exists(noTrayNoticePath);
 QObject::connect(&tray,&putgd::TrayController::availabilityChanged,&ui,[&](bool available){if(available)loginTrayGrace.stop();refreshSettingsDiagnostics();});
 QObject::connect(&tray,&putgd::TrayController::availabilityResolved,&ui,refreshSettingsDiagnostics);
 QObject::connect(&loginTrayGrace,&QTimer::timeout,&ui,refreshSettingsDiagnostics);
 QObject::connect(&ui,&putgd::UiProcessController::mainWindowClosed,&tray,[&]{
  if(noTrayNoticeShown||!trayKnown()||tray.available()||!settings.snapshot().notifications)return;
  noTrayNoticeShown=true;QDir().mkpath(stateRoot);if(QFile f(noTrayNoticePath);f.open(QIODevice::WriteOnly|QIODevice::Truncate))f.write("1\n");
  tray.notifyNoTrayRunning();refreshSettingsDiagnostics();
 });
 const auto fullDiagnostics=[&]{auto diagnostics=operations.diagnostics();diagnostics["loginStartup"]=loginStatus;{auto menu=fileManagerStatus;menu["encryptedEntry"]=encryptedEntryStatus;diagnostics["fileManagerMenu"]=menu;}diagnostics["commandLineTools"]=commandLineToolsStatus;diagnostics["loginSession"]=sessionWatch.status();diagnostics["shortcuts"]=source->capabilities()["shortcuts"];diagnostics["ui"]=ui.status();diagnostics["trayAvailable"]=tray.available();diagnostics["trayAvailabilityKnown"]=trayKnown();diagnostics["noTrayNoticeShown"]=noTrayNoticeShown;diagnostics["trayTint"]=tray.trayTint();diagnostics["trayIcon"]=tray.trayIconState();diagnostics["trayMenu"]=tray.trayMenuState();diagnostics["update"]=updates.status();return diagnostics;};
 server.setUiDiagnostics(fullDiagnostics);
 server.setCommandLineToolsDiagnostics([&]{return commandLineToolsStatus;});
 bundles.setDiagnostics(fullDiagnostics);
 // environment.json's session-side facts: no pixels, only geometry scale.
 bundles.setEnvironment([&]{
  QJsonArray screens;
  if(qobject_cast<QGuiApplication*>(QCoreApplication::instance()))for(const auto* screen:QGuiApplication::screens())screens.append(QJsonObject{{"devicePixelRatio",screen->devicePixelRatio()},{"logicalDpi",screen->logicalDotsPerInch()}});
  return QJsonObject{{"platform",coreResident||gnomeCoreResident||kdeCoreResident||budgieCoreResident||hyprlandCoreResident?QStringLiteral("none"):QGuiApplication::platformName()},
   {"resident",coreResident?"x11-core":gnomeCoreResident?"gnome-core":kdeCoreResident?"kde-core":budgieCoreResident?"budgie-core":hyprlandCoreResident?"hyprland-core":"graphical"},{"trayAvailable",tray.available()},
   {"portal",portalStatus},{"screenCount",screens.size()},{"screens",screens}};
 });
 QObject::connect(&settings,&putgd::SettingsService::statusChanged,&ui,&putgd::UiProcessController::invalidate);
 QObject::connect(&operations,&putgd::OperationService::initialized,&ui,&putgd::UiProcessController::invalidate);
 QObject::connect(&operations,&putgd::OperationService::changed,&ui,&putgd::UiProcessController::invalidate);
 QObject::connect(&history,&putgd::HistoryService::changed,&ui,&putgd::UiProcessController::invalidate);
 QObject::connect(&setup,&putgd::SetupService::changed,&ui,&putgd::UiProcessController::invalidate);
 QObject::connect(&destinationStatus,&putgd::DestinationStatus::changed,&ui,&putgd::UiProcessController::invalidate);
 QObject::connect(&updates,&putgd::UpdateService::changed,&ui,&putgd::UiProcessController::invalidate);
 QObject::connect(&ocrModels,&putgd::OcrModelService::changed,&ui,&putgd::UiProcessController::invalidate);
 QObject::connect(&errorLog,&putgd::ErrorLog::changed,&ui,&putgd::UiProcessController::invalidate);
 QObject::connect(&pages,&putgd::PageService::draftChanged,&ui,[&ui](qint64){ui.invalidate();});
 // The tray's Make an album row counts the unfinished album (council 2026-12-02).
 QObject::connect(&pages,&putgd::PageService::draftChanged,&tray,[&tray,&pages](qint64){tray.setPageDraft(pages.snapshot());});tray.setPageDraft(pages.snapshot());
 // A composer page whose check was cancelled or failed: its draft is back, and the composer says nothing was shared.
 pages.setUiActivation([&ui](const QString& view){ui.activate(view,{});});
 tray.setErrorLog(&errorLog);
 QObject::connect(&updates,&putgd::UpdateService::changed,&tray,[&]{tray.setUpdateStatus(updates.status());});
 QObject::connect(&updates,&putgd::UpdateService::updateAvailable,&tray,&putgd::TrayController::notifyUpdate);
 updates.start();tray.setUpdateStatus(updates.status());
 versionCount.start();
 ocrModels.start();
 const auto loginMutex=std::make_shared<std::mutex>();
 const auto loginGeneration=std::make_shared<std::atomic_ullong>(0);
 const auto configureLogin=[&] {
  const auto ticket=++*loginGeneration;
  const auto configRoot=QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
  const auto launcher=QFileInfo(QCoreApplication::applicationFilePath()).dir().filePath("putgd-launcher");
  auto executable=QFileInfo::exists(launcher)?launcher:QCoreApplication::applicationFilePath();
  // Follow the profile across upgrades. Only persist a PATH entry when it
  // resolves to this build, never an unrelated launcher with the same name.
  if(putgd::update::packageTarget()=="nix") {
   const auto profile=QStandardPaths::findExecutable("putgd-launcher");
   if(!profile.isEmpty()&&QFileInfo(profile).canonicalFilePath()==QFileInfo(launcher).canonicalFilePath())executable=profile;
  }
  const auto enabled=settings.snapshot().launchAtLogin;
  operations.background([configRoot,dataRoot,executable,enabled,loginMutex,loginGeneration,ticket](putgd::Error& error){std::lock_guard lock(*loginMutex);if(ticket!=loginGeneration->load())return QJsonObject{};
   const auto stopped=putgd::LoginStartup::prepareMonitor(configRoot,dataRoot,executable,enabled);
   error=putgd::LoginStartup::apply(configRoot,dataRoot,executable,enabled);
   // A setting can change while uninstall removes the executable. Re-arm the
   // previous script's cleanup if apply cannot replace it; keep its error.
   if(error&&enabled)putgd::LoginStartup::monitor(dataRoot,true);
   if(!error)error=stopped;
   if(!error&&enabled)error=putgd::LoginStartup::monitor(dataRoot,true);
   return QJsonObject{{"enabled",enabled},{"applied",!error}};},[&,loginGeneration,ticket](putgd::Error error,QJsonObject status){if(ticket!=loginGeneration->load())return;loginStatus=status;if(error)loginStatus["error"]=error.toJson();refreshSettingsDiagnostics();});
 };
 configureLogin();QObject::connect(&settings,&putgd::SettingsService::accepted,&app,configureLogin);
 // "Upload with put.gd" in file managers (#1105): the per-user entries, written
 // at every start (DING or COSMIC may have arrived since) and when the AppImage's
 // switch changes; the AppImage's notice once per installation (DEB/RPM have none).
 const auto fileManagerMutex=std::make_shared<std::mutex>();
 const auto fileManagerGeneration=std::make_shared<std::atomic_ullong>(0);
 bool fileManagerNotice=true;
 const auto configureFileManagers=[&] {
  // A development build's DEB/RPM-style run has no system menu files to go with
  // per-user ones.
  if(putgd::host::installationClass()=="system"&&QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath()!=QStringLiteral("/usr/bin/putgd"))return;
  const auto ticket=++*fileManagerGeneration;
  putgd::FileManagerContext context;
  context.home=QDir::homePath();context.dataHome=QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
  context.configHome=QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);context.dataRoot=dataRoot;
  context.installation=putgd::host::installationClass();context.enabled=settings.snapshot().fileManagerMenu;context.version=putgd::buildVersion();
  if(context.installation=="appimage"){context.appImage=qEnvironmentVariable("APPIMAGE");context.iconSource=QDir(qEnvironmentVariable("APPDIR")).filePath("usr/share/icons/hicolor/scalable/apps/putgd.svg");}
  operations.background([context,fileManagerMutex,fileManagerGeneration,ticket](putgd::Error& error){std::lock_guard lock(*fileManagerMutex);if(ticket!=fileManagerGeneration->load())return QJsonObject{};
   const auto result=putgd::FileManagerIntegration::apply(context);error=result.error;
   if(context.installation=="appimage")if(const auto watched=putgd::FileManagerIntegration::monitor(context,context.enabled);!error)error=watched;
   return result.toJson();},[&,context,fileManagerGeneration,ticket](putgd::Error error,QJsonObject result){
    if(ticket!=fileManagerGeneration->load())return;
    fileManagerStatus=result;if(error)fileManagerStatus["error"]=error.toJson();
    putgd::logging::write(putgd::logApp(),error?QtWarningMsg:QtInfoMsg,"File manager menu applied",fileManagerStatus);
    if(fileManagerNotice&&result["announce"].toBool()){QStringList restartable;for(const auto& name:result["restartable"].toArray())restartable.append(name.toString());tray.notifyFileManagerMenu(restartable);}
    // After the generation check: a superseded pass must not record a failure nobody was told about.
    if(putgd::FileManagerIntegration::announceOnce(context,error))tray.notifyFileManagerProblem(error.message);
    refreshSettingsDiagnostics();
   });
 };
 configureFileManagers();
 // #2138 L1: a DEB or RPM installed, upgraded or removed, or a system folder created (DING, COSMIC
 // Files, a file manager's menu folder), while either installation's resident runs: apply again,
 // so the AppImage's per-user copies stop or start duplicating the package's entries, and the
 // package writes what a newly installed desktop needs, without a restart.
 putgd::FileManagerWatch fileManagerSystem({});
 QObject::connect(&fileManagerSystem,&putgd::FileManagerWatch::changed,&app,configureFileManagers);
 QObject::connect(&settings,&putgd::SettingsService::accepted,&app,[&,menu=std::make_shared<bool>(settings.snapshot().fileManagerMenu)]{const bool enabled=settings.snapshot().fileManagerMenu;if(std::exchange(*menu,enabled)!=enabled)configureFileManagers();});
 QObject::connect(&updates,&putgd::UpdateService::imageReplaced,&app,configureFileManagers);
 // AppImage CLI PATH integration (#2530): manages putgd and putgd-cli shims in ~/.local/bin.
 // Skips headless/isolated runs, backs off when a native install exists, and never overwrites
 // user-owned or edited files.
 const auto commandLineMutex=std::make_shared<std::mutex>();
 const auto commandLineGeneration=std::make_shared<std::atomic_ullong>(0);
 const auto configureCommandLineTools=[&] {
  const auto installation=putgd::host::installationClass();
  if(installation=="system"&&putgd::update::packageTarget()!="nix"&&
     QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath()!=QStringLiteral("/usr/bin/putgd"))return;
  const auto ticket=++*commandLineGeneration;
  putgd::CommandLineToolsContext context;
  context.home=QDir::homePath();
  context.dataHome=QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
  context.configHome=QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
  context.dataRoot=dataRoot;
  context.installation=installation;
  context.enabled=settings.snapshot().commandLineTools;
  context.isolated=putgd::CommandLineTools::isIsolatedSession(context.home,qEnvironmentVariable("XDG_CONFIG_HOME"),qEnvironmentVariable("XDG_DATA_HOME"));
  context.allowIsolated=qEnvironmentVariable("PUTGD_CLI_PATH_ALLOW_ISOLATED")==QStringLiteral("1");
  context.pathEnv=qEnvironmentVariable("PATH");
  context.pathEnvSet=qEnvironmentVariableIsSet("PATH");
  if(installation=="appimage")context.appImage=qEnvironmentVariable("APPIMAGE");
  operations.background([context,commandLineMutex,commandLineGeneration,ticket](putgd::Error& error){
   std::lock_guard lock(*commandLineMutex);
   if(ticket!=commandLineGeneration->load())return QJsonObject{};
   const auto result=putgd::CommandLineTools::apply(context);
   error=result.error;
   return result.toJson();
  },[&,commandLineGeneration,ticket](putgd::Error error,QJsonObject result){
   if(ticket!=commandLineGeneration->load())return;
   commandLineToolsStatus=result;
   if(error)commandLineToolsStatus["error"]=error.toJson();
   putgd::logging::write(putgd::logApp(),error?QtWarningMsg:QtInfoMsg,"Command line tools applied",commandLineToolsStatus);
   refreshSettingsDiagnostics();
  });
 };
 configureCommandLineTools();
 QObject::connect(&fileManagerSystem,&putgd::FileManagerWatch::changed,&app,configureCommandLineTools);
 QObject::connect(&settings,&putgd::SettingsService::accepted,&app,[&,cli=std::make_shared<bool>(settings.snapshot().commandLineTools)]{
  const bool enabled=settings.snapshot().commandLineTools;
  const auto state=commandLineToolsStatus["state"].toString();
  if(std::exchange(*cli,enabled)!=enabled||state=="conflict"||state=="native_installed"||state=="error")configureCommandLineTools();
 });
 QObject::connect(&updates,&putgd::UpdateService::imageReplaced,&app,configureCommandLineTools);
 // #2136: the marker that hides Upload encrypted with put.gd follows the destination Upload with
 // put.gd goes to, at start and on every settings change; the file managers read it at each menu.
 // The menus read <XDG data home>/putgd, never a legacy data root StorageLocations may still use.
 const auto markerRoot=putgd::FileManagerIntegration::encryptedEntryDataHome(qEnvironmentVariable("XDG_DATA_HOME"),QDir::homePath())+"/putgd";
 const auto updateEncryptedEntry=[&] {
  auto state=operations.encryptedEntryState();
  const bool hidden=!state.value("shown").toBool();
  bool changed=false;
  const auto error=putgd::FileManagerIntegration::setEncryptedEntryHidden(markerRoot,hidden,hidden?state.value("provider").toString(QStringLiteral("no-destination")):QString{},&changed);
  state["marker"]=putgd::FileManagerIntegration::encryptedEntryMarker(markerRoot);
  if(error)state["error"]=error.toJson();
  if(changed||error)putgd::logging::write(putgd::logApp(),error?QtWarningMsg:QtInfoMsg,"File manager encrypted entry",state);
  encryptedEntryStatus=state;
 };
 updateEncryptedEntry();QObject::connect(&settings,&putgd::SettingsService::accepted,&app,updateEncryptedEntry);
 // "Other uploads go to": while Upload with put.gd goes to a destination that takes only some types (an image host)
 // and sends the rest nowhere, the menus that can read a marker offer it only for those types.
 const auto updateImagesOnly=[&] {
  const auto types=operations.fileManagerTypes();bool changed=false;
  const auto error=putgd::FileManagerIntegration::setImagesOnly(markerRoot,types,&changed);
  if(changed||error)putgd::logging::write(putgd::logApp(),error?QtWarningMsg:QtInfoMsg,"File manager images-only entry",QJsonObject{{"types",QJsonArray::fromStringList(types)},{"marker",putgd::FileManagerIntegration::imagesOnlyMarker(markerRoot)},{"error",error?QJsonValue(error.toJson()):QJsonValue()}});
 };
 updateImagesOnly();QObject::connect(&settings,&putgd::SettingsService::accepted,&app,updateImagesOnly);
 // Deleted and put back by hand while put.gd runs (#3014): write again what the removal watch took,
 // as at a start, but without the notice about new menu entries.
 putgd::AppImageWatch appImage(putgd::host::installationClass()=="appimage"?qEnvironmentVariable("APPIMAGE"):QString{});
 QObject::connect(&appImage,&putgd::AppImageWatch::returned,&app,[&]{
  fileManagerNotice=false;
  configureLogin();configureFileManagers();configureCommandLineTools();updateEncryptedEntry();updateImagesOnly();
  // The copy AppRun makes for the desktop's window icons. An existing one stays.
  const QDir cache(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)+"/putgd");
  if(cache.mkpath("."))QFile::copy(QDir(qEnvironmentVariable("APPDIR")).filePath("usr/share/icons/hicolor/scalable/apps/putgd.svg"),cache.filePath("putgd.svg"));
 });
 // The login script carries the image's update information; after an install
 // (a channel switch changes it, #344) write it from the new image at once.
 QObject::connect(&updates,&putgd::UpdateService::imageReplaced,&app,configureLogin);
 const auto showInitialView=[&]{if(view=="history"||view=="activity")tray.showHistory();else tray.showSettings();};
 if(!parser.isSet("background")||settings.revision().isEmpty())showInitialView();
 else if(!tray.available()&&!startedForUpload) {
  // XDG autostart can precede the desktop's tray watcher or host. Give them a
  // bounded startup grace period before exposing the no-tray recovery window.
  // An editor or recording window already open has shown put.gd is running.
  loginTrayGrace.start(10000);
  QObject::connect(&startupRecovery,&QTimer::timeout,&tray,[&]{if(!tray.available()&&operations.editingOperation().isEmpty()&&!operations.recording().active())showInitialView();});
  startupRecovery.start(10000);
 }
 {
  QJsonObject startup{{"build",QJsonDocument::fromJson(putgd::buildManifestJson()).object()},{"os",QSysInfo::prettyProductName()},
   {"kernel",QSysInfo::kernelVersion()},{"architecture",QSysInfo::currentCpuArchitecture()},{"desktop",qEnvironmentVariable("XDG_CURRENT_DESKTOP")},
   {"sessionType",qEnvironmentVariable("XDG_SESSION_TYPE")},{"qtRuntime",qVersion()},{"qtCompiled",QT_VERSION_STR},
   {"platform",coreResident||gnomeCoreResident||kdeCoreResident||budgieCoreResident||hyprlandCoreResident?QStringLiteral("none"):QGuiApplication::platformName()},
   {"resident",coreResident?"x11-core":gnomeCoreResident?"gnome-core":kdeCoreResident?"kde-core":budgieCoreResident?"budgie-core":hyprlandCoreResident?"hyprland-core":"graphical"},
   {"trayAvailable",tray.available()},{"locations",locations.report},{"capabilities",source->capabilities()}};
  putgd::logging::info(putgd::logApp(),"Resident started",startup);
  if(!replacedResident.isEmpty())putgd::logging::info(putgd::logApp(),"Replaced a resident from an ended login session",replacedResident);
  if(!handedOverResident.isEmpty())putgd::logging::info(putgd::logApp(),"Took over from an earlier AppImage resident",handedOverResident);
#ifdef Q_OS_LINUX
  // The session bus may be slow to answer; ask off the session thread.
  operations.background([](putgd::Error&){
   auto bus=QDBusConnection::sessionBus();
   if(!bus.isConnected())return QJsonObject{{"sessionBus",false}};
   const auto running=bus.interface()->isServiceRegistered("org.freedesktop.portal.Desktop");
   const QDBusReply<QStringList> activatable=bus.interface()->call("ListActivatableNames");
   return QJsonObject{{"sessionBus",true},{"portalRunning",running.isValid()&&running.value()},{"portalActivatable",activatable.isValid()&&activatable.value().contains("org.freedesktop.portal.Desktop")}};
  },[&portalStatus](putgd::Error,QJsonObject portal){portalStatus=portal;putgd::logging::info(putgd::logApp(),"Desktop portal availability",portal);});
#endif
 }
 // A quit that did not come through quitApplication (a signal) stops deletions here.
 QObject::connect(&app,&QCoreApplication::aboutToQuit,&operations,[&]{history.stopDeletions();proton->shutdown();sftp->shutdown();gcs->shutdown();gdrive->shutdown();dropbox->shutdown();uguu->shutdown();operations.shutdown();errorLog.flush();});
 const int status=app.exec();
 putgd::logging::info(putgd::logApp(),"Resident stopped",{{"exitCode",status}});
#ifdef Q_OS_LINUX
 putgd::crash::setOutput(-1);
#endif
 putgd::RunMarker::end();
 putgd::logging::close();
 return status;
}
