#include "AppImageWatch.h"
#include <QDateTime>
#include <QFileInfo>
namespace putgd {
AppImageWatch::AppImageWatch(const QString& image,int quietMs,QObject* parent):QObject(parent),image_(image) {
 if(image_.isEmpty())return;
 quiet_.setSingleShot(true);quiet_.setInterval(quietMs);
 connect(&quiet_,&QTimer::timeout,this,&AppImageWatch::check);
 connect(&watcher_,&QFileSystemWatcher::directoryChanged,this,[this]{
  // Forgotten as soon as it is gone, so a file put back always gets the full wait: a removal
  // that is still running then finishes before anything is written again.
  if(state().isEmpty()) {known_.clear();settling_.clear();quiet_.stop();}
  // Not restarted by every change: other downloads in the same folder must not hold it up.
  else if(!quiet_.isActive())quiet_.start();
 });
 watcher_.addPath(QFileInfo(image_).path());
 known_=state();
}
// Empty while there is no file to run. A file moved back keeps its other times, but not this one.
QString AppImageWatch::state() const {
 const QFileInfo file(image_);
 if(!file.isFile()||!file.isExecutable())return {};
 return QStringLiteral("%1 %2").arg(file.metadataChangeTime().toMSecsSinceEpoch()).arg(file.size());
}
void AppImageWatch::check() {
 const auto now=state();
 if(now.isEmpty()||now==known_)return;
 // The folder says nothing while a file in it grows, so look again until it stays the same.
 if(now!=settling_) {settling_=now;quiet_.start();return;}
 known_=now;
 emit returned();
}
}
