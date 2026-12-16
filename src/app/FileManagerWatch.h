#pragma once
#include "FileManagerIntegration.h"
#include <QFileSystemWatcher>
#include <QObject>
#include <QTimer>
namespace putgd {
// #2138 L1: tells a running resident, of either installation, to apply its file manager menu
// again when the system's put.gd menu files or plugins change: a DEB or RPM installed, upgraded
// or removed, or a system folder (DING, COSMIC Files, a file manager's menu folder) created.
// It watches FileManagerIntegration::watchedDirectories and refreshes that set at every change,
// so a folder created later is watched from then on. changed() follows a quiet period, once
// per burst (a package transaction touches many files). No polling.
class FileManagerWatch:public QObject {
 Q_OBJECT
public:
 explicit FileManagerWatch(FileManagerContext context,int quietMs=2000,QObject* parent=nullptr);
 QStringList watched() const;
signals:
 void changed();
private:
 void refresh();
 FileManagerContext context_;
 QFileSystemWatcher watcher_;
 QTimer quiet_;
};
}
