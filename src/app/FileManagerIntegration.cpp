#include "FileManagerIntegration.h"
#include "FileManagerTemplates.h"
#include "LoginStartScript.h"
#include "LoginStartup.h"
#include "core/Log.h"
#include "core/SaveFile.h"
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStringDecoder>
#include <QDateTime>
#include <sys/stat.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <grp.h>
#include <optional>
#include <pwd.h>
#include <unistd.h>
#include <algorithm>
#include "putgd/strings/resident.h"
namespace putgd {
namespace {
const QString marker=QStringLiteral("X-putgd-Managed=true");
constexpr auto programMode=QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner|QFile::ReadGroup|QFile::ExeGroup|QFile::ReadOther|QFile::ExeOther;
constexpr auto dataMode=QFile::ReadOwner|QFile::WriteOwner|QFile::ReadGroup|QFile::ReadOther;
constexpr auto modeBits=QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner|QFile::ReadGroup|QFile::WriteGroup|QFile::ExeGroup|
 QFile::ReadOther|QFile::WriteOther|QFile::ExeOther;
constexpr qint64 textLimit=4*1024*1024;
const QString scriptName=putgd::strings::resident::file_manager_integration::script_name();
const QString encryptedScriptName=putgd::strings::resident::file_manager_integration::encrypted_script_name(); // #2119
const QString folioDir=QStringLiteral("folio/plugins/putgd");
const QString folioManifestRel=QStringLiteral("folio/plugins/putgd/manifest.json");
const QString folioUploadRel=QStringLiteral("folio/plugins/putgd/upload");

QString hash(const QString& text) {return QString::fromLatin1(QCryptographicHash::hash(text.toUtf8(),QCryptographicHash::Sha256).toHex());}
QString bytesHash(const QByteArray& bytes) {return QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());}
bool plain(const QString& value) {static const QRegularExpression safe("^[A-Za-z0-9/._+-]+$");return safe.match(value).hasMatch();}
QString shellQuoted(QString value) {return "'"+value.replace("'","'\\''")+"'";}
QString shellWord(const QString& value) {return plain(value)?value:shellQuoted(value);}
QString keyFileEscaped(QString value) {value.replace("\\","\\\\");value.replace("\t","\\t");return value;}
// An Exec program for GDesktopAppInfo and KIO: desktop-entry quoting, then
// desktop-string escaping, which is decoded first.
QString desktopExec(QString value) {
 if(plain(value))return value;
 value.replace("\\","\\\\");value.replace("\"","\\\"");value.replace("$","\\$");value.replace("`","\\`");value.replace("%","%%");
 return "\""+keyFileEscaped(value)+"\"";
}
// Nemo and libfm expand their own % codes, then split the line as a shell does.
QString shellExec(const QString& value) {
 if(plain(value))return value;
 auto quoted=shellQuoted(value);quoted.replace("%","%%");
 return keyFileEscaped(quoted);
}
bool singleLine(const QString& value) {return !value.contains('\n')&&!value.contains('\r');}
bool ownedByUser(const QFileInfo& info) {return info.ownerId()==::getuid();}
QByteArray readSmall(const QString& path,bool* ok=nullptr) {
 QFile file(path);
 const auto opened=file.open(QIODevice::ReadOnly)&&file.size()<=textLimit;
 if(ok)*ok=opened;
 return opened?file.readAll():QByteArray{};
}
bool managedFile(const QString& path) {
 const QFileInfo info(path);
 return info.isFile()&&!info.isSymLink()&&ownedByUser(info)&&readSmall(path).contains(marker.toUtf8());
}

enum class Write {Written,Unchanged,Conflict,Failed};
// Atomic, with an explicit mode. A file put.gd did not write is left alone.
Write commit(const QString& path,const QByteArray& bytes,QFile::Permissions mode,bool requireMarker=true) {
 const QFileInfo info(path);
 if(info.exists()||info.isSymLink()) {
  if(info.isSymLink()||!info.isFile()||(requireMarker&&!managedFile(path)))return Write::Conflict;
  bool ok=false;const auto current=readSmall(path,&ok);
  if(ok&&current==bytes&&(info.permissions()&modeBits)==mode)return Write::Unchanged;
 }
 if(!QDir().mkpath(info.path()))return Write::Failed;
 QSaveFile file(path);file.setDirectWriteFallback(false);
 if(!file.open(QIODevice::WriteOnly)||!file.setPermissions(mode)||file.write(bytes)!=bytes.size()||!putgd::commitSaved(file))return Write::Failed;
 return Write::Written;
}
// Remove a file put.gd owns: in its own folder any regular file of this user,
// elsewhere only one that carries the managed marker.
bool removeOwned(const QString& path,const QString& ownDirectory) {
 const QFileInfo info(path);
 if(!info.exists()&&!info.isSymLink())return false;
 const auto own=QDir::cleanPath(path).startsWith(QDir::cleanPath(ownDirectory)+'/');
 if(info.isSymLink()||!info.isFile()||!ownedByUser(info)||(!own&&!managedFile(path)))return false;
 return QFile::remove(path);
}

// The owned-files record: line based, so the launcher's shell cleanup reads it too.
struct Record {
 QString id,image,updateInformation,cosmic;
 QStringList files,cosmicLines; // #2119: one line per COSMIC entry
 // #2132: the SHA-256 of each entry file put.gd wrote outside its own folder, as written; a
 // removal deletes such a file only while it still has these bytes ("hash <hex> <path>").
 QHash<QString,QString> hashes;

};
Record readRecord(const QString& path) {
 Record record;
 if(!managedFile(path))return record;
 const auto lines=QString::fromUtf8(readSmall(path)).split('\n');
 if(!lines.contains("# "+marker))return record;
 for(const auto& line:lines) {
  const auto value=[&](const QString& key){return line.mid(key.size());};
  if(line.startsWith("# X-putgd-IntegrationId="))record.id=value("# X-putgd-IntegrationId=");
  else if(line.startsWith("file "))record.files<<value("file ");
  else if(line.startsWith("hash ")){const auto rest=value("hash ");const auto space=rest.indexOf(' ');if(space==64)record.hashes.insert(rest.mid(65),rest.left(64));}
  else if(line.startsWith("image "))record.image=value("image ");
  else if(line.startsWith("update "))record.updateInformation=value("update ");
  else if(line.startsWith("cosmic-line "))record.cosmicLines<<value("cosmic-line ");
  else if(line.startsWith("cosmic "))record.cosmic=value("cosmic ");
 }
 return record;
}
QByteArray recordText(const Record& record) {
 QString text="# put.gd file manager integration (#1105): the files put.gd owns. put.gd\n# rewrites this list; edits are replaced.\n# "+marker+'\n';
 if(!record.id.isEmpty())text+="# X-putgd-IntegrationId="+record.id+'\n';
 if(!record.image.isEmpty())text+="image "+record.image+'\n';
 if(!record.updateInformation.isEmpty())text+="update "+record.updateInformation+'\n';
 for(const auto& file:record.files)text+="file "+file+'\n';
 for(const auto& file:record.files)if(record.hashes.contains(file))text+="hash "+record.hashes.value(file)+' '+file+'\n';
 if(!record.cosmic.isEmpty())text+="cosmic "+record.cosmic+'\n';
 // After the cosmic line: the launcher's shell cleanup removes each as it reads it.
 for(const auto& line:record.cosmicLines)text+="cosmic-line "+line+'\n';
 return text.toUtf8();
}

// COSMIC Files' context_actions value, Vec<ContextActionPreset> in RON
// (cosmic-files src/context_action.rs, epoch-1.0.10 to 1.11.0): fields name,
// confirm, selection (Any, Files, Folders, or their lowercase aliases) and
// steps, each optional. Strict: anything else (unknown fields, other values,
// extensions) is unparseable, so put.gd never rewrites a list it can't read.
// Every preset keeps its source span; edits splice text, so other entries keep
// their bytes, comments and layout.
struct Preset {
 QString name,selection=QStringLiteral("Any");
 bool confirm=false;
 QStringList steps;
 qsizetype start=0,end=0,comma=-1;
 bool sameValue(const Preset& other) const {return name==other.name&&selection==other.selection&&confirm==other.confirm&&steps==other.steps;}
};
struct PresetList {bool ok=false;qsizetype close=-1;QList<Preset> presets;};
class RonReader {
public:
 explicit RonReader(const QString& text):text_(text) {}
 PresetList read() {
  PresetList list;
  if(!skip())return list;
  if(at_==text_.size()) {list.ok=true;return list;} // an empty value: no list yet
  if(!take('['))return list;
  for(;;) {
   if(!skip())return list;
   if(take(']'))break;
   Preset preset;
   if(!readPreset(preset)||!skip())return list;
   if(take(',')) {preset.comma=at_-1;list.presets<<preset;continue;}
   list.presets<<preset;
   if(!skip()||!take(']'))return list;
   break;
  }
  list.close=at_-1;
  list.ok=skip()&&at_==text_.size();
  return list;
 }
private:
 const QString& text_;
 qsizetype at_=0;
 bool take(QChar c) {if(at_<text_.size()&&text_[at_]==c) {++at_;return true;}return false;}
 bool skip() {
  while(at_<text_.size()) {
   const auto c=text_[at_];
   if(c==' '||c=='\t'||c=='\n'||c=='\r'||c=='\v'||c=='\f') {++at_;continue;}
   if(c=='/'&&at_+1<text_.size()&&text_[at_+1]=='/') {while(at_<text_.size()&&text_[at_]!='\n')++at_;continue;}
   if(c=='/'&&at_+1<text_.size()&&text_[at_+1]=='*') {
    at_+=2;int depth=1;
    while(depth>0) {
     if(at_+1>=text_.size())return false;
     if(text_[at_]=='/'&&text_[at_+1]=='*') {++depth;at_+=2;}
     else if(text_[at_]=='*'&&text_[at_+1]=='/') {--depth;at_+=2;}
     else ++at_;
    }
    continue;
   }
   break;
  }
  return true;
 }
 bool identifier(QString& out) {
  const auto start=at_;
  while(at_<text_.size()&&(text_[at_].isLetterOrNumber()||text_[at_]=='_')&&text_[at_].unicode()<0x80)++at_;
  out=text_.mid(start,at_-start);
  return !out.isEmpty()&&!out[0].isDigit();
 }
 bool string(QString& out) {
  out.clear();
  if(take('r')) {
   int hashes=0;while(take('#'))++hashes;
   if(!take('"'))return false;
   const auto close=QString('"')+QString(hashes,'#');
   const auto end=text_.indexOf(close,at_);
   if(end<0)return false;
   out=text_.mid(at_,end-at_);at_=end+close.size();
   return true;
  }
  if(!take('"'))return false;
  while(at_<text_.size()) {
   const auto c=text_[at_++];
   if(c=='"')return true;
   if(c!='\\') {out+=c;continue;}
   if(at_>=text_.size())return false;
   const auto e=text_[at_++];
   if(e=='"'||e=='\\'||e=='\'')out+=e;
   else if(e=='n')out+='\n';
   else if(e=='r')out+='\r';
   else if(e=='t')out+='\t';
   else if(e=='0')out+=QChar(0);
   else if(e=='b')out+='\b';
   else if(e=='f')out+='\f';
   else if(e=='x') {
    bool ok=false;const auto code=text_.mid(at_,2).toUInt(&ok,16);
    if(!ok||at_+2>text_.size()||code>0x7f)return false;
    out+=QChar(code);at_+=2;
   } else if(e=='u') {
    if(!take('{'))return false;
    const auto end=text_.indexOf('}',at_);
    bool ok=false;const auto code=end<0||end-at_<1||end-at_>6?0u:text_.mid(at_,end-at_).toUInt(&ok,16);
    if(!ok||code>0x10ffff||(code>=0xd800&&code<=0xdfff))return false;
    const char32_t point=code;out+=QString::fromUcs4(&point,1);at_=end+1;
   } else return false;
  }
  return false;
 }
 bool readPreset(Preset& preset) {
  preset.start=at_;
  if(at_<text_.size()&&text_[at_]!='(') {
   QString name;
   if(!identifier(name)||name!="ContextActionPreset"||!skip())return false;
  }
  if(!take('('))return false;
  QStringList seen;
  for(;;) {
   if(!skip())return false;
   if(take(')'))break;
   QString field;
   if(!identifier(field)||seen.contains(field)||!skip()||!take(':')||!skip())return false;
   seen<<field;
   if(field=="name") {if(!string(preset.name))return false;}
   else if(field=="confirm") {
    QString value;if(!identifier(value)||(value!="true"&&value!="false"))return false;
    preset.confirm=value=="true";
   } else if(field=="selection") {
    QString value;if(!identifier(value))return false;
    static const QStringList variants{"Any","Files","Folders"};
    const auto index=variants.indexOf(value)>=0?variants.indexOf(value):QStringList{"any","files","folders"}.indexOf(value);
    if(index<0)return false;
    preset.selection=variants[index];
   } else if(field=="steps") {
    if(!take('['))return false;
    for(;;) {
     if(!skip())return false;
     if(take(']'))break;
     QString step;if(!string(step)||!skip())return false;
     preset.steps<<step;
     if(take(','))continue;
     if(!skip()||!take(']'))return false;
     break;
    }
   } else return false;
   if(!skip())return false;
   if(take(','))continue;
   if(!skip()||!take(')'))return false;
   break;
  }
  preset.end=at_;
  return true;
 }
};
PresetList parsePresets(const QString& text) {return RonReader(text).read();}
// The program of an Exec line, split as cosmic-files does (shlex).
QString program(const QString& step) {
 QString word;qsizetype at=0;
 while(at<step.size()&&step[at].isSpace())++at;
 while(at<step.size()&&!step[at].isSpace()) {
  const auto c=step[at++];
  if(c=='\'') {while(at<step.size()&&step[at]!='\'')word+=step[at++];++at;}
  else if(c=='"') {
   while(at<step.size()&&step[at]!='"') {
    if(step[at]=='\\'&&at+1<step.size()&&QStringLiteral("\"\\$`").contains(step[at+1]))++at;
    word+=step[at++];
   }
   ++at;
  } else if(c=='\\'&&at<step.size())word+=step[at++];
  else word+=c;
 }
 return word;
}
bool runs(const Preset& preset,const QString& launcher) {
 for(const auto& step:preset.steps)if(program(step)==launcher)return true;
 return false;
}
QString ronString(const QString& value) {
 QString out="\"";
 for(const auto c:value) {
  if(c=='"'||c=='\\')out+='\\'+QString(c);
  else if(c.unicode()<0x20)out+="\\u{"+QString::number(c.unicode(),16)+"}";
  else out+=c;
 }
 return out+"\"";
}
// put.gd's entries, in menu order: Upload with put.gd, then Upload encrypted with put.gd (#2119).
QStringList cosmicEntries(const QString& launcher) {
 const auto entry=[&](const QString& label,const QString& options){
  return "(name: "+ronString(label)+", confirm: false, selection: Any, steps: ["+ronString(shellWord(launcher)+" "+options+" -- %F")+"])";
 };
 return {entry(FileManagerIntegration::label(),"--upload"),entry(FileManagerIntegration::encryptedLabel(),"--upload --encrypt")};
}
QString cosmicLine(const QString& entry) {return "    "+entry+",";}
bool decodeUtf8(const QByteArray& bytes,QString& text) {
 QStringDecoder decoder(QStringDecoder::Utf8,QStringDecoder::Flag::Stateless);
 text=decoder.decode(bytes);
 return !decoder.hasError()&&!bytes.startsWith("\xef\xbb\xbf");
}
// Remove [start,end) and, when that leaves its line blank, the whole line.
void removeSpan(QString& text,qsizetype start,qsizetype end) {
 auto lineStart=text.lastIndexOf('\n',start-1)+1;auto lineEnd=text.indexOf('\n',end);
 if(lineEnd<0)lineEnd=text.size();
 const auto blank=[&](qsizetype from,qsizetype to){for(auto i=from;i<to;++i)if(text[i]!=' '&&text[i]!='\t'&&text[i]!='\r')return false;return true;};
 if(start>0&&blank(lineStart,start)&&blank(end,lineEnd)&&lineEnd<text.size())text.remove(lineStart,lineEnd+1-lineStart);
 else text.remove(start,end-start);
}
struct CosmicChange {Error error;bool changed=false;QStringList lines;};
// Adds put.gd's entries (want) or removes them (only when the record names this
// file), recognising them by the launcher they run. Nothing is written unless the
// value parses, and the result parses back to the same other entries.
CosmicChange mergeCosmic(const QString& path,const QString& launcher,bool want,bool recorded) {
 CosmicChange change;
 const auto unparseable=Error{"cosmic_context_actions_unparseable",putgd::strings::resident::file_manager_integration::couldnt_read_cosmic_files_context(),{{"path",path}}};
 const QFileInfo info(path);
 const auto exists=info.exists()||info.isSymLink();
 if(!exists&&!want)return change;
 QByteArray before;QString text;
 if(exists) {
  bool ok=false;before=readSmall(path,&ok);
  if(info.isSymLink()||!info.isFile()||!ok||!decodeUtf8(before,text)) {change.error=unparseable;return change;}
 }
 const auto list=parsePresets(text);
 if(!list.ok) {change.error=unparseable;return change;}
 const auto entries=cosmicEntries(launcher);
 QStringList lines;for(const auto& entry:entries)lines<<cosmicLine(entry);
 QList<Preset> mine,others;
 for(const auto& preset:list.presets)(runs(preset,launcher)?mine:others)<<preset;
 auto next=text;
 // Exactly put.gd's entries, in order; anything else (an older single entry, a hand edit) is rewritten.
 auto canonical=mine.size()==entries.size();
 for(qsizetype i=0;canonical&&i<mine.size();++i)canonical=text.mid(mine[i].start,mine[i].end-mine[i].start)==entries[i];
 if(want&&!canonical) {
  for(auto i=mine.size()-1;i>=0;--i)removeSpan(next,mine[i].start,mine[i].comma>=0?mine[i].comma+1:mine[i].end);
  const auto rest=parsePresets(next);
  if(!rest.ok) {change.error=unparseable;return change;}
  if(rest.close<0)next="[\n"+lines.join('\n')+"\n]\n";
  else {
   auto close=rest.close;
   if(!rest.presets.isEmpty()&&rest.presets.last().comma<0) {next.insert(rest.presets.last().end,',');++close;}
   next.insert(close,(close>0&&next[close-1]=='\n'?QString{}:QStringLiteral("\n"))+lines.join('\n')+'\n');
  }
 } else if(!want&&recorded) {
  for(auto i=mine.size()-1;i>=0;--i)removeSpan(next,mine[i].start,mine[i].comma>=0?mine[i].comma+1:mine[i].end);
 }
 // Parse the new value back: every other entry unchanged, exactly ours or none.
 const auto after=parsePresets(next);
 QList<Preset> afterMine,afterOthers;
 for(const auto& preset:after.presets)(runs(preset,launcher)?afterMine:afterOthers)<<preset;
 auto same=after.ok&&afterOthers.size()==others.size();
 for(qsizetype i=0;same&&i<others.size();++i)same=others[i].sameValue(afterOthers[i])&&
  text.mid(others[i].start,others[i].end-others[i].start)==next.mid(afterOthers[i].start,afterOthers[i].end-afterOthers[i].start);
 if(!same||afterMine.size()!=(want?entries.size():(recorded?0:mine.size()))) {change.error={"file_manager_io",putgd::strings::resident::file_manager_integration::couldnt_update_cosmic_files_context(),{{"path",path}}};return change;}
 if(want) {const auto split=next.split('\n');for(const auto& line:lines)if(split.count(line)==1)change.lines<<line;}
 if(next==text)return change;
 const auto mode=exists?(info.permissions()&modeBits):QFile::Permissions(dataMode);
 const auto backup=exists?commit(path+".putgd-backup",before,mode,false):Write::Unchanged;
 if(backup==Write::Failed||backup==Write::Conflict) {change.error={"file_manager_io",putgd::strings::resident::file_manager_integration::couldnt_back_up_cosmic_files(),{{"path",path}}};return change;}
 if(commit(path,next.toUtf8(),mode,false)==Write::Failed) {change.error={"file_manager_io",putgd::strings::resident::file_manager_integration::cannot_write_cosmic_files_context(),{{"path",path}}};return change;}
 change.changed=true;
 return change;
}
bool cosmicRuns(const QString& path,const QString& launcher) {
 QString text;
 if(!QFileInfo(path).isFile()||!decodeUtf8(readSmall(path),text))return false;
 const auto list=parsePresets(text);
 for(const auto& preset:list.presets)if(runs(preset,launcher))return true;
 return false;
}

QStringList dataDirectories(const FileManagerContext& c) {
 if(!c.dataDirs.isEmpty())return c.dataDirs;
 QStringList directories;
 for(const auto& directory:qEnvironmentVariable("XDG_DATA_DIRS","/usr/local/share:/usr/share").split(':',Qt::SkipEmptyParts))
  if(QFileInfo(directory).isAbsolute())directories<<directory;
 return directories.isEmpty()?QStringList{"/usr/local/share","/usr/share"}:directories;
}
bool inDataDirectories(const QStringList& directories,const QString& relative) {
 for(const auto& directory:directories)if(QFileInfo::exists(QDir(directory).filePath(relative)))return true;
 return false;
}
bool onPath(const FileManagerContext& c,const QString& name) {
 const auto path=c.searchPath.isEmpty()?qEnvironmentVariable("PATH"):c.searchPath;
 for(const auto& directory:path.split(':',Qt::SkipEmptyParts)) {
  const QFileInfo candidate(QDir(directory).filePath(name));
  if(candidate.isFile()&&candidate.isExecutable())return true;
 }
 return false;
}
QStringList libraryDirectories(const FileManagerContext& c) {
 return c.libraryDirs.isEmpty()?QStringList{"/usr/lib64","/usr/lib/x86_64-linux-gnu","/usr/lib/aarch64-linux-gnu","/usr/lib"}:c.libraryDirs;
}
// Whether put.gd's system plugin for a file manager offers an entry: its module, a regular file
// (not a link) owned with its folder by the system owner, where the file manager loads modules
// (#2119: the same test decides skipping and replacing scripts, one entry at a time). Every
// plugin offers Upload with put.gd; only one built since #2119 offers Upload encrypted with
// put.gd, and it names that item PutgdMenu::UploadEncrypted (menu-provider.c). An older
// package's plugin beside a current AppImage leaves the encrypted entry to the AppImage (#2138 L3).
QString systemPluginPath(const FileManagerContext& c,const QString& relative,bool encrypted) {
 const auto module=relative.startsWith("caja/")?QStringLiteral("libputgd-caja.so"):relative.startsWith("peony")?QStringLiteral("libputgd-peony.so"):QStringLiteral("libputgd-nautilus.so");
 for(const auto& root:libraryDirectories(c)) {
  const QFileInfo folder(QDir(root).filePath(relative));
  const QFileInfo file(QDir(folder.filePath()).filePath(module));
  if(!file.isFile()||file.isSymLink()||file.ownerId()!=c.systemOwner||folder.ownerId()!=c.systemOwner)continue;
  if(!encrypted)return file.filePath();
  bool read=false;const auto bytes=readSmall(file.filePath(),&read);
  if(read&&bytes.contains(QByteArrayLiteral("PutgdMenu::UploadEncrypted")))return file.filePath();
 }
 return {};
}
// #2138: Files and Caja load their plugins only when they start, and Files keeps running. While one
// of this user's running instances hasn't loaded the module now on disk (it maps none, or the
// replaced file, "(deleted)"), it offers nothing from it, so a Scripts entry stays until a later pass.
bool loadedWhereRunning(const FileManagerContext& c,const QString& relative,const QString& module) {
 const auto process=relative.startsWith("caja/")?QByteArrayLiteral("caja"):QByteArrayLiteral("nautilus");
 const QDir proc(c.procRoot.isEmpty()?QStringLiteral("/proc"):c.procRoot);
 for(const auto& pid:proc.entryList(QDir::Dirs|QDir::NoDotAndDotDot)) {
  if(pid.isEmpty()||!pid.front().isDigit()||QFileInfo(proc.filePath(pid)).ownerId()!=::getuid())continue;
  if(readSmall(proc.filePath(pid+"/comm")).trimmed()!=process)continue;
  // The kernel names a mapped file by its resolved path.
  const auto named=' '+QFile::encodeName(module),resolved=' '+QFile::encodeName(QFileInfo(module).canonicalFilePath());
  bool loaded=false;
  for(const auto& line:readSmall(proc.filePath(pid+"/maps")).split('\n'))if(line.endsWith(named)||line.endsWith(resolved)) {loaded=true;break;}
  if(!loaded)return false;
 }
 return true;
}
// Whether put.gd's system plugin for a file manager offers an entry, in the running file manager too.
bool systemPlugin(const FileManagerContext& c,const QString& relative,bool encrypted) {
 const auto module=systemPluginPath(c,relative,encrypted);
 return !module.isEmpty()&&loadedWhereRunning(c,relative,module);
}
// #2136: the package's KF6 KIO plugin, qt6/plugins/kf6/kfileitemaction/putgd.so in a library
// root. Like the other counterparts: a regular file, no link, owned with its root by the system owner.
bool systemKioPlugin(const FileManagerContext& c) {
 for(const auto& root:libraryDirectories(c)) {
  const QFileInfo file(QDir(root).filePath(QStringLiteral("qt6/plugins/kf6/kfileitemaction/putgd.so")));
  if(file.isFile()&&!file.isSymLink()&&file.ownerId()==c.systemOwner&&QFileInfo(root).ownerId()==c.systemOwner)return true;
 }
 return false;
}
// GNOME desktop icons (DING, desktop-icons-ng): Ubuntu's package or its bundled
// copy, or one the user installed.
bool dingInstalled(const FileManagerContext& c) {
 const QString relative="gnome-shell/extensions/ding@rastersoft.com/metadata.json";
 return inDataDirectories(dataDirectories(c)+QStringList{c.dataHome,QDir(c.home).filePath(".local/share")},relative);
}
bool cosmicFilesInstalled(const FileManagerContext& c) {
 return inDataDirectories(dataDirectories(c)+QStringList{c.dataHome},"applications/com.system76.CosmicFiles.desktop")||onPath(c,"cosmic-files");
}

QString substitute(const QString& source,const QHash<QString,QString>& values) {
 QString text;qsizetype position=0;
 static const QRegularExpression placeholder("__PUTGD_([A-Z_]+)__");
 auto matches=placeholder.globalMatch(source);
 while(matches.hasNext()) {
  const auto match=matches.next();
  text+=source.mid(position,match.capturedStart()-position)+values.value(match.captured(1),match.captured(0));
  position=match.capturedEnd();
 }
 return text+source.mid(position);
}
QByteArray scriptText(const QString& launcher,const QString& self,const QString& kind,const QString& icon,bool encrypt) {
 return substitute(QString::fromUtf8(putgdFileManagerScript),{{"LAUNCHER",shellQuoted(launcher)},{"SELF",shellQuoted(self)},
  {"KIND",shellQuoted(kind)},{"ICON",shellQuoted(icon)},{"ENCRYPT",encrypt?QStringLiteral("true"):QStringLiteral("false")},
  {"NO_LOCAL_PATH",shellQuoted(putgd::strings::resident::file_manager_script::no_local_path())}}).toUtf8();
}
// Folio refuses absolute commands under any group- or world-writable ancestor (such as /tmp or
// /dev/shm), so the AppImage's manifest runs a relative ./upload helper inside the plugin folder.
QByteArray folioManifestText() {
 auto text=QString::fromUtf8(putgdFolioManifest);
 text.replace(QStringLiteral("\"folio\": 1,\n"),QStringLiteral("\"folio\": 1,\n  \"x-putgd-managed\": \"")+marker+QStringLiteral("\",\n"));
 text.replace(QStringLiteral("\"/usr/bin/putgd-launcher\""),QStringLiteral("\"./upload\""));
 return text.toUtf8();
}
QByteArray folioUploadText(const QString& launcher,const QString& record,const QString& manifest,const QString& self) {
 return substitute(QString::fromUtf8(putgdFolioUpload),{{"LAUNCHER",shellQuoted(launcher)},{"RECORD",shellQuoted(record)},
  {"MANIFEST",shellQuoted(manifest)},{"SELF",shellQuoted(self)}}).toUtf8();
}
// A script's entry: an encrypted one by its name (#2119).
bool encryptedScript(const QString& path) {return QFileInfo(path).fileName()==encryptedScriptName;}
// The login script's AppImage discovery (#307), the same in both scripts: an
// update writes the next image beside the old one under a new name.
QString loginDiscovery() {
 const auto source=QString::fromUtf8(putgdLoginStartScript);
 const auto begin=source.indexOf("# The user's private group"),end=source.indexOf("# Remove only this installation's managed startup files");
 return begin<0||end<begin?QString{}:source.mid(begin,end-begin).trimmed();
}
// One of the packaged menu files, run through the given launcher and icon.
QByteArray menuText(const char* source,const QString& exec,const QString& icon) {
 static const QString packaged="/usr/bin/putgd-launcher ";
 auto lines=QString::fromUtf8(source).split('\n');
 bool marked=false;
 for(auto& line:lines) {
  if(line.startsWith("Exec="+packaged))line="Exec="+exec+' '+line.mid(5+packaged.size());
  else if(line=="Icon=putgd"||line=="Icon-Name=putgd")line=line.left(line.indexOf('=')+1)+keyFileEscaped(icon);
  else if(!marked&&line.startsWith('[')) {line+='\n'+marker;marked=true;}
 }
 return lines.join('\n').toUtf8();
}
// legacy: an earlier template of the same file, which older AppImages wrote (#2119).
struct MenuFormat {const char* source;const char* directory;const char* name;bool shell;bool program;const char* legacy=nullptr;};
const MenuFormat menuFormats[]={
 // KIO runs a per-user service menu only when it is executable (KDesktopFile::isAuthorizedDesktopFile).
 {putgdKioServiceMenu,"kio/servicemenus","putgd-upload.desktop",false,true,putgdKioServiceMenu1105},
 {putgdNemoAction,"nemo/actions","putgd-upload.nemo_action",true,false},
 {putgdThunarSendTo,"Thunar/sendto","putgd-upload.desktop",false,false},
 {putgdFileManagerAction,"file-manager/actions","putgd-upload.desktop",true,false},
 {putgdContract,"contractor","putgd-upload.contract",false,false},
 // Upload encrypted with put.gd (#2119): KIO's is a second action in its one service menu.
 // #2136 added their visibility test; an AppImage before it wrote them without (4631e27).
 {putgdNemoActionEncrypted,"nemo/actions","putgd-upload-encrypted.nemo_action",true,false,putgdNemoActionEncrypted4631e27},
 {putgdThunarSendToEncrypted,"Thunar/sendto","putgd-upload-encrypted.desktop",false,false},
 {putgdFileManagerActionEncrypted,"file-manager/actions","putgd-upload-encrypted.desktop",true,false,putgdFileManagerActionEncrypted4631e27},
 {putgdContractEncrypted,"contractor","putgd-upload-encrypted.contract",false,false},
};
QString ownDirectory(const FileManagerContext& c) {return QDir(c.dataRoot).filePath("file-manager");}

// #2132: the package's own copy of a menu file. The highest-priority XDG data folder that has
// the file decides (S5): it must be a system folder (not the user's own under any name), owned
// like its file by root, and the file a packaged put.gd menu file, its Exec running
// /usr/bin/putgd-launcher, that offers both entries: in itself (KIO's two actions) or with its
// encrypted or plain sibling beside it (L5). The old plain-only KIO menu doesn't (N2). The
// AppImage skips its copy for one, and the package's start moves the AppImage's copy aside for one.
bool packagedExec(const QString& path,bool encrypted) {
 const QFileInfo file(path);
 if(!file.isFile()||file.isSymLink())return false;
 const auto text=QString::fromUtf8(readSmall(path));
 return text.contains(encrypted?QStringLiteral("\nExec=/usr/bin/putgd-launcher --upload --encrypt -- "):QStringLiteral("\nExec=/usr/bin/putgd-launcher --upload -- "));
}
bool systemCopy(const FileManagerContext& c,const MenuFormat& format) {
 const auto relative=QString::fromLatin1(format.directory)+'/'+QString::fromLatin1(format.name);
 const auto userRoot=QFileInfo(c.dataHome).canonicalFilePath();
 for(const auto& directory:dataDirectories(c)) {
  const QFileInfo file(QDir(directory).filePath(relative));
  if(!file.exists()&&!file.isSymLink())continue;
  const auto root=QFileInfo(directory).canonicalFilePath();
  if(root.isEmpty()||root==userRoot||root.startsWith(userRoot+'/'))return false;
  if(!file.isFile()||file.isSymLink()||file.ownerId()!=c.systemOwner||QFileInfo(directory).ownerId()!=c.systemOwner)return false;
  const auto name=QString::fromLatin1(format.name);const bool encrypted=name.contains(QStringLiteral("-encrypted"));
  if(!packagedExec(file.filePath(),encrypted))return false;
  // KIO's one file holds both actions, or (#2136, KF6 packages) only Upload with put.gd while the
  // package's putgd KFileItemAction plugin offers Upload encrypted with put.gd: both entries either way.
  if(QString::fromLatin1(format.directory)=="kio/servicemenus")return packagedExec(file.filePath(),true)||systemKioPlugin(c);
  auto sibling=name;
  if(encrypted)sibling.remove(QStringLiteral("-encrypted"));else sibling.insert(QStringLiteral("putgd-upload").size(),QStringLiteral("-encrypted"));
  const auto siblingPath=QDir(QDir(directory).filePath(QString::fromLatin1(format.directory))).filePath(sibling);
  return QFileInfo(siblingPath).ownerId()==c.systemOwner&&packagedExec(siblingPath,!encrypted);
 }
 return false;
}
// A path's canonical form, also for a file that doesn't exist yet (its folder's canonical form).
QString canonicalPath(const QString& path) {
 const QFileInfo info(path);
 if(const auto canonical=info.canonicalFilePath();!canonical.isEmpty())return canonical;
 const auto folder=QFileInfo(info.absolutePath()).canonicalFilePath();
 return folder.isEmpty()?QDir::cleanPath(info.absoluteFilePath()):folder+'/'+info.fileName();
}
// root/relative as a regular file inside root: no folder between them is a link, and its
// canonical folder lies inside root's canonical form.
bool contained(const QString& root,const QString& relative) {
 const auto canonicalRoot=QFileInfo(root).canonicalFilePath();
 if(canonicalRoot.isEmpty()||relative.startsWith('/')||relative.contains(QStringLiteral("..")))return false;
 auto folder=QDir::cleanPath(root);
 const auto parts=relative.split('/',Qt::SkipEmptyParts);
 for(qsizetype i=0;i+1<parts.size();++i) {
  folder+='/'+parts[i];
  const QFileInfo step(folder);
  if(step.isSymLink()||!step.isDir())return false;
 }
 const QFileInfo file(QDir(root).filePath(relative));
 if(file.isSymLink()||!file.isFile())return false;
 return QFileInfo(file.absolutePath()).canonicalFilePath().startsWith(canonicalRoot+'/')||QFileInfo(file.absolutePath()).canonicalFilePath()==canonicalRoot;
}
// Whether the package installs Folio's plugin manifest (offering both Upload with put.gd and
// Upload encrypted with put.gd through /usr/bin/putgd-launcher) in a root-owned system data dir.
bool systemFolioPlugin(const FileManagerContext& c) {
 const auto userRoot=QFileInfo(c.dataHome).canonicalFilePath();
 for(const auto& directory:dataDirectories(c)) {
  const QFileInfo file(QDir(directory).filePath(folioManifestRel));
  if(!file.exists()&&!file.isSymLink())continue;
  const auto root=QFileInfo(directory).canonicalFilePath();
  if(root.isEmpty()||root==userRoot||root.startsWith(userRoot+'/'))return false;
  const QFileInfo pluginDir(QDir(directory).filePath(folioDir));
  if(!contained(directory,folioManifestRel)||file.ownerId()!=c.systemOwner||pluginDir.ownerId()!=c.systemOwner||QFileInfo(directory).ownerId()!=c.systemOwner)return false;
  const auto doc=QJsonDocument::fromJson(readSmall(file.filePath()));
  if(!doc.isObject()||doc.object().value(QStringLiteral("folio")).toInt()!=1)return false;
  bool plainUpload=false,encryptedUpload=false;
  for(const auto& item:doc.object().value(QStringLiteral("actions")).toArray()) {
   const auto command=item.toObject().value(QStringLiteral("command")).toArray();
   QStringList args;for(const auto& arg:command)if(arg.isString())args<<arg.toString();
   if(args.size()!=command.size())continue;
   if(args==QStringList{"/usr/bin/putgd-launcher","--upload","--"})plainUpload=true;
   else if(args==QStringList{"/usr/bin/putgd-launcher","--upload","--encrypt","--"})encryptedUpload=true;
  }
  return plainUpload&&encryptedUpload;
 }
 return false;
}
// Folio skips any plugin whose directory is group- or other-writable (e.g. created under umask 0002).
void tightenFolioDirectory(const QString& directory) {
 struct stat s{};
 const auto encoded=QFile::encodeName(directory);
 if(::lstat(encoded.constData(),&s)!=0||!S_ISDIR(s.st_mode)||s.st_uid!=::getuid())return;
 const mode_t mode=s.st_mode&07777,tightened=mode&~(S_IWGRP|S_IWOTH);
 if(tightened!=mode)::chmod(encoded.constData(),tightened);
}
// An empty ~/.local/share/folio/plugins/putgd shadows /usr/share/folio/plugins/putgd; prune it
// once put.gd removes its files (rmdir leaves any user-added files untouched).
void pruneEmptyFolioDirectory(const FileManagerContext& c,const QString& path) {
 const auto folder=QDir(c.dataHome).filePath(folioDir);
 const auto canonicalFolder=canonicalPath(folder);
 if(canonicalFolder.isEmpty()||!canonicalPath(path).startsWith(canonicalFolder+'/'))return;
 const auto canonicalRoot=QFileInfo(c.dataHome).canonicalFilePath();
 if(canonicalRoot.isEmpty())return;
 auto step=QDir::cleanPath(c.dataHome);
 for(const auto& part:folioDir.split('/',Qt::SkipEmptyParts)) {
  step+='/'+part;
  const QFileInfo info(step);
  if(info.isSymLink()||!info.isDir())return;
 }
 if(QFileInfo(folder).ownerId()!=::getuid())return;
 ::rmdir(QFile::encodeName(folder).constData());
}
// A regular file's identity; `mine` only when this user owns it (#2132 N6).
struct Identity {dev_t device=0;ino_t inode=0;off_t size=-1;timespec modified{};mode_t mode=0;bool mine=false;
 bool same(const Identity& o) const {return mine&&o.mine&&device==o.device&&inode==o.inode&&size==o.size&&modified.tv_sec==o.modified.tv_sec&&modified.tv_nsec==o.modified.tv_nsec;}};
Identity identity(const QString& path) {struct stat s{};Identity out;if(::lstat(QFile::encodeName(path).constData(),&s)==0&&S_ISREG(s.st_mode)){out.device=s.st_dev;out.inode=s.st_ino;out.size=s.st_size;out.modified=s.st_mtim;out.mode=s.st_mode&07777;out.mine=s.st_uid==::getuid();}return out;}
QString recordPath(const FileManagerContext& c,const QString& installation) {return QDir(ownDirectory(c)).filePath(installation+".owned");}
QStringList dingScriptPaths(const FileManagerContext& c) {
 const QDir scripts(QDir(c.home).filePath(".local/share/nautilus/scripts"));
 return {scripts.filePath(scriptName),scripts.filePath(encryptedScriptName)};
}
std::optional<gid_t> ownPrivateGroup() {
 const auto uid=::getuid(),gid=::getgid();
 const auto* pw=::getpwuid(uid);const auto* gr=::getgrgid(gid);
 if(!pw||!gr||!pw->pw_name||!gr->gr_name||std::strcmp(pw->pw_name,gr->gr_name)!=0)return std::nullopt;
 for(auto** member=gr->gr_mem;member&&*member;++member)if(std::strcmp(*member,pw->pw_name)!=0)return std::nullopt;
 return gid;
}
// Owned by the user and writable by nobody else (matches appimage-login-start.sh's private()).
bool privatePath(const QString& path) {
 struct stat s{};
 if(::stat(QFile::encodeName(path).constData(),&s)!=0||s.st_uid!=::getuid())return false;
 if(s.st_mode&S_IWOTH)return false;
 if(s.st_mode&S_IWGRP) {
  const auto own=ownPrivateGroup();
  if(!own||s.st_gid!=*own)return false;
 }
 return true;
}
bool replacementImageName(const QString& name) {
 static const QRegularExpression versioned(QStringLiteral("^putgd-[0-9][0-9A-Za-z.+-]*-x86_64(?:_[^/]*)?\\.(?:AppImage|appimage)$"));
 static const QRegularExpression canonical(QStringLiteral("^(?:putgd|put\\.gd(?:[._-].+)?)\\.(?:AppImage|appimage)$"));
 return versioned.match(name).hasMatch()||canonical.match(name).hasMatch();
}
bool isAppImage(const QString& path) {
 const QFileInfo info(path);
 if(!info.isFile()||info.isSymLink()||!info.isExecutable()||!privatePath(path))return false;
 QFile file(path);
 return file.open(QIODevice::ReadOnly)&&file.read(11).mid(8)=="AI\x02";
}
Error ioError(const QString& message,const QString& path) {return {"file_manager_io",message,{{"path",path}}};}
}

