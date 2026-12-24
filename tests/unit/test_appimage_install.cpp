#include "app/AppImageInstall.h"
#include "fixtures/ElfImage.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMap>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
using namespace putgd;
namespace {
const QString nightly="zsync|https://app.put.gd/dl/nightly/appimage.zsync";
using putgd::test::elfImage;
void write(const QString& path,const QByteArray& bytes,QFile::Permissions permissions=QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner|QFile::ReadGroup|QFile::ExeGroup) {
 QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly|QIODevice::Truncate));QCOMPARE(file.write(bytes),bytes.size());file.close();QVERIFY(file.setPermissions(permissions));
}
QByteArray read(const QString& path) {QFile file(path);return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray{};}
QString hex(const QByteArray& bytes) {return QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());}
ino_t inode(const QString& path) {struct stat info{};return ::stat(QFile::encodeName(path).constData(),&info)==0?info.st_ino:0;}
mode_t mode(const QString& path) {struct stat info{};return ::stat(QFile::encodeName(path).constData(),&info)==0?(info.st_mode&07777):0;}
}
// The file half of the in-app AppImage update (#293 phase 3): what is checked,
// what is replaced, and what is never touched.
class AppImageInstallTest:public QObject {
 Q_OBJECT
private slots:
 void inspectsTheRunningImage() {
  QTemporaryDir dir;const auto path=dir.filePath("putgd-0.1.1-nightly.800-x86_64.AppImage");
  write(path,elfImage(nightly.toUtf8()));
  Error error;const auto image=appimage::inspect(path,1024,error);
  QVERIFY2(!error,qPrintable(error.message));
  QCOMPARE(image.path,QFileInfo(path).canonicalFilePath());QCOMPARE(image.directory,QFileInfo(path).canonicalPath());QCOMPARE(image.updateInformation,nightly);
  // A link to the image resolves to the file itself.
  const auto link=dir.filePath("put.gd.AppImage");QVERIFY(QFile::link(path,link));
  QCOMPARE(appimage::inspect(link,1024,error).path,image.path);
  // Not an AppImage, missing, relative.
  write(dir.filePath("plain"),"#!/bin/sh\n");
  for(const auto& bad:{dir.filePath("plain"),dir.filePath("missing"),QString("relative.AppImage"),QString()}){
   error={};appimage::inspect(bad,1024,error);QCOMPARE(error.code,QString("update_install_unavailable"));
  }
  // No room for another image.
  error={};appimage::inspect(path,qint64(1)<<60,error);QCOMPARE(error.code,QString("update_disk_full"));
 }
 // #412: an image put.gd must not replace is refused with the reason Settings
 // shows after "The update wasn't installed: ", and the file is left alone.
 // CI can't make another user's file or a read-only mount, so the system's
 // answers come through the Access seam.
 void refusesAnImageItMustNotReplace() {
  QTemporaryDir dir;const auto path=dir.filePath("putgd-0.1.1-nightly.800-x86_64.AppImage");const auto bytes=elfImage(nightly.toUtf8());write(path,bytes);
  const auto folder=QFileInfo(path).canonicalPath();
  QStringList asked;
  const appimage::Access allowed{
   [&](const QString& file){asked.append("owner "+file);return true;},
   [&](const QString& directory){asked.append("readOnly "+directory);return false;},
   [&](const QString& directory){asked.append("writable "+directory);return true;}};
  Error error;QVERIFY(!appimage::inspect(path,1024,error,allowed).path.isEmpty());QVERIFY(!error);
  // Each probe is asked about the file itself and its real folder.
  QCOMPARE(asked,(QStringList{"owner "+QFileInfo(path).canonicalFilePath(),"readOnly "+folder,"writable "+folder}));
  auto otherOwner=allowed;otherOwner.ownedByUser=[](const QString&){return false;};
  auto readOnly=allowed;readOnly.readOnly=[](const QString&){return true;};
  auto unwritable=allowed;unwritable.writable=[](const QString&){return false;};
  const QList<std::pair<appimage::Access,QString>> refusals{
   {otherOwner,"The AppImage belongs to another user, so put.gd won't replace it."},
   {readOnly,"The AppImage's folder is on a read-only file system."},
   {unwritable,"put.gd can't write to the AppImage's folder."}};
  for(const auto& [access,message]:refusals) {
   error={};const auto image=appimage::inspect(path,1024,error,access);
   QCOMPARE(error.code,QString("update_image_not_writable"));QCOMPARE(error.message,message);
   QCOMPARE(error.details,(QJsonObject{{"directory",folder}}));QVERIFY(image.path.isEmpty());
  }
  // Another user's file on a read-only file system: the owner is the reason given.
  auto both=otherOwner;both.readOnly=readOnly.readOnly;both.writable=unwritable.writable;
  error={};appimage::inspect(path,1024,error,both);QCOMPARE(error.message,refusals.first().second);
  // Refusing changes nothing in the folder.
  QCOMPARE(read(path),bytes);QCOMPARE(QDir(dir.path()).entryList(QDir::AllEntries|QDir::Hidden|QDir::NoDotAndDotDot),QStringList{QFileInfo(path).fileName()});
 }
 // The real answers behind the seam: this user's file and folder, a folder
 // without write access, and a read-only mount when the host has one.
 void hostAccessAsksTheSystem() {
  const auto host=appimage::hostAccess();
  QTemporaryDir dir;const auto folder=dir.filePath("ro");QVERIFY(QDir().mkdir(folder));
  const auto path=folder+"/putgd.AppImage";write(path,elfImage(nightly.toUtf8()));
  QVERIFY(host.ownedByUser(path));QVERIFY(!host.readOnly(folder));QVERIFY(host.writable(folder));
  if(::getuid()!=0) {
   // The root directory belongs to root.
   QVERIFY(!host.ownedByUser("/"));QVERIFY(!host.writable("/"));
   QVERIFY(QFile::setPermissions(folder,QFile::ReadOwner|QFile::ExeOwner));
   const auto restore=qScopeGuard([&]{QFile::setPermissions(folder,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);});
   QVERIFY(!host.writable(folder));
   Error error;appimage::inspect(path,1024,error);
   QCOMPARE(error.code,QString("update_image_not_writable"));QCOMPARE(error.message,QString("put.gd can't write to the AppImage's folder."));
  }
  // Any read-only mount this host has (a snap, /sys in a container) reads as one.
  QFile mounts("/proc/self/mounts");QVERIFY(mounts.open(QIODevice::ReadOnly));
  // A later mount on the same point covers an earlier one.
  QMap<QString,bool> readOnlyAt;
  for(const auto& line:QString::fromUtf8(mounts.readAll()).split('\n',Qt::SkipEmptyParts)) {
   const auto fields=line.split(' ');
   if(fields.size()>3&&fields[2]!="autofs"&&!fields[1].contains('\\'))readOnlyAt[fields[1]]=fields[3].split(',').contains("ro");
  }
  QString readOnlyMount;
  for(auto it=readOnlyAt.cbegin();it!=readOnlyAt.cend()&&readOnlyMount.isEmpty();++it)if(it.value()&&QFileInfo(it.key()).isDir())readOnlyMount=it.key();
  if(readOnlyMount.isEmpty())qInfo("No read-only mount on this host; the seam covers the refusal");
  else QVERIFY2(host.readOnly(readOnlyMount),qPrintable(readOnlyMount));
 }
 void readsTheReleaseLine() {
  const QByteArray sums="0000000000000000000000000000000000000000000000000000000000000001  putgd-0.1.1-nightly.801-x86_64.AppImage\n"
                        "00000000000000000000000000000000000000000000000000000000000000ff *putgd-0.1.1-nightly.801-x86_64.AppImage.zsync\n";
  QCOMPARE(appimage::sumsLine(sums,"putgd-0.1.1-nightly.801-x86_64.AppImage"),QString("0000000000000000000000000000000000000000000000000000000000000001"));
  QCOMPARE(appimage::sumsLine(sums,"putgd-0.1.1-nightly.801-x86_64.AppImage.zsync"),QString("00000000000000000000000000000000000000000000000000000000000000ff"));
  QVERIFY(appimage::sumsLine(sums,"putgd-0.1.1-nightly.801-x86_64").isEmpty());
  // Listed twice is ambiguous, upper case is not sha256sum's format.
  QVERIFY(appimage::sumsLine(sums+sums,"putgd-0.1.1-nightly.801-x86_64.AppImage").isEmpty());
  QVERIFY(appimage::sumsLine("00000000000000000000000000000000000000000000000000000000000000FF  a\n","a").isEmpty());
 }
 void verifiesHashMagicAndUpdateInformation() {
  QTemporaryDir dir;const auto path=dir.filePath("new");const auto bytes=elfImage(nightly.toUtf8(),"801");write(path,bytes);
  QVERIFY(!appimage::verify(path,hex(bytes),nightly));
  auto error=appimage::verify(path,hex("tampered"),nightly);QCOMPARE(error.code,QString("update_verification_failed"));QCOMPARE(error.details["check"].toString(),QString("sha256"));
  // Another channel's image is not this update, even with a matching hash.
  error=appimage::verify(path,hex(bytes),"zsync|https://app.put.gd/dl/stable/appimage.zsync");QCOMPARE(error.details["check"].toString(),QString("updateInformation"));
  auto plain=bytes;plain[8]=0;write(path,plain);
  error=appimage::verify(path,hex(plain),nightly);QCOMPARE(error.details["check"].toString(),QString("appimage"));
 }
 void swapsAtomicallyAndKeepsAHiddenBackup() {
  QTemporaryDir dir;const auto path=dir.filePath("putgd-0.1.1-nightly.800-x86_64.AppImage");
  const auto old=elfImage(nightly.toUtf8(),"800"),next=elfImage(nightly.toUtf8(),"801");
  write(path,old,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner|QFile::ReadGroup|QFile::ExeGroup|QFile::ReadOther|QFile::ExeOther);
  const auto beside=dir.filePath("putgd-0.1.1-nightly.799-x86_64.AppImage");write(beside,elfImage(nightly.toUtf8(),"799"));
  const auto oldInode=inode(path);
  Error error;const auto image=appimage::inspect(path,next.size(),error);QVERIFY(!error);
  const auto staging=dir.filePath(".putgd-update-AbC123");QVERIFY(QDir().mkdir(staging));
  const auto candidate=staging+"/new";write(candidate,next,QFile::ReadOwner|QFile::WriteOwner);
  const auto backup=appimage::swap(candidate,image,"0.1.1-nightly.800",error);
  QVERIFY2(!error,qPrintable(error.message));
  QCOMPARE(read(path),next);
  // Same mode as the old file, executable as before.
  QCOMPARE(mode(path),mode_t(0755));
  // The backup is the old inode, hidden from the login script's putgd-*.AppImage scan.
  QCOMPARE(QFileInfo(backup["path"].toString()).fileName(),QString(".putgd-update-backup-0.1.1-nightly.800.AppImage"));
  QCOMPARE(inode(backup["path"].toString()),oldInode);QCOMPARE(read(backup["path"].toString()),old);QCOMPARE(backup["copied"].toBool(),false);
  QCOMPARE(read(beside),elfImage(nightly.toUtf8(),"799"));
  QVERIFY(!QFileInfo::exists(candidate));
  // A second backup of the same version gets its own name; nothing is overwritten.
  write(candidate,elfImage(nightly.toUtf8(),"802"));
  const auto second=appimage::swap(candidate,image,"0.1.1-nightly.800",error);QVERIFY(!error);
  QCOMPARE(QFileInfo(second["path"].toString()).fileName(),QString(".putgd-update-backup-0.1.1-nightly.800-2.AppImage"));
  QCOMPARE(read(backup["path"].toString()),old);
 }
 void settlesOnlyWhatItRecorded() {
  QTemporaryDir dir;const auto path=dir.filePath("putgd.AppImage");write(path,elfImage(nightly.toUtf8(),"800"));
  Error error;const auto image=appimage::inspect(path,1,error);QVERIFY(!error);
  const auto candidate=dir.filePath("candidate");write(candidate,elfImage(nightly.toUtf8(),"801"));
  const auto backup=appimage::swap(candidate,image,"0.1.1-nightly.800",error);QVERIFY(!error);
  QTemporaryDir state;const auto staging=dir.filePath(".putgd-update-Xy12Zz");QVERIFY(QDir().mkdir(staging));write(staging+"/download.part","partial");
  QVERIFY(appimage::writeState(state.path(),{{"staging",staging},{"backup",backup},{"installed",QJsonObject{{"image",image.path},{"version","0.1.1-nightly.801"}}}}));
  // Still the old version running (no restart yet): the backup stays; the staging folder goes.
  auto settled=appimage::settle(state.path(),image.path,"0.1.1-nightly.800");
  QVERIFY(!QFileInfo::exists(staging));QVERIFY(settled["staging"].isNull());QVERIFY(QFileInfo::exists(backup["path"].toString()));
  QVERIFY(appimage::restartRequired(settled,image.path,"0.1.1-nightly.800"));
  // The new version started from the path: the backup goes and the install settles.
  settled=appimage::settle(state.path(),image.path,"0.1.1-nightly.801");
  QVERIFY(!QFileInfo::exists(backup["path"].toString()));QVERIFY(settled["backup"].isNull());
  QCOMPARE(settled["installed"].toObject()["backupRemoved"].toBool(),true);QCOMPARE(settled["installed"].toObject()["settled"].toBool(),true);
  QVERIFY(!appimage::restartRequired(settled,image.path,"0.1.1-nightly.801"));
  QCOMPARE(appimage::readState(state.path())["installed"].toObject()["version"].toString(),QString("0.1.1-nightly.801"));
  // A backup the user replaced is no longer put.gd's file: it stays, and settle keeps its note while the file is still there (#3979).
  write(candidate,elfImage(nightly.toUtf8(),"802"));
  const auto again=appimage::swap(candidate,image,"0.1.1-nightly.801",error);QVERIFY(!error);
  QVERIFY(QFile::remove(again["path"].toString()));write(again["path"].toString(),"the user's own file");
  QVERIFY(appimage::writeState(state.path(),{{"backup",again},{"installed",QJsonObject{{"image",image.path},{"version","0.1.1-nightly.802"}}}}));
  settled=appimage::settle(state.path(),image.path,"0.1.1-nightly.802");
  QCOMPARE(read(again["path"].toString()),QByteArray("the user's own file"));QCOMPARE(settled["backup"].toObject(),again);
  QCOMPARE(settled["installed"].toObject()["backupRemoved"].toBool(),false);QCOMPARE(settled["installed"].toObject()["settled"].toBool(),true);
  QVERIFY(!appimage::restartRequired(settled,image.path,"0.1.1-nightly.802"));
  // Once the user removes the replaced file, settle forgets the note.
  QVERIFY(QFile::remove(again["path"].toString()));
  settled=appimage::settle(state.path(),image.path,"0.1.1-nightly.802");
  QVERIFY(settled["backup"].isNull());QCOMPARE(settled["installed"].toObject()["settled"].toBool(),true);
 }
 // #3979: btrfs assigns a new st_dev per mount, so settle and moved-back
 // detection match path, inode, size and mtime without st_dev, while still
 // leaving changed or replaced files alone and keeping the backup note.
 void ignoresDeviceNumberButRefusesChangedOrReplacedBackups() {
  QTemporaryDir dir,state;const auto path=dir.filePath("putgd.AppImage");
  write(path,elfImage(nightly.toUtf8(),"800"));
  Error error;const auto image=appimage::inspect(path,1,error);QVERIFY(!error);
  const auto candidate=dir.filePath("candidate");
  // Different device number (as after a btrfs reboot), with device present in an old-style record.
  write(candidate,elfImage(nightly.toUtf8(),"801"));
  auto backup=appimage::swap(candidate,image,"26.1224.11580-nightly",error);QVERIFY(!error);
  backup["device"]=QString::number(backup["device"].toString().toULongLong()+1);
  QVERIFY(appimage::writeState(state.path(),{{"backup",backup},{"installed",QJsonObject{{"image",image.path},{"version","26.1224.11604-nightly"}}}}));
  auto settled=appimage::settle(state.path(),image.path,"26.1224.11604-nightly");
  QVERIFY(!QFileInfo::exists(backup["path"].toString()));QVERIFY(settled["backup"].isNull());
  QCOMPARE(settled["installed"].toObject()["backupRemoved"].toBool(),true);QCOMPARE(settled["installed"].toObject()["settled"].toBool(),true);
  // Record without a device field at all also settles cleanly.
  write(candidate,elfImage(nightly.toUtf8(),"802"));
  auto withoutDevice=appimage::swap(candidate,image,"26.1224.11604-nightly",error);QVERIFY(!error);
  withoutDevice.remove("device");
  QVERIFY(appimage::writeState(state.path(),{{"backup",withoutDevice},{"installed",QJsonObject{{"image",image.path},{"version","26.1224.11668-nightly"}}}}));
  settled=appimage::settle(state.path(),image.path,"26.1224.11668-nightly");
  QVERIFY(!QFileInfo::exists(withoutDevice["path"].toString()));QVERIFY(settled["backup"].isNull());
  QCOMPARE(settled["installed"].toObject()["backupRemoved"].toBool(),true);
  // Moved-back detection also ignores st_dev after a btrfs reboot.
  write(candidate,elfImage(nightly.toUtf8(),"803"));
  auto moveBack=appimage::swap(candidate,image,"26.1224.11668-nightly",error);QVERIFY(!error);
  moveBack["device"]=QString::number(moveBack["device"].toString().toULongLong()+7);
  QVERIFY(appimage::writeState(state.path(),{{"backup",moveBack},{"installed",QJsonObject{{"image",image.path},{"version","26.1224.11700-nightly"},{"previousVersion","26.1224.11668-nightly"}}}}));
  QCOMPARE(::rename(QFile::encodeName(moveBack["path"].toString()).constData(),QFile::encodeName(image.path).constData()),0);
  settled=appimage::settle(state.path(),image.path,"26.1224.11668-nightly");
  QVERIFY(settled["installed"].isNull());QVERIFY(settled["backup"].isNull());
  QCOMPARE(settled["restored"].toObject()["version"].toString(),QString("26.1224.11700-nightly"));
  // File changed in place (same inode, different size): stays and keeps the backup note.
  write(candidate,elfImage(nightly.toUtf8(),"804"));
  const auto resized=appimage::swap(candidate,image,"26.1224.11668-nightly",error);QVERIFY(!error);
  {QFile edited(resized["path"].toString());QVERIFY(edited.open(QIODevice::Append));QCOMPARE(edited.write("x"),1);}
  QVERIFY(appimage::writeState(state.path(),{{"backup",resized},{"installed",QJsonObject{{"image",image.path},{"version","26.1224.11701-nightly"}}}}));
  settled=appimage::settle(state.path(),image.path,"26.1224.11701-nightly");
  QVERIFY(QFileInfo::exists(resized["path"].toString()));QCOMPARE(settled["backup"].toObject(),resized);
  QCOMPARE(settled["installed"].toObject()["backupRemoved"].toBool(),false);QCOMPARE(settled["installed"].toObject()["settled"].toBool(),true);
  QVERIFY(QFile::remove(resized["path"].toString()));
  // File changed in place (same inode and size, different mtime): stays and keeps the backup note.
  write(candidate,elfImage(nightly.toUtf8(),"805"));
  const auto touched=appimage::swap(candidate,image,"26.1224.11701-nightly",error);QVERIFY(!error);
  const struct timespec shifted[2]={{touched["mtime"].toInteger()+60,0},{touched["mtime"].toInteger()+60,0}};
  QCOMPARE(::utimensat(AT_FDCWD,QFile::encodeName(touched["path"].toString()).constData(),shifted,AT_SYMLINK_NOFOLLOW),0);
  QVERIFY(appimage::writeState(state.path(),{{"backup",touched},{"installed",QJsonObject{{"image",image.path},{"version","26.1224.11702-nightly"}}}}));
  settled=appimage::settle(state.path(),image.path,"26.1224.11702-nightly");
  QVERIFY(QFileInfo::exists(touched["path"].toString()));QCOMPARE(settled["backup"].toObject(),touched);
  QCOMPARE(settled["installed"].toObject()["backupRemoved"].toBool(),false);QCOMPARE(settled["installed"].toObject()["settled"].toBool(),true);
  QVERIFY(QFile::remove(touched["path"].toString()));
  // File replaced with another inode (even with matching size and mtime): stays and keeps the backup note.
  write(candidate,elfImage(nightly.toUtf8(),"806"));
  const auto replaced=appimage::swap(candidate,image,"26.1224.11702-nightly",error);QVERIFY(!error);
  const auto savedBytes=read(replaced["path"].toString());
  const auto fresh=dir.filePath("fresh-copy");write(fresh,savedBytes);
  const struct timespec originalTime[2]={{replaced["mtime"].toInteger(),0},{replaced["mtime"].toInteger(),0}};
  QCOMPARE(::utimensat(AT_FDCWD,QFile::encodeName(fresh).constData(),originalTime,AT_SYMLINK_NOFOLLOW),0);
  QCOMPARE(::rename(QFile::encodeName(fresh).constData(),QFile::encodeName(replaced["path"].toString()).constData()),0);
  QVERIFY(inode(replaced["path"].toString())!=replaced["inode"].toString().toULongLong());
  QVERIFY(appimage::writeState(state.path(),{{"backup",replaced},{"installed",QJsonObject{{"image",image.path},{"version","26.1224.11703-nightly"}}}}));
  settled=appimage::settle(state.path(),image.path,"26.1224.11703-nightly");
  QVERIFY(QFileInfo::exists(replaced["path"].toString()));QCOMPARE(settled["backup"].toObject(),replaced);
  QCOMPARE(settled["installed"].toObject()["backupRemoved"].toBool(),false);
  // External update after a settled install whose backup note was kept still clears cleanly without a restart loop,
  // and the user-replaced AppImage backup survives both the external update and later settled in-app updates (S1).
  settled=appimage::settle(state.path(),image.path,"26.1224.11704-nightly");
  QVERIFY(settled["installed"].isNull());QVERIFY(settled["backup"].isNull());
  QVERIFY(!appimage::restartRequired(settled,image.path,"26.1224.11704-nightly"));
  QVERIFY(QFileInfo::exists(replaced["path"].toString()));
  // A subsequent in-app update settles its own backup while leaving the previously replaced backup intact.
  write(candidate,elfImage(nightly.toUtf8(),"807"));
  const auto nextBackup=appimage::swap(candidate,image,"26.1224.11704-nightly",error);QVERIFY(!error);
  auto nextState=appimage::readState(state.path());
  nextState["backup"]=nextBackup;nextState["installed"]=QJsonObject{{"image",image.path},{"version","26.1224.11705-nightly"}};
  QVERIFY(appimage::writeState(state.path(),nextState));
  settled=appimage::settle(state.path(),image.path,"26.1224.11705-nightly");
  QVERIFY(!QFileInfo::exists(nextBackup["path"].toString()));
  QVERIFY(QFileInfo::exists(replaced["path"].toString()));
  // Once the user deletes the replaced file, settle prunes it from keptBackups.
  QVERIFY(QFile::remove(replaced["path"].toString()));
  settled=appimage::settle(state.path(),image.path,"26.1224.11705-nightly");
  QVERIFY(!settled.contains("keptBackups"));
 }
 // #3979: files left behind by earlier updates are removed only when every
 // safety condition holds; if any single condition fails, the file stays.
 void removesLeftoverBackupsOnlyWhenEveryConditionFits() {
  QTemporaryDir dir,state;const auto path=dir.filePath("put.gd.AppImage");
  write(path,elfImage(nightly.toUtf8(),"11668"));
  const auto running=QFileInfo(path).canonicalFilePath();
  const auto appBytes=elfImage(nightly.toUtf8(),"old");
  // Positive case: two older leftover backups beside the running AppImage with a settled state (the #3979 state).
  const auto older1=dir.filePath(".putgd-update-backup-26.1224.11580-nightly.AppImage");
  const auto older2=dir.filePath(".putgd-update-backup-26.1224.11604-nightly.AppImage");
  write(older1,appBytes);write(older2,appBytes);
  QVERIFY(appimage::writeState(state.path(),{{"backup",QJsonValue()},
   {"installed",QJsonObject{{"image",running},{"version","26.1224.11668-nightly"},{"backupRemoved",false},{"settled",true}}}}));
  appimage::settle(state.path(),running,"26.1224.11668-nightly");
  QVERIFY(!QFileInfo::exists(older1));QVERIFY(!QFileInfo::exists(older2));
  QVERIFY(QFileInfo::exists(running));
  // Positive case with empty state (no update-install.json at all).
  QTemporaryDir emptyState;
  write(older1,appBytes);
  appimage::settle(emptyState.path(),running,"26.1224.11668-nightly");
  QVERIFY(!QFileInfo::exists(older1));
  // Every single negative condition leaves the file untouched:
  // 1. Name does not fit .putgd-update-backup-VERSION.AppImage.
  const QStringList wrongNames{
   dir.filePath(".putgd-update-backup-26.1224.11580-nightly-2.AppImage"),
   dir.filePath(".putgd-update-backup-previous.AppImage"),
   dir.filePath(".putgd-update-backup-26.1224.11580-nightly.AppImage.bak"),
   dir.filePath("putgd-update-backup-26.1224.11580-nightly.AppImage"),
   dir.filePath("putgd-26.1224.11580-nightly-x86_64.AppImage")};
  for(const auto& p:wrongNames)write(p,appBytes);
  // 2. Not in the running AppImage's folder (in a subfolder).
  QVERIFY(QDir().mkdir(dir.filePath("sub")));
  const auto inSub=dir.filePath("sub/.putgd-update-backup-26.1224.11580-nightly.AppImage");write(inSub,appBytes);
  // 3. Not a regular file (symlink and directory).
  const auto target=dir.filePath("real-target.AppImage");write(target,appBytes);
  const auto symlink=dir.filePath(".putgd-update-backup-26.1224.11581-nightly.AppImage");QVERIFY(QFile::link(target,symlink));
  const auto subDir=dir.filePath(".putgd-update-backup-26.1224.11582-nightly.AppImage");QVERIFY(QDir().mkdir(subDir));
  // 4. More than one hard link.
  const auto linked=dir.filePath(".putgd-update-backup-26.1224.11583-nightly.AppImage");write(linked,appBytes);
  const auto hardLink=dir.filePath("kept-hardlink.AppImage");
  QCOMPARE(::link(QFile::encodeName(linked).constData(),QFile::encodeName(hardLink).constData()),0);
  // 5. Not really an AppImage (plain file and ELF without AI\x02 magic).
  const auto plain=dir.filePath(".putgd-update-backup-26.1224.11584-nightly.AppImage");write(plain,"not an appimage");
  auto badElf=appBytes;badElf[8]=0;
  const auto nonAiElf=dir.filePath(".putgd-update-backup-26.1224.11585-nightly.AppImage");write(nonAiElf,badElf);
  // 6. Version not older than the running version (same or newer).
  const auto sameVer=dir.filePath(".putgd-update-backup-26.1224.11668-nightly.AppImage");write(sameVer,appBytes);
  const auto newerVer=dir.filePath(".putgd-update-backup-26.1225.12000-nightly.AppImage");write(newerVer,appBytes);
  appimage::settle(emptyState.path(),running,"26.1224.11668-nightly");
  for(const auto& p:wrongNames)QVERIFY2(QFileInfo::exists(p),qPrintable(p));
  QVERIFY(QFileInfo::exists(inSub));
  QVERIFY(QFileInfo(symlink).isSymLink());QVERIFY(QFileInfo::exists(target));
  QVERIFY(QFileInfo(subDir).isDir());
  QVERIFY(QFileInfo::exists(linked));QVERIFY(QFileInfo::exists(hardLink));
  QVERIFY(QFileInfo::exists(plain));QVERIFY(QFileInfo::exists(nonAiElf));
  QVERIFY(QFileInfo::exists(sameVer));QVERIFY(QFileInfo::exists(newerVer));
  // 7. Not owned by this user (via ownedByUser seam).
  write(older1,appBytes);
  appimage::settle(emptyState.path(),running,"26.1224.11668-nightly",[](const QString&){return false;});
  QVERIFY(QFileInfo::exists(older1));
  // 8. Non-release running version does not remove backups.
  appimage::settle(emptyState.path(),running,"26.1224.11668-dev+g1234");
  QVERIFY(QFileInfo::exists(older1));
  // 9. An update or way back is open (pending restart, kept backup, staging, restored, unreadable state).
  // 9a. Pending restart.
  QVERIFY(appimage::writeState(state.path(),{{"backup",QJsonValue()},
   {"installed",QJsonObject{{"image",running},{"version","26.1224.11700-nightly"}}}}));
  appimage::settle(state.path(),running,"26.1224.11668-nightly");
  QVERIFY(QFileInfo::exists(older1));
  // 9b. Kept backup note from a comparison failure.
  const auto keptOther=dir.filePath(".putgd-update-backup-26.1224.11590-nightly.AppImage");write(keptOther,"user file");
  QVERIFY(appimage::writeState(state.path(),{
   {"backup",QJsonObject{{"path",keptOther},{"inode","999999"},{"size",1},{"mtime",1}}},
   {"installed",QJsonObject{{"image",running},{"version","26.1224.11668-nightly"},{"settled",true}}}}));
  appimage::settle(state.path(),running,"26.1224.11668-nightly");
  QVERIFY(QFileInfo::exists(older1));QVERIFY(QFileInfo::exists(keptOther));
  // 9c. Open staging folder that cannot be removed.
  const auto openStaging=dir.filePath(".putgd-update-OpEn12");QVERIFY(QDir().mkpath(openStaging+"/nested"));
  QVERIFY(appimage::writeState(state.path(),{{"staging",openStaging}}));
  appimage::settle(state.path(),running,"26.1224.11668-nightly");
  QVERIFY(QFileInfo::exists(older1));
  QVERIFY(QDir(openStaging).removeRecursively());
  // 9d. Open rollback (restored).
  QVERIFY(appimage::writeState(state.path(),{{"restored",QJsonObject{{"image",running},{"version","26.1224.11700-nightly"},{"runningVersion","26.1224.11668-nightly"}}}}));
  appimage::settle(state.path(),running,"26.1224.11668-nightly");
  QVERIFY(QFileInfo::exists(older1));
  // 9e. Unreadable / future-schema update-install.json.
  QTemporaryDir badState;
  write(appimage::statePath(badState.path()),R"({"schemaVersion":99})");
  appimage::settle(badState.path(),running,"26.1224.11668-nightly");
  QVERIFY(QFileInfo::exists(older1));
 }
 // #2334: once an in-app update settled, a later external update (upgrade or
 // downgrade at the same path) clears the stale record instead of looping on restart.
 void clearsSettledInstallAfterExternalUpdate() {
  QTemporaryDir dir,state;const auto path=dir.filePath("putgd.AppImage");
  write(path,elfImage(nightly.toUtf8(),"800"));
  Error error;const auto image=appimage::inspect(path,1,error);QVERIFY(!error);
  const auto v801=elfImage(nightly.toUtf8(),"801");
  const auto candidate=dir.filePath("candidate");write(candidate,v801);
  const auto backup=appimage::swap(candidate,image,"26.1203.1-nightly",error);QVERIFY(!error);
  QVERIFY(appimage::writeState(state.path(),{{"backup",backup},
   {"installed",QJsonObject{{"image",image.path},{"version","26.1204.1-nightly"},{"previousVersion","26.1203.1-nightly"},{"sha256",hex(v801)}}},
   {"restored",QJsonObject{{"image",image.path},{"version","26.1203.0-nightly"},{"runningVersion","26.1203.1-nightly"}}}}));
  // First start of 26.1204 settles the in-app update and drops any stale restored marker.
  auto settled=appimage::settle(state.path(),image.path,"26.1204.1-nightly");
  QVERIFY(settled["installed"].toObject()["settled"].toBool());QVERIFY(settled["restored"].isNull());
  // External upgrade (e.g. Gear Lever) to 26.1205 at the same path.
  QVERIFY(!appimage::restartRequired(settled,image.path,"26.1205.1-nightly"));
  auto upgraded=appimage::settle(state.path(),image.path,"26.1205.1-nightly");
  QVERIFY(upgraded["installed"].isNull());QVERIFY(upgraded["backup"].isNull());QVERIFY(upgraded["restored"].isNull());
  QVERIFY(appimage::readState(state.path())["installed"].isNull());
  QVERIFY(!appimage::restartRequired(upgraded,image.path,"26.1205.1-nightly"));
  // External downgrade back to 26.1203 after a settled install clears too.
  QVERIFY(appimage::writeState(state.path(),{{"backup",QJsonValue()},
   {"installed",QJsonObject{{"image",image.path},{"version","26.1204.1-nightly"},{"settled",true},{"backupRemoved",true}}}}));
  auto downgraded=appimage::settle(state.path(),image.path,"26.1203.1-nightly");
  QVERIFY(downgraded["installed"].isNull());QVERIFY(!appimage::restartRequired(downgraded,image.path,"26.1203.1-nightly"));
  // Legacy settled state from builds before #2334 (backupRemoved true or false, no settled key).
  for(const bool removed:{true,false}) {
   QVERIFY(appimage::writeState(state.path(),{{"backup",QJsonValue()},
    {"installed",QJsonObject{{"image",image.path},{"version","26.1204.1-nightly"},{"backupRemoved",removed}}}}));
   QVERIFY(!appimage::restartRequired(appimage::readState(state.path()),image.path,"26.1205.1-nightly"));
   const auto cleared=appimage::settle(state.path(),image.path,"26.1205.1-nightly");
   QVERIFY(cleared["installed"].isNull());QVERIFY(!appimage::restartRequired(cleared,image.path,"26.1205.1-nightly"));
  }
 }
 // method: "none" writes backup: null when the target image is already on disk;
 // it still requires a restart until the new version runs, then settles cleanly.
 void settlesAlreadyInPlaceInstallAndClearsAfterExternalUpdate() {
  QTemporaryDir dir,state;const auto path=dir.filePath("putgd.AppImage");
  const auto v801=elfImage(nightly.toUtf8(),"801");write(path,v801);
  Error error;const auto image=appimage::inspect(path,1,error);QVERIFY(!error);
  QVERIFY(appimage::writeState(state.path(),{{"backup",QJsonValue()},
   {"installed",QJsonObject{{"image",image.path},{"version","26.1204.1-nightly"},{"previousVersion","26.1203.1-nightly"},{"method","none"},{"sha256",hex(v801)}}}}));
  // Before restart, running the old version with v801 on disk still waits for a restart.
  auto waiting=appimage::settle(state.path(),image.path,"26.1203.1-nightly");
  QVERIFY(appimage::restartRequired(waiting,image.path,"26.1203.1-nightly"));
  QCOMPARE(waiting["installed"].toObject()["version"].toString(),QString("26.1204.1-nightly"));
  // First start of 26.1204 marks settled without falsely claiming a backup was removed.
  auto settled=appimage::settle(state.path(),image.path,"26.1204.1-nightly");
  QCOMPARE(settled["installed"].toObject()["settled"].toBool(),true);
  QVERIFY(!settled["installed"].toObject().contains("backupRemoved"));
  QCOMPARE(settled["installed"].toObject()["version"].toString(),QString("26.1204.1-nightly"));
  QVERIFY(!appimage::restartRequired(settled,image.path,"26.1204.1-nightly"));
  // A subsequent external update clears the settled method:"none" record.
  auto external=appimage::settle(state.path(),image.path,"26.1205.1-nightly");
  QVERIFY(external["installed"].isNull());QVERIFY(!appimage::restartRequired(external,image.path,"26.1205.1-nightly"));
 }
 // Pending restart replaced externally before restart: if the file on disk no
 // longer matches installed.sha256, clear the obsolete state and keep the backup file.
 void clearsPendingInstallWhenImageReplacedExternally() {
  QTemporaryDir dir,state;const auto path=dir.filePath("putgd.AppImage");
  const auto v800=elfImage(nightly.toUtf8(),"800"),v801=elfImage(nightly.toUtf8(),"801"),v802=elfImage(nightly.toUtf8(),"802");
  write(path,v800);
  Error error;const auto image=appimage::inspect(path,1,error);QVERIFY(!error);
  const auto candidate=dir.filePath("candidate");write(candidate,v801);
  const auto backup=appimage::swap(candidate,image,"26.1203.1-nightly",error);QVERIFY(!error);
  const QJsonObject pending{{"image",image.path},{"version","26.1204.1-nightly"},{"previousVersion","26.1203.1-nightly"},{"sha256",hex(v801)}};
  QVERIFY(appimage::writeState(state.path(),{{"backup",backup},{"installed",pending}}));
  // While v801 is still on disk, running 26.1203 keeps waiting for restart.
  auto waiting=appimage::settle(state.path(),image.path,"26.1203.1-nightly");
  QVERIFY(appimage::restartRequired(waiting,image.path,"26.1203.1-nightly"));QVERIFY(QFileInfo::exists(backup["path"].toString()));
  // External updater replaces the AppImage with v802 before restart.
  write(image.path,v802);
  auto cleared=appimage::settle(state.path(),image.path,"26.1205.1-nightly");
  QVERIFY(cleared["installed"].isNull());QVERIFY(cleared["backup"].isNull());QVERIFY(cleared["restored"].isNull());
  QVERIFY(!appimage::restartRequired(cleared,image.path,"26.1205.1-nightly"));
  // The backup stays untouched because 26.1204 never started (docs/design/updates.md).
  QVERIFY(QFileInfo::exists(backup["path"].toString()));QCOMPARE(read(backup["path"].toString()),v800);
  // Same for a pending method:"none" install replaced externally before restart.
  QVERIFY(appimage::writeState(state.path(),{{"backup",QJsonValue()},
   {"installed",QJsonObject{{"image",image.path},{"version","26.1204.1-nightly"},{"method","none"},{"sha256",hex(v801)}}}}));
  cleared=appimage::settle(state.path(),image.path,"26.1205.1-nightly");
  QVERIFY(cleared["installed"].isNull());QVERIFY(!appimage::restartRequired(cleared,image.path,"26.1205.1-nightly"));
  // An unreadable/missing image path does not spuriously clear a pending install.
  QVERIFY(appimage::writeState(state.path(),{{"backup",backup},{"installed",pending}}));
  QVERIFY(QFile::remove(image.path));
  const auto kept=appimage::settle(state.path(),image.path,"26.1203.1-nightly");
  QCOMPARE(kept["installed"].toObject()["version"].toString(),QString("26.1204.1-nightly"));
  QVERIFY(appimage::restartRequired(kept,image.path,"26.1203.1-nightly"));
 }
 // #412: the new version didn't start, so the user moved the backup back
 // (docs/design/updates.md, "If the new version won't start"). The old version's
 // next start forgets the install instead of waiting for a restart.
 void forgetsAnUpdateWhoseBackupWasMovedBack() {
  QTemporaryDir dir;const auto path=dir.filePath("putgd-0.1.1-nightly.800-x86_64.AppImage");const auto old=elfImage(nightly.toUtf8(),"800");write(path,old);
  Error error;const auto image=appimage::inspect(path,1,error);QVERIFY(!error);
  const auto candidate=dir.filePath("candidate");write(candidate,elfImage(nightly.toUtf8(),"801"));
  const auto backup=appimage::swap(candidate,image,"0.1.1-nightly.800",error);QVERIFY(!error);
  QTemporaryDir state;const QJsonObject installed{{"image",image.path},{"version","0.1.1-nightly.801"},{"previousVersion","0.1.1-nightly.800"}};
  QVERIFY(appimage::writeState(state.path(),{{"backup",backup},{"installed",installed}}));
  // The guide's command: mv .putgd-update-backup-VERSION.AppImage over the image.
  QCOMPARE(::rename(QFile::encodeName(backup["path"].toString()).constData(),QFile::encodeName(image.path).constData()),0);
  const auto settled=appimage::settle(state.path(),image.path,"0.1.1-nightly.800");
  QVERIFY(settled["installed"].isNull());QVERIFY(settled["backup"].isNull());
  QCOMPARE(settled["restored"].toObject(),(QJsonObject{{"image",image.path},{"version","0.1.1-nightly.801"},{"runningVersion","0.1.1-nightly.800"}}));
  QCOMPARE(appimage::readState(state.path())["restored"],settled["restored"]);
  QCOMPARE(read(image.path),old);QCOMPARE(QDir(dir.path()).entryList(QDir::AllEntries|QDir::Hidden|QDir::NoDotAndDotDot),QStringList{QFileInfo(path).fileName()});
  // Without a recorded sha256, a copy put back (not the recorded backup inode)
  // proves nothing: it does not match movedBack and the install still waits.
  write(candidate,elfImage(nightly.toUtf8(),"801"));
  const auto again=appimage::swap(candidate,image,"0.1.1-nightly.800",error);QVERIFY(!error);
  QVERIFY(appimage::writeState(state.path(),{{"backup",again},{"installed",installed}}));
  QVERIFY(QFile::remove(image.path));QVERIFY(QFile::copy(again["path"].toString(),image.path));
  const auto waiting=appimage::settle(state.path(),image.path,"0.1.1-nightly.800");
  QCOMPARE(waiting["installed"].toObject()["version"].toString(),QString("0.1.1-nightly.801"));QCOMPARE(waiting["backup"].toObject(),again);QVERIFY(QFileInfo::exists(again["path"].toString()));
 }
 void removesOnlyItsOwnStagingFolders() {
  QTemporaryDir dir;
  const auto ours=dir.filePath(".putgd-update-AbC123");QVERIFY(QDir().mkdir(ours));write(ours+"/seed.AppImage","x");write(ours+"/.zs-old","y");
  QVERIFY(appimage::removeStaging(ours));QVERIFY(!QFileInfo::exists(ours));
  const auto other=dir.filePath("Applications");QVERIFY(QDir().mkdir(other));write(other+"/keep","x");
  QVERIFY(!appimage::removeStaging(other));QVERIFY(QFileInfo::exists(other+"/keep"));
  // A folder inside means it is not what the install made.
  const auto nested=dir.filePath(".putgd-update-Nest12");QVERIFY(QDir().mkpath(nested+"/inner"));write(nested+"/inner/keep","x");
  QVERIFY(!appimage::removeStaging(nested));QVERIFY(QFileInfo::exists(nested+"/inner/keep"));
  const auto link=dir.filePath(".putgd-update-Link12");QVERIFY(QFile::link(other,link));
  QVERIFY(!appimage::removeStaging(link));QVERIFY(QFileInfo::exists(other+"/keep"));
 }
};
QTEST_GUILESS_MAIN(AppImageInstallTest)
#include "test_appimage_install.moc"
