#pragma once
#include <QFileSystemWatcher>
#include <QObject>
#include <QTimer>
namespace putgd {
// Tells a running resident that its AppImage was put back or replaced by hand (#3014). Two seconds
// after a deletion the removal watch takes the commands and menu entries with it, and only a put.gd
// writes them. returned() follows once the file is complete: executable, and unchanged for quietMs.
class AppImageWatch:public QObject {
 Q_OBJECT
public:
 // An empty path watches nothing.
 explicit AppImageWatch(const QString& image,int quietMs=2000,QObject* parent=nullptr);
signals:
 void returned();
private:
 QString state() const;
 void check();
 QString image_,known_,settling_;
 QFileSystemWatcher watcher_;
 QTimer quiet_;
};
}