namespace {
// #2132 L4: the spellings of one path that name the same file: as given, canonical, and with the
// home folder spelled either way (/home and /var/home on Atomic desktops), and as the AppImage's
// record spelled it (`known`). Only spellings that resolve to the same place are kept.
QStringList spellings(const FileManagerContext& c,const QString& path,const QStringList& known={}) {
 const auto canonical=canonicalPath(path);
 QStringList out{QDir::cleanPath(path),canonical};
 // R2-3: a path the AppImage's record names, as it spelled it, when it is this same file.
 for(const auto& recorded:known)if(canonicalPath(recorded)==canonical)out<<QDir::cleanPath(recorded);
 const auto home=QDir::cleanPath(c.home),canonicalHome=canonicalPath(c.home);
 for(const auto& [from,to]:{std::pair{home,canonicalHome},std::pair{canonicalHome,home},std::pair{QStringLiteral("/home"),QStringLiteral("/var/home")},std::pair{QStringLiteral("/var/home"),QStringLiteral("/home")}})
  for(const auto& known:QStringList(out))if(!from.isEmpty()&&known.startsWith(from+'/'))out<<to+known.mid(from.size());
 out.removeDuplicates();
 out.removeIf([&](const QString& spelling){return canonicalPath(spelling)!=canonical;});
 return out;
}
// #2132: every byte-exact file put.gd has written for a per-user entry at `path`, with `launcher`
// (the AppImage's stable launcher or the package's): each shipped template, current and earlier,
// with only the launcher, icon and the script's own path filled in, each in any of its spellings.
QList<QByteArray> renderings(const FileManagerContext& c,const QString& path,const QString& launcher,const MenuFormat* format,const QString& kind,const QStringList& known={}) {
 if(!format&&(kind=="folio-manifest"||kind=="folio-upload")) {
  // The package installs Folio's plugin under /usr/share/folio/plugins/putgd, never per user.
  if(launcher==c.systemLauncher)return {};
  if(kind=="folio-manifest")return {folioManifestText()};
  QList<QByteArray> out;
  const auto records=spellings(c,recordPath(c,"appimage"),known);
  const auto manifests=spellings(c,QDir(c.dataHome).filePath(folioManifestRel),known);
  for(const auto& spelled:spellings(c,launcher,known))for(const auto& record:records)for(const auto& manifest:manifests)
   for(const auto& self:spellings(c,path,known))out<<folioUploadText(spelled,record,manifest,self);
  return out;
 }
 QStringList icons=spellings(c,QDir(ownDirectory(c)).filePath("putgd.svg"),known);icons<<QStringLiteral("putgd");
 const auto launchers=spellings(c,launcher,known),selves=spellings(c,path,known);
 QList<QByteArray> out;
 for(const auto& spelled:launchers)for(const auto& icon:icons) {
  if(format) {
   const auto exec=format->shell?shellExec(spelled):desktopExec(spelled);
   out<<menuText(format->source,exec,icon);
   if(format->legacy)out<<menuText(format->legacy,exec,icon);
  } else for(const auto& self:selves) {
   out<<scriptText(spelled,self,kind,icon,encryptedScript(path));
   if(!encryptedScript(path))
    for(const char* legacy:{putgdFileManagerScript987483d,putgdFileManagerScriptFb3a313})
     out<<substitute(QString::fromUtf8(legacy),{{"LAUNCHER",shellQuoted(spelled)},{"SELF",shellQuoted(self)},{"KIND",shellQuoted(kind)},{"ICON",shellQuoted(icon)}}).toUtf8();
  }
 }
 return out;
}
// Whether `bytes` is a file put.gd wrote at `path` with `launcher` (the AppImage's stable launcher
// or the package's): an exact rendering, or for the AppImage its recorded hash.
bool generated(const FileManagerContext& c,const QString& path,const QByteArray& bytes,const MenuFormat* format,const QString& kind,const QString& launcher,const QStringList& known={},const QString& recordedHash={}) {
 if(!recordedHash.isEmpty()&&recordedHash==bytesHash(bytes))return true;
 return renderings(c,path,launcher,format,kind,known).contains(bytes);
}
// Where a per-user entry file lives: its root folder, the backup area named after it, the
// relative path, and its format (null for a Scripts entry, then `kind` names the file manager).
struct Place {QString root,area,relative;const MenuFormat* format=nullptr;QString kind;bool valid() const {return !root.isEmpty();}};
Place placeOf(const FileManagerContext& c,const QString& path) {
 const auto at=canonicalPath(path);const auto same=[&](const QString& candidate){return canonicalPath(candidate)==at;};
 for(const auto& format:menuFormats) {
  const auto relative=QString::fromLatin1(format.directory)+'/'+QString::fromLatin1(format.name);
  if(same(QDir(c.dataHome).filePath(relative)))return {c.dataHome,QStringLiteral("data"),relative,&format,{}};
 }
 if(same(QDir(c.dataHome).filePath(folioManifestRel)))return {c.dataHome,QStringLiteral("data"),folioManifestRel,nullptr,QStringLiteral("folio-manifest")};
 if(same(QDir(c.dataHome).filePath(folioUploadRel)))return {c.dataHome,QStringLiteral("data"),folioUploadRel,nullptr,QStringLiteral("folio-upload")};
 for(const auto& name:{scriptName,encryptedScriptName}) {
  if(same(QDir(c.dataHome).filePath("nautilus/scripts/"+name)))return {c.dataHome,QStringLiteral("data"),"nautilus/scripts/"+name,nullptr,QStringLiteral("nautilus")};
  if(same(QDir(c.home).filePath(".local/share/nautilus/scripts/"+name)))return {c.home,QStringLiteral("home"),".local/share/nautilus/scripts/"+name,nullptr,QStringLiteral("nautilus")};
  if(same(QDir(c.configHome).filePath("caja/scripts/"+name)))return {c.configHome,QStringLiteral("config"),"caja/scripts/"+name,nullptr,QStringLiteral("caja")};
 }
 return {};
}
// Moves aside put.gd's per-user entry files, recoverably, under
// <state>/file-manager-replaced/<UTC time>/<area>/<relative path>, with their mode. One mover per pass.
class Mover {
public:
 Mover(const FileManagerContext& c,const char* reason):reason_(reason) {
  const auto state=c.stateRoot.isEmpty()?logging::stateRoot():c.stateRoot;
  const auto stamp=c.replacedStamp.isEmpty()?QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd'T'HHmmss'Z'")):c.replacedStamp;
  backup_=QDir(state).filePath("file-manager-replaced/"+stamp);
 }
 // Moves `path` (at `place`) aside if it is still `before`; never overwrites or removes anything
 // already at the target. An empty answer: nothing moved, and the file is where it was.
 QString move(const QString& path,const Place& place,const Identity& before,const QByteArray& bytes) {
  const auto target=QDir(backup_).filePath(place.area+'/'+place.relative);
  if(!QDir().mkpath(QFileInfo(target).path()))return {};
  if(!before.same(identity(path)))return {};
  const auto from=QFile::encodeName(path),to=QFile::encodeName(target);
  // A hard link never replaces an existing target; the original goes only once the link stands.
  if(::link(from.constData(),to.constData())==0) {
   if(syncFolder(target)&&::unlink(from.constData())==0)return logged(path,target);
   ::unlink(to.constData());return {};
  }
  if(errno==EEXIST)return {};
  // Another filesystem (or one without links): a new file of our own, checked, then the original.
  QFile copy(target);
  if(!copy.open(QIODevice::WriteOnly|QIODevice::NewOnly))return {};
  const bool written=copy.write(bytes)==bytes.size()&&copy.flush()&&::fchmod(copy.handle(),before.mode)==0&&::fsync(copy.handle())==0;
  copy.close();
  if(!written||readSmall(target)!=bytes||!syncFolder(target)||!before.same(identity(path))||::unlink(from.constData())!=0) {::unlink(to.constData());return {};}
  return logged(path,target);
 }
 // Non-overwriting restoration after a partial multi-file move: never overwrites a file recreated at
 // `original`, never leaves a partial file, and keeps `backup` intact if restoration fails.
 bool restore(const QString& backup,const QString& original,mode_t mode,const QByteArray& bytes) {
  const auto from=QFile::encodeName(backup),to=QFile::encodeName(original);
  if(::link(from.constData(),to.constData())==0) {
   if(!syncFolder(original)) {::unlink(to.constData());return false;}
   return ::unlink(from.constData())==0;
  }
  if(errno==EEXIST)return false;
  QFile copy(original);
  if(!copy.open(QIODevice::WriteOnly|QIODevice::NewOnly))return false;
  const bool written=copy.write(bytes)==bytes.size()&&copy.flush()&&::fchmod(copy.handle(),mode)==0&&::fsync(copy.handle())==0;
  copy.close();
  if(!written||readSmall(original)!=bytes||!syncFolder(original)) {::unlink(to.constData());return false;}
  return ::unlink(from.constData())==0;
 }
private:
 // The backup's folder entry is on disk before the original goes (#2132 S8).
 static bool syncFolder(const QString& file) {
  const int folder=::open(QFile::encodeName(QFileInfo(file).path()).constData(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
  if(folder<0)return false;
  const bool synced=::fsync(folder)==0;::close(folder);return synced;
 }
 QString logged(const QString& path,const QString& target) {logging::info(logApp(),reason_,{{"path",path},{"movedTo",target}});return target;}
 const char* reason_;QString backup_;
};
// What retiring an entry file did (#2132 S6).
enum class Retired {Removed,Moved,Left,Failed};
// Retires a per-user entry file put.gd no longer keeps there (#2132 N1): one exactly as put.gd
// wrote it (with the retiring install's own launcher, or its recorded bytes) is removed; a file the
// package wrote is never removed by the AppImage (R2-2); one changed since is moved aside
// with a mover, never deleted, and left in place without one. A file outside the known places, or
// not put.gd's, is left; one that should go and can't is Failed, so its record line stays.
Retired retire(const FileManagerContext& c,const QString& path,const QString& own,Mover* mover,const QString& ownLauncher,const QStringList& known,const QString& recordedHash={}) {
 if(QDir::cleanPath(path).startsWith(QDir::cleanPath(own)+'/'))return removeOwned(path,own)||!QFileInfo::exists(path)?Retired::Removed:Retired::Failed;
 const QFileInfo info(path);
 if(!info.exists()&&!info.isSymLink())return Retired::Removed;
 const auto place=placeOf(c,path);
 if(!place.valid()||!contained(place.root,place.relative)||!managedFile(path))return Retired::Left;
 const auto before=identity(path);bool read=false;const auto bytes=readSmall(path,&read);
 if(!read||!before.mine)return Retired::Left;
 // R2-2: the AppImage never removes what the package wrote, whatever its record still says.
 if(ownLauncher!=c.systemLauncher&&generated(c,path,bytes,place.format,place.kind,c.systemLauncher,known))return Retired::Left;
 if(generated(c,path,bytes,place.format,place.kind,ownLauncher,known,recordedHash)) {
  if(!before.same(identity(path))||!QFile::remove(path))return Retired::Failed;
  pruneEmptyFolioDirectory(c,path);
  return Retired::Removed;
 }
 if(!mover)return Retired::Left;
 if(mover->move(path,place,before,bytes).isEmpty())return Retired::Failed;
 pruneEmptyFolioDirectory(c,path);
 return Retired::Moved;
}
// Drops `paths` (compared canonically) from the AppImage's record, with their hashes; every other
// line stays as it was (#2132 S2, S7).
void dropFromAppImageRecord(const FileManagerContext& c,const QStringList& paths,const std::function<void(const Error&)>& fail) {
 const auto recordFile=recordPath(c,"appimage");
 if(paths.isEmpty()||!managedFile(recordFile))return;
 QStringList canonical;for(const auto& path:paths)canonical<<canonicalPath(path);
 bool read=false;const auto lines=QString::fromUtf8(readSmall(recordFile,&read)).split('\n');
 if(!read)return;
 QStringList kept;
 for(const auto& line:lines) {
  QString named;
  if(line.startsWith("file "))named=line.mid(5);
  else if(line.startsWith("hash ")&&line.size()>70&&line[69]==' ')named=line.mid(70);
  if(named.isEmpty()||!canonical.contains(canonicalPath(named)))kept<<line;
 }
 if(kept.size()!=lines.size()&&commit(recordFile,kept.join('\n').toUtf8(),dataMode)==Write::Failed)fail(ioError(putgd::strings::resident::file_manager_integration::cannot_update_the_appimages_file(),recordFile));
}
// The package's start moves an AppImage's per-user copy aside where the package has its own:
// only a file whose bytes are exactly what an AppImage wrote, inside the user's folder with no
// link on the way. The AppImage's record drops it, keeping every other line.
void moveAsideAppImageCopies(const FileManagerContext& c,FileManagerResult& result,const std::function<void(const Error&)>& fail,const QStringList& known) {
 QList<Place> candidates;
 for(const auto& format:menuFormats)
  if(systemCopy(c,format))candidates.append({c.dataHome,QStringLiteral("data"),QString::fromLatin1(format.directory)+'/'+QString::fromLatin1(format.name),&format,{}});
 // Its Scripts entries duplicate the package's Files and Caja plugins; the DING scripts are the package's own.
 QStringList dingScripts;
 if(dingInstalled(c))for(const auto& script:dingScriptPaths(c))dingScripts<<canonicalPath(script);
 for(const auto& name:{scriptName,encryptedScriptName}) {
  const bool encrypted=name==encryptedScriptName;
  if(systemPlugin(c,"nautilus/extensions-4",encrypted)&&!dingScripts.contains(canonicalPath(QDir(c.dataHome).filePath("nautilus/scripts/"+name))))
   candidates.append({c.dataHome,QStringLiteral("data"),"nautilus/scripts/"+name,nullptr,QStringLiteral("nautilus")});
  if(systemPlugin(c,"caja/extensions-2.0",encrypted))candidates.append({c.configHome,QStringLiteral("config"),"caja/scripts/"+name,nullptr,QStringLiteral("caja")});
 }
 Mover mover(c,"Moved aside an AppImage file manager entry that the installed package replaces");
 QStringList moved;
 for(const auto& place:std::as_const(candidates)) {
  const auto path=QDir(place.root).filePath(place.relative);
  if(!contained(place.root,place.relative))continue;
  const auto before=identity(path);bool read=false;const auto bytes=readSmall(path,&read);
  if(!read||!before.mine||!renderings(c,path,FileManagerIntegration::launcherPath(c),place.format,place.kind,known).contains(bytes))continue;
  // A move that fails leaves the file where it was and reports it; the next start tries again.
  if(mover.move(path,place,before,bytes).isEmpty()) {fail(ioError(putgd::strings::resident::file_manager_integration::cannot_move_a_replaced_file(),path));continue;}
  result.removed<<path;moved<<path;
 }
 if(systemFolioPlugin(c)) {
  // Folio loads a plugin as one folder, and any file left in ~/.local/share/folio/plugins/putgd
  // keeps that folder shadowing /usr/share/folio/plugins/putgd. Move manifest.json and upload
  // together only when nothing else is in the folder, neither was edited, and both moves succeed.
  struct FolioItem {Place place;QString path;Identity before;QByteArray bytes;};
  const Place manifestPlace{c.dataHome,QStringLiteral("data"),folioManifestRel,nullptr,QStringLiteral("folio-manifest")};
  const Place uploadPlace{c.dataHome,QStringLiteral("data"),folioUploadRel,nullptr,QStringLiteral("folio-upload")};
  const QDir pluginDir(QDir(c.dataHome).filePath(folioDir));
  const auto entries=pluginDir.entryList(QDir::AllEntries|QDir::NoDotAndDotDot|QDir::Hidden|QDir::System);
  if(entries.isEmpty())pruneEmptyFolioDirectory(c,QDir(c.dataHome).filePath(folioManifestRel));
  bool untouched=!entries.isEmpty();
  for(const auto& entry:entries)if(entry!=QStringLiteral("manifest.json")&&entry!=QStringLiteral("upload"))untouched=false;
  QList<FolioItem> items;
  for(const auto& place:{manifestPlace,uploadPlace}) {
   if(!untouched)break;
   const auto path=QDir(place.root).filePath(place.relative);
   struct stat s{};
   if(::lstat(QFile::encodeName(path).constData(),&s)!=0&&errno==ENOENT)continue;
   const auto before=identity(path);
   if(!contained(place.root,place.relative)||!before.mine) {untouched=false;break;}
   bool read=false;const auto bytes=readSmall(path,&read);
   if(!read||!renderings(c,path,FileManagerIntegration::launcherPath(c),nullptr,place.kind,known).contains(bytes)) {untouched=false;break;}
   items.append({place,path,before,bytes});
  }
  if(untouched&&!items.isEmpty()) {
   struct MovedBack {QString original,backup;mode_t mode;QByteArray bytes;};
   QList<MovedBack> folioMoved;
   bool ok=true;
   for(const auto& item:std::as_const(items)) {
    const auto backup=mover.move(item.path,item.place,item.before,item.bytes);
    if(backup.isEmpty()) {fail(ioError(putgd::strings::resident::file_manager_integration::cannot_move_a_replaced_file(),item.path));ok=false;break;}
    folioMoved.append({item.path,backup,item.before.mode,item.bytes});
   }
   if(ok) {
    for(const auto& item:std::as_const(folioMoved)) {result.removed<<item.original;moved<<item.original;}
    pruneEmptyFolioDirectory(c,folioMoved.first().original);
   } else {
    for(auto i=folioMoved.size()-1;i>=0;--i) {
     const auto& item=folioMoved[i];
     if(!mover.restore(item.backup,item.original,item.mode,item.bytes)) {
      logging::warning(logApp(),"Couldn't restore a Folio file manager entry after a partial move; backup kept",{{"path",item.original},{"backup",item.backup}});
     }
    }
   }
  }
 }
 // The AppImage's record no longer names them; every other line stays as it was.
 dropFromAppImageRecord(c,moved,fail);
}
}
namespace {
// #2132 R2-1: an AppImage's stable launcher written before entries carried hashes removes any
// marked entry when the image is gone, edited ones included. The package's start replaces one
// that is exactly such a launcher (any shipped version, with its own values) with the current,
// hash-aware launcher, keeping its paths, image and identity; and gives the AppImage's record a
// hash for each entry that is still exactly what the AppImage wrote, so the new launcher still
// removes those. A launcher that isn't an exact earlier rendering is left alone, and logged.
void upgradeAppImageLauncher(const FileManagerContext& c,const QStringList& known,const std::function<void(const Error&)>& fail) {
 const auto path=FileManagerIntegration::launcherPath(c);
 if(!managedFile(path))return;
 const auto text=QString::fromUtf8(readSmall(path));
 // Its own values, as it holds them: each assignment's first line, already shell-quoted.
 QHash<QString,QString> values;
 const QList<std::pair<QString,QString>> names{{"configured","CONFIGURED"},{"update_information","UPDATE_INFORMATION"},{"script","SCRIPT"},{"record","RECORD"},
  {"own_directory","DIRECTORY"},{"user_runtime","USER_RUNTIME"},{"cgroup","CGROUP"},{"watch_unit","WATCH_UNIT"}};
 for(const auto& line:text.split('\n')) {
  for(const auto& [name,key]:names)if(!values.contains(key)&&line.startsWith(name+'='))values.insert(key,line.mid(name.size()+1));
  if(!values.contains("ID")&&line.startsWith("integration_id='")&&line.endsWith('\''))values.insert("ID",line.mid(16,line.size()-17));
 }
 const auto discovery=loginDiscovery();
 const auto legacyDiscovery=QString::fromUtf8(putgdLoginDiscoveryB15f47d).trimmed();
 const auto render=[&](const char* source,const QString& snippet){return substitute(QString::fromUtf8(source).replace("# __PUTGD_DISCOVERY__",snippet),values).toUtf8();};
 if(!values.contains("USER_RUNTIME"))values.insert("USER_RUNTIME",shellQuoted(c.userRuntime.isEmpty()?QStringLiteral("/run/user/%1").arg(::getuid()):c.userRuntime));
 const auto current=render(putgdFileManagerLauncher,discovery);
 if(text.toUtf8()!=current) {
  bool earlier=render(putgdFileManagerLauncher,legacyDiscovery)==text.toUtf8()||
   render(putgdFileManagerLauncherFd2207f,discovery)==text.toUtf8()||render(putgdFileManagerLauncher02f31f5,discovery)==text.toUtf8();
  for(const char* legacy:{putgdFileManagerLauncher987483d,putgdFileManagerLauncher2f1bc55,putgdFileManagerLauncher217621f,putgdFileManagerLauncher4631e27,putgdFileManagerLauncherAf0b119,putgdFileManagerLauncherFd2207f,putgdFileManagerLauncher02f31f5})
   earlier|=render(legacy,legacyDiscovery)==text.toUtf8();
  if(!earlier||values.size()<9||discovery.isEmpty()) {logging::info(logApp(),"Left the AppImage's file manager launcher as it is: it isn't one put.gd wrote",{{"path",path}});return;}
  // Its own mode stays (R3-1).
  if(commit(path,current,QFileInfo(path).permissions()&modeBits)==Write::Failed){fail(ioError(putgd::strings::resident::file_manager_integration::update_launcher_failed(),path));return;}
  logging::info(logApp(),"Updated the AppImage's file manager launcher so its removal keeps edited entries",{{"path",path}});
 }
 // Hashes for the record's entries that are still exactly what the AppImage wrote. This runs at
 // every start while the launcher is the current one, so a record write that failed is retried;
 // an entry that already has a hash gets no second one (R3-2).
 const auto recordFile=recordPath(c,"appimage");
 const auto record=readRecord(recordFile);
 if(!managedFile(recordFile))return;
 QString added;
 for(const auto& file:record.files) {
  if(record.hashes.contains(file)||QDir::cleanPath(file).startsWith(QDir::cleanPath(ownDirectory(c))+'/'))continue;
  const auto place=placeOf(c,file);bool read=false;const auto bytes=readSmall(file,&read);
  if(place.valid()&&read&&managedFile(file)&&generated(c,file,bytes,place.format,place.kind,path,known))added+="hash "+bytesHash(bytes)+' '+file+'\n';
 }
 if(added.isEmpty())return;
 auto updated=readSmall(recordFile);if(!updated.endsWith('\n'))updated+='\n';
 if(commit(recordFile,updated+added.toUtf8(),dataMode)==Write::Failed)fail(ioError(putgd::strings::resident::file_manager_integration::cannot_update_the_appimages_file(),recordFile));
}
}
QString FileManagerIntegration::encryptedEntryMarker(const QString& dataRoot) {
 // dataRoot is <XDG data home>/putgd, and the plugins read PUTGD_FM_ENCRYPTED_HIDDEN
 // (src/filemanager/encrypted-entry.h) below the data home; the unit test holds them equal.
 return QDir(dataRoot).filePath(QStringLiteral("file-manager/encrypted-entry-hidden"));
}
QString FileManagerIntegration::encryptedEntryDataHome(const QString& xdgDataHome,const QString& home) {
 // The XDG spec ignores a relative value, and so do the plugins and the shell tests.
 return QDir::cleanPath(xdgDataHome.startsWith('/')?xdgDataHome:QDir(home).filePath(".local/share"));
}
Error FileManagerIntegration::setEncryptedEntryHidden(const QString& dataRoot,bool hidden,const QString& why,bool* changed) {
 if(changed)*changed=false;
 const auto path=encryptedEntryMarker(dataRoot);
 const QFileInfo info(path);
 if(!hidden) {
  if(!info.exists()&&!info.isSymLink())return {};
  if(!QFile::remove(path))return ioError(putgd::strings::resident::file_manager_integration::cannot_remove_the_file_managers(),path);
  if(changed)*changed=true;
  return {};
 }
 switch(commit(path,(why+'\n').toUtf8(),dataMode,false)) {
 case Write::Written:if(changed)*changed=true;return {};
 case Write::Unchanged:return {};
 // A symlink or folder there: left alone, and the menus may not show what put.gd decided.
 case Write::Conflict:return ioError(putgd::strings::resident::file_manager_integration::the_file_managers_encrypted_entry(),path);
 case Write::Failed:break;
 }
 return ioError(putgd::strings::resident::file_manager_integration::cannot_write_the_file_managers(),path);
}
QString FileManagerIntegration::imagesOnlyMarker(const QString& dataRoot) {
 // The plugins read PUTGD_FM_IMAGES_ONLY (src/filemanager/encrypted-entry.h) below the data home.
 return QDir(dataRoot).filePath(QStringLiteral("file-manager/upload-images-only"));
}
Error FileManagerIntegration::setImagesOnly(const QString& dataRoot,const QStringList& types,bool* changed) {
 if(changed)*changed=false;
 const auto path=imagesOnlyMarker(dataRoot);
 const QFileInfo info(path);
 if(types.isEmpty()) {
  if(!info.exists()&&!info.isSymLink())return {};
  if(!QFile::remove(path))return ioError(putgd::strings::resident::file_manager_integration::remove_images_marker_failed(),path);
  if(changed)*changed=true;
  return {};
 }
 // The plugins read at most 4 KB of it.
 QByteArray list;for(const auto& type:types){const auto line=type.toLower().toUtf8()+'\n';if(list.size()+line.size()>=4096)break;list+=line;}
 switch(commit(path,list,dataMode,false)) {
 case Write::Written:if(changed)*changed=true;return {};
 case Write::Unchanged:return {};
 case Write::Conflict:return ioError(putgd::strings::resident::file_manager_integration::the_file_managers_images_only(),path);
 case Write::Failed:break;
 }
 return ioError(putgd::strings::resident::file_manager_integration::write_images_marker_failed(),path);
}
QString FileManagerIntegration::label() {return putgd::strings::resident::file_manager_integration::menu_label();}
QString FileManagerIntegration::encryptedLabel() {return putgd::strings::resident::file_manager_integration::encrypted_menu_label();}
QByteArray FileManagerIntegration::earlierLauncherForTesting(const FileManagerContext& c) {
 const auto text=QString::fromUtf8(readSmall(launcherPath(c)));QHash<QString,QString> values;
 const QList<std::pair<QString,QString>> names{{"configured","CONFIGURED"},{"update_information","UPDATE_INFORMATION"},{"script","SCRIPT"},{"record","RECORD"},
  {"own_directory","DIRECTORY"},{"user_runtime","USER_RUNTIME"},{"cgroup","CGROUP"},{"watch_unit","WATCH_UNIT"}};
 for(const auto& line:text.split('\n')) {
  for(const auto& [name,key]:names)if(!values.contains(key)&&line.startsWith(name+'='))values.insert(key,line.mid(name.size()+1));
  if(!values.contains("ID")&&line.startsWith("integration_id='")&&line.endsWith('\''))values.insert("ID",line.mid(16,line.size()-17));
 }
 return substitute(QString::fromUtf8(putgdFileManagerLauncher02f31f5).replace("# __PUTGD_DISCOVERY__",loginDiscovery()),values).toUtf8();
}
QByteArray FileManagerIntegration::earlierMenuForTesting(const FileManagerContext& c,const QString& relative) {
 for(const auto& format:menuFormats)if(format.legacy&&relative==QString::fromLatin1(format.directory)+'/'+QString::fromLatin1(format.name)) {
  const auto launcher=launcherPath(c);
  return menuText(format.legacy,format.shell?shellExec(launcher):desktopExec(launcher),QDir(ownDirectory(c)).filePath("putgd.svg"));
 }
 return {};
}
QByteArray FileManagerIntegration::packagedMenu(const QString& relative) {
 if(relative==folioManifestRel)return QByteArray(putgdFolioManifest);
 for(const auto& format:menuFormats)if(relative==QString::fromLatin1(format.directory)+'/'+QString::fromLatin1(format.name))return QByteArray(format.source);
 return {};
}
QStringList FileManagerIntegration::watchedDirectories(const FileManagerContext& c) {
 // What a pass reads from the system: the package's menu folders, DING and COSMIC Files' entries,
 // and the plugin folders. Missing ones are watched through the nearest folder that exists,
 // never above their data or library root, so a new folder is noticed as it appears.
 QList<std::pair<QString,QString>> wanted; // root, relative
 for(const auto& root:dataDirectories(c)) {
  for(const auto& format:menuFormats)wanted.append({root,QString::fromLatin1(format.directory)});
  wanted.append({root,folioDir});
  wanted.append({root,QStringLiteral("gnome-shell/extensions/ding@rastersoft.com")});
  wanted.append({root,QStringLiteral("applications")});
 }
 for(const auto& root:libraryDirectories(c))
  for(const auto* relative:{"nautilus/extensions-4","caja/extensions-2.0","qt6/plugins/kf6/kfileitemaction"})wanted.append({root,QString::fromLatin1(relative)});
 QStringList directories;
 for(const auto& [root,relative]:wanted) {
  auto folder=QDir::cleanPath(QDir(root).filePath(relative));
  // A root that doesn't exist yet is watched through the nearest folder above it that does.
  const auto top=QFileInfo(root).isDir()?QDir::cleanPath(root):QStringLiteral("/");
  while(!QFileInfo(folder).isDir()&&folder.size()>top.size())folder=QFileInfo(folder).path();
  directories<<folder;
 }
 directories.removeDuplicates();
 return directories;
}
QString FileManagerIntegration::restartScript(const QString& name) {
 // PCManFM has no quit option; both quit cleanly on SIGTERM and their sessions
 // don't bring back a clean exit. One that draws the desktop or runs as a daemon
 // comes back with its own arguments and display ($1 names the process; another session's stays).
 if(name=="pcmanfm"||name=="pcmanfm-qt")return QStringLiteral(
  "v(){ tr '\\0' '\\n' </proc/$1/environ | sed -n \"s/^$2=//p\"; }; "
  "p=; for q in $(pgrep -u \"$(id -u)\" -x \"$1\"); do w=$(v $q WAYLAND_DISPLAY); [ \"$(v $q DISPLAY)\" = \"$DISPLAY\" ] && [ \"${w:-wayland-0}\" = \"${WAYLAND_DISPLAY:-wayland-0}\" ] && p=$q; done; [ -n \"$p\" ] || exit 0; "
  "a=$(tr '\\0' '\\n' </proc/$p/cmdline); for n in WAYLAND_DISPLAY XDG_SESSION_TYPE QT_QPA_PLATFORM; do x=$(v $p $n); unset \"$n\"; [ -z \"$x\" ] || export \"$n=$x\"; done; kill \"$p\"; "
  "i=0; while kill -0 \"$p\" 2>/dev/null && [ $i -lt 50 ]; do sleep 0.1; i=$((i+1)); done; "
  "printf '%s\\n' \"$a\" | grep -qx -e --desktop -e --daemon-mode -e -d || exit 0; "
  "set -f; IFS='\n'; set -- $a; exec \"$@\"");
 return {};
}
QString FileManagerIntegration::launcherPath(const FileManagerContext& c) {return QDir(ownDirectory(c)).filePath("putgd-upload");}
QString FileManagerIntegration::cosmicPath(const FileManagerContext& c) {return QDir(c.configHome).filePath("cosmic/com.system76.CosmicFiles/v1/context_actions");}

QJsonObject FileManagerResult::toJson() const {
 QJsonObject json{{"firstRun",firstRun},{"announce",announce},{"written",QJsonArray::fromStringList(written)},{"removed",QJsonArray::fromStringList(removed)},
  {"skipped",QJsonArray::fromStringList(skipped)},{"restartable",QJsonArray::fromStringList(restartable)}};
 if(!launcher.isEmpty())json["launcher"]=launcher;
 if(error)json["error"]=error.toJson();
 return json;
}

FileManagerResult FileManagerIntegration::apply(const FileManagerContext& c) {
 FileManagerResult result;
 const auto appImage=c.installation=="appimage",system=!appImage;
 const auto installation=appImage?QStringLiteral("appimage"):QStringLiteral("system");
 const auto own=ownDirectory(c),ownedPath=recordPath(c,installation),stampPath=QDir(own).filePath(installation+".stamp");
 for(const auto& root:{c.home,c.dataHome,c.configHome,c.dataRoot})
  if(!QFileInfo(root).isAbsolute()||!singleLine(root)) {result.error={"file_manager_io",putgd::strings::resident::file_manager_integration::file_manager_integration_needs_absolute(),{}};return result;}
 const auto previous=readRecord(ownedPath);
 // The system install's per-user files are not the AppImage's to write or remove.
 // A removed DEB/RPM leaves its record behind; it no longer shares anything then.
 const auto systemRecord=appImage&&QFileInfo(c.systemLauncher).isExecutable()?readRecord(recordPath(c,"system")):Record{};
 Record next;
 const auto fail=[&](const Error& error){if(!result.error)result.error=error;};
 Mover edited(c,"Moved aside a changed file manager entry before put.gd rewrote it");
 // The spellings put.gd has used for these paths: either record's, and this pass's own.
 const auto otherRecord=readRecord(recordPath(c,appImage?QStringLiteral("system"):QStringLiteral("appimage"))).files;
 const auto keep=[&](const QString& path,const QByteArray& bytes,QFile::Permissions mode) {
  // In its own folder put.gd owns every file; elsewhere only the marked ones.
  const bool outside=!QDir::cleanPath(path).startsWith(QDir::cleanPath(own)+'/');
  // #2138: a marked entry someone changed since put.gd wrote it is moved aside, never overwritten:
  // a pass now also runs whenever a package changes.
  if(outside&&managedFile(path)) {
   const auto before=identity(path);bool read=false;const auto current=readSmall(path,&read);
   const auto place=placeOf(c,path);const auto spelled=previous.files+next.files+otherRecord;
   if(read&&current!=bytes&&!generated(c,path,current,place.format,place.kind,launcherPath(c),spelled,previous.hashes.value(path))
      &&!generated(c,path,current,place.format,place.kind,c.systemLauncher,spelled)) {
    // One that can't be moved aside safely (a linked folder on the way) is left as it is.
    if(!place.valid()||!contained(place.root,place.relative)) {result.skipped<<path;return;}
    if(edited.move(path,place,before,current).isEmpty()) {fail(ioError(putgd::strings::resident::file_manager_integration::cannot_move_a_changed_file(),path));return;}
   }
  }
  switch(commit(path,bytes,mode,outside)) {
  case Write::Written:result.written<<path;next.files<<path;if(outside)next.hashes.insert(path,bytesHash(bytes));break;
  case Write::Unchanged:next.files<<path;if(outside)next.hashes.insert(path,bytesHash(bytes));break;
  case Write::Conflict:result.skipped<<path;break;
  case Write::Failed:fail(ioError(putgd::strings::resident::file_manager_integration::cannot_write_a_file_manager(),path));break;
  }
 };
 const auto cosmic=cosmicPath(c);
 const auto applyCosmic=[&](const QString& launcher,bool want) {
  const auto change=mergeCosmic(cosmic,launcher,want,previous.cosmic==cosmic);
  if(change.error) {
   fail(change.error);
   if(previous.cosmic==cosmic) {next.cosmic=previous.cosmic;next.cosmicLines=previous.cosmicLines;}
   return;
  }
  if(change.changed)(want?result.written:result.removed)<<cosmic;
  if(want) {next.cosmic=cosmic;next.cosmicLines=change.lines;}
 };
 const auto ding=dingInstalled(c),cosmicFiles=cosmicFilesInstalled(c);
 if(system) {
  // #2119: an AppImage's per-user copy of a menu file has the same name as the package's own, and
  // a user file shadows the system one, so an older copy hides the package's entries.
  const auto known=readRecord(recordPath(c,"appimage")).files;
  upgradeAppImageLauncher(c,known,fail);
  moveAsideAppImageCopies(c,result,fail,known);
  // DEB/RPM: per-user files only where a desktop needs them, at every start. A DING script that
  // isn't exactly what put.gd wrote (an edited copy) is moved aside before the package's
  // replaces it (#2132 S1); the AppImage's record stops naming the scripts the package now
  // keeps, so its removal never takes them (S2, L2).
  if(ding) {
   Mover mover(c,"Moved aside a changed file manager script before the package replaced it");
   QStringList taken;
   for(const auto& script:dingScriptPaths(c)) {
    const auto wanted=scriptText(c.systemLauncher,script,"nautilus","putgd",encryptedScript(script));
    if(managedFile(script)&&readSmall(script)!=wanted) {
     const auto before=identity(script);bool read=false;const auto bytes=readSmall(script,&read);
     const auto place=placeOf(c,script);
     if(!read||!place.valid()||!contained(place.root,place.relative))continue;
     const auto exact=generated(c,script,bytes,nullptr,QStringLiteral("nautilus"),launcherPath(c),known)||generated(c,script,bytes,nullptr,QStringLiteral("nautilus"),c.systemLauncher,known);
     if(!exact&&mover.move(script,place,before,bytes).isEmpty()) {fail(ioError(putgd::strings::resident::file_manager_integration::move_script_failed(),script));continue;}
    }
    keep(script,wanted,programMode);
    if(next.files.contains(script))taken<<script;
   }
   dropFromAppImageRecord(c,taken,fail);
  }
  if(cosmicFiles||previous.cosmic==cosmic)applyCosmic(c.systemLauncher,cosmicFiles);
 } else if(!c.enabled) {
  // Stop the removal watch while its launcher still exists to run --stop-watch.
  if(auto stopped=monitor(c,false))fail(stopped);
  if(previous.cosmic==cosmic)applyCosmic(launcherPath(c),false);
 } else {
  const QFileInfo image(c.appImage);
  if(!image.isAbsolute()||!image.isFile()||!image.isExecutable()||!singleLine(c.appImage)) {
   result.error={"file_manager_appimage",putgd::strings::resident::file_manager_integration::file_manager_integration_needs_an(),{{"path",c.appImage}}};return result;
  }
  const auto discovery=loginDiscovery();
  if(discovery.isEmpty()) {result.error={"file_manager_template",putgd::strings::resident::file_manager_integration::the_appimage_discovery_script_is(),{}};return result;}
  const auto configured=QDir::cleanPath(image.absoluteFilePath()),launcher=launcherPath(c);
  next.id=hash(launcher+'\n'+configured);next.image=configured;
  next.updateInformation=LoginStartup::appImageUpdateInformation(configured);
  if(!singleLine(next.updateInformation))next.updateInformation.clear();
  const auto source=QString::fromUtf8(putgdFileManagerLauncher).replace("# __PUTGD_DISCOVERY__",discovery);
  const auto text=substitute(source,{{"CONFIGURED",shellQuoted(configured)},{"UPDATE_INFORMATION",shellQuoted(next.updateInformation)},
   {"SCRIPT",shellQuoted(launcher)},{"RECORD",shellQuoted(ownedPath)},{"DIRECTORY",shellQuoted(own)},{"CGROUP",shellQuoted(c.cgroupFile)},{"USER_RUNTIME",shellQuoted(c.userRuntime.isEmpty()?QStringLiteral("/run/user/%1").arg(::getuid()):c.userRuntime)},
   {"ID",next.id},{"WATCH_UNIT",shellQuoted("putgd-file-manager-"+hash(launcher))}});
  keep(launcher,text.toUtf8(),programMode);
  if(!next.files.contains(launcher)) {fail(ioError(putgd::strings::resident::file_manager_integration::cannot_write_the_file_manager(),launcher));return result;}
  result.launcher=launcher;
  // The image's own icon path is inside a per-launch mount.
  auto icon=QStringLiteral("putgd");
  bool iconRead=false;const auto iconBytes=readSmall(c.iconSource,&iconRead);
  const auto iconPath=QDir(own).filePath("putgd.svg");
  if(iconRead&&!iconBytes.isEmpty()) {
   keep(iconPath,iconBytes,dataMode);
   if(next.files.contains(iconPath))icon=iconPath;
  }
  // A system menu file of put.gd's makes the per-user copy a duplicate.
  for(const auto& format:menuFormats) {
   const auto relative=QString::fromLatin1(format.directory)+'/'+QString::fromLatin1(format.name);
   const auto path=QDir(c.dataHome).filePath(relative);
   if(systemCopy(c,format)) {result.skipped<<path;continue;}
   keep(path,menuText(format.source,format.shell?shellExec(launcher):desktopExec(launcher),icon),format.program?programMode:dataMode);
  }
  // Folio plugin: manifest.json + ./upload helper, skipped when the package installs its own
  // or when an unrelated file or directory blocks either path (never point manifest.json at a foreign upload).
  {
   const auto pluginDir=QDir(c.dataHome).filePath(folioDir);
   const auto manifest=QDir(c.dataHome).filePath(folioManifestRel),upload=QDir(c.dataHome).filePath(folioUploadRel);
   auto folioReady=[&]() {
    auto step=QDir::cleanPath(c.dataHome);
    for(const auto& part:folioDir.split('/',Qt::SkipEmptyParts)) {
     step+='/'+part;
     const QFileInfo info(step);
     if(!info.exists()&&!info.isSymLink())break;
     if(info.isSymLink()||!info.isDir())return false;
    }
    const QFileInfo dirInfo(pluginDir);
    if(dirInfo.exists()&&!ownedByUser(dirInfo))return false;
    for(const auto& candidate:{upload,manifest}) {
     struct stat s{};
     if(::lstat(QFile::encodeName(candidate).constData(),&s)!=0&&errno==ENOENT)continue;
     if(!identity(candidate).mine||!managedFile(candidate))return false;
    }
    return true;
   };
   auto preservePreviousFolio=[&]() {
    const auto canKeep=[&](const QString& path,const QString& rel) {
     return previous.files.contains(path)&&contained(c.dataHome,rel)&&identity(path).mine&&managedFile(path);
    };
    const bool keepUpload=canKeep(upload,folioUploadRel);
    // Never retain put.gd's manifest unless ./upload is also a put.gd-managed file; otherwise
    // put.gd's menu would keep pointing at a foreign executable.
    const bool keepManifest=keepUpload&&canKeep(manifest,folioManifestRel);
    const auto retain=[&](const QString& candidate) {
     if(!next.files.contains(candidate)) {
      next.files<<candidate;
      if(previous.hashes.contains(candidate))next.hashes.insert(candidate,previous.hashes.value(candidate));
     }
    };
    if(keepManifest)retain(manifest);
    if(keepUpload)retain(upload);
   };
   auto folioDirHasExtraEntries=[&]() {
    const QDir dir(pluginDir);
    if(!dir.exists())return false;
    const auto entries=dir.entryList(QDir::AllEntries|QDir::NoDotAndDotDot|QDir::Hidden|QDir::System);
    for(const auto& entry:entries)if(entry!=QStringLiteral("manifest.json")&&entry!=QStringLiteral("upload"))return true;
    return false;
   };
   const bool ready=folioReady();
   if(systemFolioPlugin(c)||!ready) {
    result.skipped<<manifest<<upload;
    if(!ready||folioDirHasExtraEntries())preservePreviousFolio();
   } else {
    const bool hadUpload=QFileInfo::exists(upload);
    keep(upload,folioUploadText(launcher,ownedPath,manifest,upload),programMode);
    if(next.files.contains(upload)) {
     keep(manifest,folioManifestText(),dataMode);
     if(next.files.contains(manifest)) {
      tightenFolioDirectory(pluginDir);
     } else if(!hadUpload) {
      QFile::remove(upload);
      next.files.removeAll(upload);next.hashes.remove(upload);result.written.removeAll(upload);
      pruneEmptyFolioDirectory(c,upload);
     } else {
      preservePreviousFolio();
     }
    } else {
     preservePreviousFolio();
    }
   }
  }
  // Nautilus Scripts where put.gd's Nautilus plugin is missing; DING reads
  // only $HOME/.local/share/nautilus/scripts, also beside a system plugin.
  QStringList scripts;
  for(const auto& name:{scriptName,encryptedScriptName})if(!systemPlugin(c,"nautilus/extensions-4",name==encryptedScriptName))scripts<<QDir(c.dataHome).filePath("nautilus/scripts/"+name);
  if(ding)scripts<<dingScriptPaths(c);
  scripts.removeDuplicates();
  for(const auto& script:std::as_const(scripts)) {
   if(std::any_of(systemRecord.files.cbegin(),systemRecord.files.cend(),[&](const QString& shared){return canonicalPath(shared)==canonicalPath(script);})&&managedFile(script)) {result.skipped<<script;continue;}
   keep(script,scriptText(launcher,script,"nautilus",icon,encryptedScript(script)),programMode);
  }
  for(const auto& name:{scriptName,encryptedScriptName}) {
   const auto caja=QDir(c.configHome).filePath("caja/scripts/"+name);
   if(systemPlugin(c,"caja/extensions-2.0",name==encryptedScriptName))result.skipped<<caja;
   else keep(caja,scriptText(launcher,caja,"caja",icon,encryptedScript(caja)),programMode);
  }
  // One COSMIC entry: the system install's, when it has one.
  const auto systemCosmic=systemRecord.cosmic==cosmic&&cosmicRuns(cosmic,c.systemLauncher);
  if(systemCosmic)result.skipped<<cosmic;
  if(cosmicFiles&&!systemCosmic)applyCosmic(launcher,true);
  else if(previous.cosmic==cosmic)applyCosmic(launcher,false);
 }
 // Whatever the previous record owned and this pass did not keep. A file the
 // system install's record names is shared (the DING script) and stays, under any of its names
 // (#2132 N3). One changed since put.gd wrote it is moved aside rather than deleted (N1).
 {
  QStringList kept,shared;for(const auto& path:next.files)kept<<canonicalPath(path);for(const auto& path:systemRecord.files)shared<<canonicalPath(path);
  Mover mover(c,"Moved aside a changed file manager entry put.gd no longer uses");
  for(const auto& path:previous.files) {
   const auto canonical=canonicalPath(path);
   if(next.files.contains(path)||kept.contains(canonical)||shared.contains(canonical))continue;
   switch(retire(c,path,own,&mover,appImage?launcherPath(c):c.systemLauncher,previous.files,previous.hashes.value(path))) {
   case Retired::Removed:case Retired::Moved:result.removed<<path;break;
   case Retired::Left:break;
   // Kept in the record, so the next pass tries again (#2132 S6).
   case Retired::Failed:
    next.files<<path;if(previous.hashes.contains(path))next.hashes.insert(path,previous.hashes.value(path));
    logging::warning(logApp(),"Couldn't retire a file manager entry; it stays recorded for the next start",{{"path",path}});
    fail(ioError(putgd::strings::resident::file_manager_integration::cannot_remove_a_file_manager(),path));break;
   }
  }
 }
 if(next.files.isEmpty()&&next.cosmic.isEmpty()) {
  if(QFileInfo::exists(ownedPath)&&managedFile(ownedPath)&&!QFile::remove(ownedPath))fail(ioError(putgd::strings::resident::file_manager_integration::cannot_remove_the_file_manager(),ownedPath));
 } else if(commit(ownedPath,recordText(next),dataMode)==Write::Failed)fail(ioError(putgd::strings::resident::file_manager_integration::write_record_failed(),ownedPath));
 // The version stamp: once per installation identity, not after every upgrade.
 if(system||c.enabled) {
  const QFileInfo stamp(stampPath);
  result.firstRun=!stamp.exists();
  if(commit(stampPath,(c.version+'\n').toUtf8(),dataMode,false)==Write::Failed)fail(ioError(putgd::strings::resident::file_manager_integration::write_version_failed(),stampPath));
 }
 // Only the AppImage announces its entries: a DEB or RPM installs them with the
 // package, so there is nothing to tell the user at its first start.
 if(result.firstRun&&!system) {
  // The session's own file manager only: PCManFM on PATH says nothing on LXQt.
  const auto desktops=(c.desktop.isEmpty()?qEnvironmentVariable("XDG_CURRENT_DESKTOP"):c.desktop).split(':');
  const auto onDesktop=[&](const QStringList& names){return std::any_of(desktops.begin(),desktops.end(),[&](const QString& desktop){return names.contains(desktop,Qt::CaseInsensitive);});};
  // docs/design/file-manager-upload.md's unsupported list: no entry there, so no notice claiming one.
  const auto plasma5=onDesktop({"KDE"})&&(c.kdeVersion.isEmpty()?qEnvironmentVariable("KDE_SESSION_VERSION"):c.kdeVersion)=="5";
  result.announce=!onDesktop({"Deepin","DDE","Enlightenment","TDE","Trinity","UKUI"})&&!plasma5&&(cosmicFiles||!onDesktop({"COSMIC"}));
  // libfm and libfm-qt load FileManager-Actions at a process's first file menu. One whose
  // actions folder didn't exist then doesn't see a new entry (LXDE and LXQt guests, #1105).
  const QString actionsFile="file-manager/actions/putgd-upload.desktop";
  const auto actions=next.files.contains(QDir(c.dataHome).filePath(actionsFile));
  const struct {const char* name;QStringList desktops;bool installed;} managers[]={
   {"pcmanfm",{"LXDE"},actions},
   {"pcmanfm-qt",{"LXQt"},actions}};
  // At most one: the notice and its button name the session's file manager. The list
  // runs from the most specific desktop, so the first one with a match decides.
  for(const auto& desktop:desktops) {
   // Budgie:GNOME: Budgie usually runs Nemo, so GNOME's entry says nothing about its file manager.
   if(desktop.compare("Budgie",Qt::CaseInsensitive)==0)break;
   for(const auto& manager:managers)if(manager.installed&&manager.desktops.contains(desktop,Qt::CaseInsensitive)&&onPath(c,manager.name))result.restartable<<manager.name;
   if(!result.restartable.isEmpty())break;
  }
 }
 return result;
}

Error FileManagerIntegration::monitor(const FileManagerContext& c,bool enabled) {
#ifdef Q_OS_LINUX
 if(c.installation!="appimage")return {};
 const auto path=launcherPath(c);
 if(!QFileInfo::exists(path))return enabled?Error{"file_manager_monitor",putgd::strings::resident::file_manager_integration::the_file_manager_launcher_is(),{}}:Error{};
 if(!managedFile(path))return {"file_manager_conflict",putgd::strings::resident::file_manager_integration::the_file_manager_launcher_is_not(),{}};
 // What the user can do about it; the details are for the log and diagnostics.
 const auto failed=[](const QJsonObject& details){return Error{"file_manager_monitor",putgd::strings::resident::file_manager_integration::couldnt_watch_appimage_being_deleted(),details};};
 QProcess process;process.start("/bin/sh",{path,enabled?"--install-watch":"--stop-watch"});
 const bool started=process.waitForStarted(3000);
 if(!started||!process.waitForFinished(10000)) {
  const auto reason=process.errorString();process.kill();process.waitForFinished();
  return failed({{"stage",started?"timeout":"start"},{"enabled",enabled},{"reason",reason}});
 }
 const auto reason=QString::fromUtf8(process.readAllStandardError().left(1024)).trimmed();
 if(process.exitStatus()!=QProcess::NormalExit)return failed({{"stage","crash"},{"enabled",enabled},{"reason",reason}});
 if(process.exitCode()==3&&enabled) {
  logging::info(logApp(),"No file manager removal watch: no user service manager",{{"reason",reason}});
  return {};
 }
 if(process.exitCode()!=0)return failed({{"stage","exit"},{"enabled",enabled},{"exitCode",process.exitCode()},{"reason",reason}});
#else
 Q_UNUSED(c);Q_UNUSED(enabled);
#endif
 return {};
}

bool FileManagerIntegration::announceOnce(const FileManagerContext& c,const Error& error) {
 const auto path=QDir(ownDirectory(c)).filePath(c.installation+".problem");
 if(!error) {QFile::remove(path);return false;}
 const auto text=(error.code+'\n'+error.message+'\n').toUtf8();
 QFile previous(path);
 if(previous.open(QIODevice::ReadOnly)&&previous.read(64*1024)==text)return false;
 previous.close();
 if(!QDir().mkpath(ownDirectory(c)))return true;
 QSaveFile file(path);file.setDirectWriteFallback(false);
 // An unrecorded failure is announced again next time rather than never.
 if(file.open(QIODevice::WriteOnly)&&file.write(text)==text.size())putgd::commitSaved(file);
 return true;
}

Error FileManagerIntegration::cleanupIfMissing(const FileManagerContext& c) {
 const auto own=ownDirectory(c),ownedPath=recordPath(c,"appimage");
 const auto record=readRecord(ownedPath);
 if(record.image.isEmpty()||QFileInfo::exists(record.image))return {};
 // An update or Gear Lever metadata reload (#2337) may have written the next image beside it under a new name.
 const auto folder=QFileInfo(record.image).path();
 if(!record.updateInformation.isEmpty()&&privatePath(folder)) {
  QDirIterator images(folder,{
   QStringLiteral("putgd-*.AppImage"),QStringLiteral("putgd-*.appimage"),
   QStringLiteral("putgd.AppImage"),QStringLiteral("putgd.appimage"),
   QStringLiteral("put.gd.appimage"),QStringLiteral("put.gd.AppImage"),
   QStringLiteral("put.gd[._-]?*.appimage"),QStringLiteral("put.gd[._-]?*.AppImage"),
  },QDir::Files);
  while(images.hasNext()) {
   const auto candidate=images.next();
   if(replacementImageName(QFileInfo(candidate).fileName())&&isAppImage(candidate)&&
      LoginStartup::appImageUpdateInformation(candidate)==record.updateInformation)return {};
  }
 }
 Error error;
 auto image=c;image.installation="appimage";
 if(auto stopped=monitor(image,false))error=stopped;
 if(record.cosmic==cosmicPath(c)) {
  if(auto change=mergeCosmic(record.cosmic,launcherPath(c),false,true);change.error&&!error)error=change.error;
 }
 // Only files still exactly as put.gd wrote them go; anything changed stays where it is (#2132 S2).
 for(const auto& path:record.files)if(retire(c,path,own,nullptr,launcherPath(c),record.files,record.hashes.value(path))==Retired::Failed&&!error)error=ioError(putgd::strings::resident::file_manager_integration::cannot_remove_a_file_manager(),path);
 if(!QFile::remove(ownedPath)&&QFileInfo::exists(ownedPath)&&!error)error=ioError(putgd::strings::resident::file_manager_integration::cannot_remove_the_file_manager(),ownedPath);
 return error;
}
}
