#include "AppImageInstall.h"
#include "core/ReleaseLink.h"
#include "core/SaveFile.h"
#include "core/Update.h"
#include "putgd/strings/resident.h"
#include "LoginStartup.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStorageInfo>
#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#endif
namespace putgd::appimage {
namespace {
constexpr qint64 maximumState=64*1024;
// Room for the new image and its staging copy's slack.
constexpr qint64 freeMargin=16LL*1024*1024;
Error notWritable(const QString& message,const QString& directory) {return {"update_image_not_writable",message,{{"directory",directory}}};}
#ifdef Q_OS_UNIX
bool syncPath(const QString& path,bool directory) {
 const auto fd=::open(QFile::encodeName(path).constData(),O_RDONLY|O_CLOEXEC|(directory?O_DIRECTORY:0));
 if(fd<0)return false;
 const bool synced=::fsync(fd)==0;::close(fd);
 return synced;
}
// The file at path is the one record {inode, size, mtime} describes.
// st_dev is ignored because btrfs assigns a new device number on mount (#3979).
bool isRecordedFile(const QString& path,const QJsonObject& record) {
 struct stat info{};
 const auto inode=record["inode"].toString();
 return ::lstat(QFile::encodeName(path).constData(),&info)==0&&S_ISREG(info.st_mode)&&
  !inode.isEmpty()&&record["size"].isDouble()&&record["mtime"].isDouble()&&
  QString::number(quint64(info.st_ino))==inode&&
  qint64(info.st_size)==record["size"].toInteger()&&
  qint64(info.st_mtim.tv_sec)==record["mtime"].toInteger();
}
QString normalizedEntry(const QString& path) {
 const QFileInfo info(path);
 const auto dir=QFileInfo(info.absolutePath()).canonicalFilePath();
 return dir.isEmpty()?path:QDir(dir).filePath(info.fileName());
}
// Removes leftover backups from earlier updates when every safety check fits (#3979).
void removeLeftoverBackups(const QString& runningImage,const QString& runningVersion,
                           const QSet<QString>& kept,const std::function<bool(const QString&)>& ownedByUser) {
 const QFileInfo running(runningImage);
 if(runningImage.isEmpty()||!running.isAbsolute()||!parseReleaseVersion(runningVersion))return;
 const auto resolved=running.canonicalFilePath();
 const auto imagePath=resolved.isEmpty()?running.absoluteFilePath():resolved;
 const QDir folder(QFileInfo(imagePath).absolutePath());
 const QString suffix=QStringLiteral(".AppImage");
 constexpr int prefixLen=int(sizeof(backupPrefix)-1);
 for(const auto& entry:folder.entryInfoList(QDir::Files|QDir::Hidden|QDir::NoDotAndDotDot)) {
  const auto name=entry.fileName();
  if(!name.startsWith(QLatin1String(backupPrefix))||!name.endsWith(suffix))continue;
  const auto version=name.mid(prefixLen,name.size()-prefixLen-suffix.size());
  const auto order=update::compareVersions(version,runningVersion);
  if(!order||*order>=0)continue;
  const auto path=entry.filePath();
  if(path==imagePath||kept.contains(normalizedEntry(path)))continue;
  struct stat info{};
  if(::lstat(QFile::encodeName(path).constData(),&info)!=0||!S_ISREG(info.st_mode)||info.st_nlink!=1)continue;
  if(ownedByUser?!ownedByUser(path):info.st_uid!=::getuid())continue;
  if(!isAppImage(path))continue;
  QFile::remove(path);
 }
}
#endif
bool isSettled(const QJsonObject& state) {
 const auto installed=state.value("installed").toObject();
 // Builds before #2334 recorded settlement only through backupRemoved.
 return installed["settled"].toBool()||installed.value("backupRemoved").isBool();
}
}
bool isAppImage(const QString& path) {
 QFile file(path);
 if(!file.open(QIODevice::ReadOnly))return false;
 const auto head=file.read(11);
 return head.size()==11&&head.startsWith("\x7f""ELF")&&head.mid(8,3)==QByteArray("AI\x02",3);
}
#ifdef Q_OS_UNIX
Access hostAccess() {
 return {
  [](const QString& file){return QFileInfo(file).ownerId()==::getuid();},
  [](const QString& directory){struct statvfs volume{};return ::statvfs(QFile::encodeName(directory).constData(),&volume)==0&&(volume.f_flag&ST_RDONLY);},
  [](const QString& directory){return ::access(QFile::encodeName(directory).constData(),W_OK|X_OK)==0;},
 };
}
#endif
Image inspect(const QString& path,qint64 requiredBytes,Error& error,[[maybe_unused]] const Access& access) {
 Image image;
 const QFileInfo given(path);
 if(path.isEmpty()||!given.isAbsolute()){error={"update_install_unavailable",putgd::strings::resident::app_image_install::put_gd_is_not_running(),{}};return {};}
 // A link to the image is followed: the file itself is replaced, and the link keeps working.
 const auto canonical=given.canonicalFilePath();const QFileInfo file(canonical);
 if(canonical.isEmpty()||!file.isFile()||!isAppImage(canonical)){error={"update_install_unavailable",putgd::strings::resident::app_image_install::the_appimage_put_gd_is(),{{"image",path}}};return {};}
 image.path=canonical;image.directory=file.absolutePath();image.size=file.size();
 image.updateInformation=LoginStartup::appImageUpdateInformation(canonical);
#ifdef Q_OS_UNIX
 const auto host=hostAccess();
 const auto& ownedByUser=access.ownedByUser?access.ownedByUser:host.ownedByUser;
 const auto& readOnly=access.readOnly?access.readOnly:host.readOnly;
 const auto& writable=access.writable?access.writable:host.writable;
 if(!ownedByUser(canonical)){error=notWritable(putgd::strings::resident::app_image_install::the_appimage_belongs_to_another(),image.directory);return {};}
 if(readOnly(image.directory)){error=notWritable(putgd::strings::resident::app_image_install::the_appimages_folder_is_on(),image.directory);return {};}
 if(!writable(image.directory)){error=notWritable(putgd::strings::resident::app_image_install::put_gd_cant_write_to(),image.directory);return {};}
#else
 error={"update_install_unavailable",putgd::strings::resident::app_image_install::in_app_updates_replace_appimages(),{}};return {};
#endif
 const QStorageInfo storage(image.directory);
 if(storage.isValid()&&storage.bytesAvailable()>=0&&storage.bytesAvailable()<requiredBytes+freeMargin){
  error={"update_disk_full",putgd::strings::resident::app_image_install::there_isnt_enough_free_space(),{{"directory",image.directory},{"availableBytes",storage.bytesAvailable()},{"requiredBytes",requiredBytes+freeMargin}}};return {};
 }
 return image;
}
QString sha256(const QString& path) {
 QFile file(path);QCryptographicHash hash(QCryptographicHash::Sha256);
 if(!file.open(QIODevice::ReadOnly)||!hash.addData(&file))return {};
 return QString::fromLatin1(hash.result().toHex());
}
QString sumsLine(const QByteArray& sums,const QString& name) {
 static const QRegularExpression line(R"(^([0-9a-f]{64}) [ *](.+)$)");
 QString found;
 for(const auto& raw:QString::fromUtf8(sums).split('\n')) {
  const auto match=line.match(raw.trimmed());
  if(!match.hasMatch()||match.captured(2)!=name)continue;
  if(!found.isEmpty())return {};
  found=match.captured(1);
 }
 return found;
}
Error verify(const QString& candidate,const QString& expectedSha256,const QString& updateInformation) {
 const auto actual=sha256(candidate);
 if(actual.isEmpty()||actual!=expectedSha256)
  return {"update_verification_failed",putgd::strings::resident::app_image_install::the_version_doesnt_match_the(),{{"check","sha256"},{"expected",expectedSha256},{"actual",actual.isEmpty()?QJsonValue():QJsonValue(actual)}}};
 if(!isAppImage(candidate))return {"update_verification_failed",putgd::strings::resident::app_image_install::the_downloaded_file_isnt_an(),{{"check","appimage"}}};
 // The same channel's permalink: an image for another channel or origin is not this update.
 const auto information=LoginStartup::appImageUpdateInformation(candidate);
 if(information!=updateInformation)
  return {"update_verification_failed",putgd::strings::resident::app_image_install::the_version_doesnt_match_channels(),{{"check","updateInformation"},{"expected",updateInformation},{"actual",information}}};
 return {};
}
bool linkOrCopy(const QString& source,const QString& destination,bool* copied) {
 if(copied)*copied=false;
#ifdef Q_OS_UNIX
 if(::link(QFile::encodeName(source).constData(),QFile::encodeName(destination).constData())==0)return true;
#endif
 if(!QFile::copy(source,destination))return false;
 if(copied)*copied=true;
 return true;
}
QJsonObject swap(const QString& candidate,const Image& image,const QString& previousVersion,Error& error) {
#ifdef Q_OS_UNIX
 const auto failed=[&](const QString& message){error={"update_install_failed",message,{{"image",image.path}}};return QJsonObject{};};
 struct stat old{};
 if(::stat(QFile::encodeName(image.path).constData(),&old)!=0)return failed(putgd::strings::resident::app_image_install::couldnt_find_the_appimage_file());
 if(::chmod(QFile::encodeName(candidate).constData(),old.st_mode&07777)!=0||!syncPath(candidate,false))return failed(putgd::strings::resident::app_image_install::cannot_prepare_the_version_beside());
 // Hidden, so the login script never picks it, and named after what it holds.
 static const QRegularExpression unsafe("[^0-9A-Za-z.+~-]");
 auto version=previousVersion;version.replace(unsafe,"_");if(version.isEmpty())version="previous";
 QString backup;
 for(int attempt=0;attempt<10&&backup.isEmpty();++attempt) {
  const auto name=backupPrefix+version+(attempt?QString("-%1").arg(attempt+1):QString())+".AppImage";
  const auto path=QDir(image.directory).filePath(name);
  if(!QFileInfo::exists(path)&&!QFileInfo(path).isSymLink())backup=path;
 }
 if(backup.isEmpty())return failed(putgd::strings::resident::app_image_install::too_many_older_appimage_backups());
 bool copied=false;
 if(!linkOrCopy(image.path,backup,&copied))return failed(putgd::strings::resident::app_image_install::couldnt_create_a_backup_of());
 struct stat kept{};
 if(::stat(QFile::encodeName(backup).constData(),&kept)!=0){QFile::remove(backup);return failed(putgd::strings::resident::app_image_install::couldnt_create_a_backup_of());}
 // The one step that changes what the path holds; atomic on one file system.
 if(::rename(QFile::encodeName(candidate).constData(),QFile::encodeName(image.path).constData())!=0){
  QFile::remove(backup);
  return failed(putgd::strings::resident::app_image_install::couldnt_replace_the_appimage_with());
 }
 syncPath(image.directory,true);
 return {{"path",backup},{"device",QString::number(quint64(kept.st_dev))},{"inode",QString::number(quint64(kept.st_ino))},{"size",qint64(kept.st_size)},
  {"mtime",qint64(kept.st_mtim.tv_sec)},{"copied",copied}};
#else
 Q_UNUSED(candidate);Q_UNUSED(image);Q_UNUSED(previousVersion);
 error={"update_install_unavailable",putgd::strings::resident::app_image_install::in_app_updates_replace_appimages(),{}};return {};
#endif
}
QString statePath(const QString& stateRoot) {return QDir(stateRoot).filePath("update-install.json");}
QJsonObject readState(const QString& stateRoot) {
 QFile file(statePath(stateRoot));
 if(!file.open(QIODevice::ReadOnly)||file.size()>maximumState)return {};
 const auto state=QJsonDocument::fromJson(file.readAll()).object();
 return state["schemaVersion"]==1?state:QJsonObject{};
}
bool writeState(const QString& stateRoot,const QJsonObject& state) {
 auto document=state;document["schemaVersion"]=1;
 const auto bytes=QJsonDocument(document).toJson(QJsonDocument::Compact);
 QDir().mkpath(stateRoot);
 QSaveFile file(statePath(stateRoot));file.setDirectWriteFallback(false);
 return file.open(QIODevice::WriteOnly)&&file.setPermissions(QFile::ReadOwner|QFile::WriteOwner)&&file.write(bytes)==bytes.size()&&putgd::commitSaved(file);
}
bool removeStaging(const QString& path) {
 const QFileInfo info(path);
 static const QRegularExpression name("^\\.putgd-update-[A-Za-z0-9]{6}$");
 if(!info.exists())return true;
 if(info.isSymLink()||!info.isDir()||!name.match(info.fileName()).hasMatch())return false;
 QDir directory(path);
 const auto entries=directory.entryInfoList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot);
 // Only what the install and its tool wrote: files, never a folder of someone else's.
 for(const auto& entry:entries)if(entry.isDir()&&!entry.isSymLink())return false;
 for(const auto& entry:entries)if(!QFile::remove(entry.filePath()))return false;
 return QDir().rmdir(path);
}
bool restartRequired(const QJsonObject& state,const QString& runningImage,const QString& runningVersion) {
 if(runningImage.isEmpty()||isSettled(state))return false;
 const auto installed=state.value("installed").toObject();
 const auto version=installed["version"].toString();
 return installed["image"].toString()==runningImage&&!version.isEmpty()&&version!=runningVersion;
}
bool reconcileObsolete(QJsonObject& state,const QString& runningImage,const QString& runningVersion) {
 const auto installed=state.value("installed").toObject();
 const auto installedImage=installed["image"].toString(),installedVersion=installed["version"].toString();
 if(runningImage.isEmpty()||installedImage.isEmpty()||installedImage!=runningImage||installedVersion.isEmpty()||runningVersion.isEmpty()||installedVersion==runningVersion)return false;
 if(isSettled(state)) {
  // A different version now runs from the same path after an earlier in-app
  // update settled (for example, updated externally by Gear Lever, #2334).
  state["installed"]=QJsonValue();state["backup"]=QJsonValue();state["restored"]=QJsonValue();
  return true;
 }
 const auto backup=state.value("backup").toObject();
 // The backup moved back onto the path by hand, because the new version
 // didn't start (#412).
 bool movedBack=false;
#ifdef Q_OS_UNIX
 movedBack=!backup.isEmpty()&&isRecordedFile(runningImage,backup);
#endif
 if(movedBack) {
  // Nothing waits for a restart any more. Files stay.
  state["restored"]=QJsonObject{{"image",runningImage},{"version",installed["version"]},{"runningVersion",runningVersion}};
  state["installed"]=QJsonValue();state["backup"]=QJsonValue();
  return true;
 }
 // Pending restart, but another image is now at this path (external update
 // before restart, or legacy method:"none" followed by external update):
 // forget the obsolete record and leave any backup file alone.
 const auto expectedSha=installed["sha256"].toString();
 if(!expectedSha.isEmpty()) {
  const auto actualSha=sha256(runningImage);
  if(!actualSha.isEmpty()&&actualSha!=expectedSha) {
   state["installed"]=QJsonValue();state["backup"]=QJsonValue();state["restored"]=QJsonValue();
   return true;
  }
 }
 return false;
}
QJsonObject settle(const QString& stateRoot,const QString& runningImage,const QString& runningVersion,
                   const std::function<bool(const QString&)>& ownedByUser) {
 auto state=readState(stateRoot);
 const bool unreadableState=state.isEmpty()&&(QFileInfo::exists(statePath(stateRoot))||QFileInfo(statePath(stateRoot)).isSymLink());
 const bool pendingBefore=!state.value("installed").toObject().isEmpty()&&!isSettled(state);
 bool changed=false,reconciled=false;
 QStringList keptList;
 for(const auto& item:state.value("keptBackups").toArray()) {
  const auto p=item.toString();
  if(!p.isEmpty()&&(QFileInfo::exists(p)||QFileInfo(p).isSymLink()))keptList.append(p);
 }
 if(!state.isEmpty()) {
  const auto staging=state.value("staging").toString();
  if(!staging.isEmpty()&&removeStaging(staging)){state["staging"]=QJsonValue();changed=true;}
  const auto installed=state.value("installed").toObject();const auto backup=state.value("backup").toObject();
  const auto installedImage=installed["image"].toString(),installedVersion=installed["version"].toString();
  const bool sameImage=!runningImage.isEmpty()&&!installedImage.isEmpty()&&installedImage==runningImage;
  if(sameImage&&!installedVersion.isEmpty()&&!runningVersion.isEmpty()) {
   if(installedVersion==runningVersion) {
    if(!backup.isEmpty()) {
     // The new version has started from the path: the backup has done its job,
     // if it is still the file put.gd made. Anything else there is the user's;
     // keep the backup note while a file is still at that path (#3979).
     const auto path=backup["path"].toString();
     bool remove=false;
#ifdef Q_OS_UNIX
     const auto backupDir=QFileInfo(QFileInfo(path).absolutePath()).canonicalFilePath();
     const auto runningDir=QFileInfo(QFileInfo(runningImage).absolutePath()).canonicalFilePath();
     remove=!backupDir.isEmpty()&&backupDir==runningDir&&
      QFileInfo(path).fileName().startsWith(backupPrefix)&&isRecordedFile(path,backup);
#endif
     const bool removed=remove&&QFile::remove(path);
     const bool stillThere=!removed&&!path.isEmpty()&&(QFileInfo::exists(path)||QFileInfo(path).isSymLink());
#ifdef Q_OS_UNIX
     if(!path.isEmpty()) {
      const auto norm=normalizedEntry(path);
      if(!remove&&stillThere&&!keptList.contains(norm))keptList.append(norm);
      else if(!stillThere)keptList.removeAll(norm);
     }
#endif
     auto record=installed;
     record["backupRemoved"]=removed;
     record["settled"]=true;
     const QJsonValue nextBackup=stillThere?QJsonValue(backup):QJsonValue();
     if(state.value("installed")!=QJsonValue(record)||state.value("backup")!=nextBackup||!state.value("restored").isNull()) {
      state["installed"]=record;state["backup"]=nextBackup;state["restored"]=QJsonValue();changed=true;
     }
    } else if(!isSettled(state)) {
     // Already in place (method: "none"): no backup to remove, just mark settled.
     auto record=installed;
     record["settled"]=true;
     state["installed"]=record;state["restored"]=QJsonValue();changed=true;
    }
   } else if(reconcileObsolete(state,runningImage,runningVersion)) {
    changed=true;reconciled=true;
   }
  }
  QJsonArray keptArray;for(const auto& item:keptList)keptArray.append(item);
  if(keptArray.isEmpty()){if(state.contains("keptBackups")){state.remove("keptBackups");changed=true;}}
  else if(state.value("keptBackups")!=QJsonValue(keptArray)){state["keptBackups"]=keptArray;changed=true;}
  if(changed)writeState(stateRoot,state);
 }
 const bool openUpdate=unreadableState||
  !state.value("staging").toString().isEmpty()||
  !state.value("backup").toObject().isEmpty()||
  !state.value("restored").toObject().isEmpty()||
  (!state.value("installed").toObject().isEmpty()&&!isSettled(state))||
  (pendingBefore&&reconciled);
#ifdef Q_OS_UNIX
 QSet<QString> keptSet;for(const auto& item:keptList)keptSet.insert(normalizedEntry(item));
 if(!openUpdate)removeLeftoverBackups(runningImage,runningVersion,keptSet,ownedByUser);
#else
 Q_UNUSED(ownedByUser);
#endif
 return state;
}
}
