#pragma once
#include "platform/wayland/ShortcutBackend.h"
#include <QFileSystemWatcher>
#include <QHash>
#include <QJsonArray>
#include <QProcessEnvironment>
#include <QQueue>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <optional>

class QProcess;
namespace putgd {
// Budgie 10.10's labwc bridge turns each relocatable media-keys custom keybinding
// into an rc.xml <keybind bridge="ID">. put.gd writes one entry per action at
// .../custom-keybindings/customputgd<action>/ (the bridge removes stale entries
// only when their ID contains "custom"), whose command calls the resident over
// D-Bus. The bridge detects no conflicts, so every key is compared with rc.xml
// first, and rc.xml stays the authority for what is reported as bound.
class LabwcBridgeBackend final:public ShortcutBackend {
 Q_OBJECT
public:
 struct Keybind {QString key,bridge,command;};
 // configDirectory: $XDG_CONFIG_HOME; empty means the user's.
 explicit LabwcBridgeBackend(QObject* parent=nullptr,QString configDirectory={});
 ~LabwcBridgeBackend() override;
 QString name()const override{return QStringLiteral("labwc-bridge");}
 bool available()const override{return available_;}
 QString backendError()const override{return lastError_;}
 void bind(const QHash<QString,QString>&) override;
 void rebind() override;
 void restoreShortcut(const QString& action,std::function<void(Error)> reply) override;
 void clearShortcut(const QString& action,std::function<void(Error)> reply) override;
 QJsonObject status()const override;
 void setPaused(bool,std::function<void(Error)>) override;
 void clear() override;
 // Whether this session has the bridge: the media-keys schema answers and
 // rc.xml exists. reply(available, reason).
 static void probe(std::function<void(bool,QString)> reply,QString configDirectory={});
 QString rcPath()const{return rcPath_;}
 bool busy()const{return applying_||reapply_||process_!=nullptr||!jobs_.isEmpty();}
 // Shared with the contract tests.
 static QString gtkAccelerator(const QString& portable,QString* error=nullptr);
 static QString labwcKey(const QString& gtk);
 // Modifier set and lower-case keysym, so C-S-F9, S-C-f9 and S-C-F9 compare equal.
 static QString normalizedLabwcKey(const QString& labwc);
 static QList<Keybind> readKeybinds(const QString& path,QString* error=nullptr);
 static QString trigger(const QString& action);
 static QString pathFor(const QString& action);
 static QStringList parseStrv(const QString& gvariant);
 static QString strv(const QStringList&);
private:
 struct Job {QStringList arguments;std::function<void(int,QString)> done;};
 struct PendingOp {quint64 gen=0;bool clear=false;std::function<void(Error)> reply;};
 void run(QStringList arguments,std::function<void(int,QString)> done={});
 void next();
 void apply();
 void reconcileRc();
 void reread();
 void report();
 quint64 bumpActionGen(const QString& action);
 void finishActionOp(const QString& action,quint64 gen,const Error& error);
 QString configDirectory_,rcPath_;QProcessEnvironment environment_;
 bool available_=false,paused_=false,applying_=false,reapply_=false;
 quint64 opGen_=0;
 QHash<QString,QString> requested_;QHash<QString,QString> written_;QSet<QString> pending_;
 QSet<QString> settled_,desktopChanged_,commandEdited_,restoring_,resumedDesktopBatchOk_;
 QHash<QString,QString> lastApplied_,previous_,desktopKey_,restoreFailedKey_,pausedDesktopKeys_;
 QHash<QString,quint64> actionGen_,pendingWriteGen_,pendingClearGen_;
 QHash<QString,PendingOp> pendingOps_;
 QHash<QString,QJsonObject> conflicts_;QHash<QString,QString> invalid_;
 QList<Keybind> keybinds_;QString rcError_,lastError_;
 QQueue<Job> jobs_;QProcess* process_=nullptr;
 QFileSystemWatcher watcher_;QTimer poll_,patience_;
};
}
