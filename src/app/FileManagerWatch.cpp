#include "FileManagerWatch.h"
#include <utility>
namespace putgd {
FileManagerWatch::FileManagerWatch(FileManagerContext context,int quietMs,QObject* parent):QObject(parent),context_(std::move(context)) {
 quiet_.setSingleShot(true);quiet_.setInterval(quietMs);
 connect(&quiet_,&QTimer::timeout,this,&FileManagerWatch::changed);
 // Refresh at once, so files written into a folder that has just appeared are seen too.
 connect(&watcher_,&QFileSystemWatcher::directoryChanged,this,[this]{refresh();quiet_.start();});
 refresh();
}
QStringList FileManagerWatch::watched() const {return watcher_.directories();}
void FileManagerWatch::refresh() {
 const auto wanted=FileManagerIntegration::watchedDirectories(context_);
 QStringList stale;
 for(const auto& directory:watcher_.directories())if(!wanted.contains(directory))stale<<directory;
 if(!stale.isEmpty())watcher_.removePaths(stale);
 QStringList added;
 for(const auto& directory:wanted)if(!watcher_.directories().contains(directory))added<<directory;
 if(!added.isEmpty())watcher_.addPaths(added);
}
}
