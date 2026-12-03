#pragma once
#include "ipc/UiControl.h"
#include "UiSession.h"
#include "Appearance.h"
#include <QPointer>
#include <QTimer>
#include <QSet>
#include <QList>
#include <memory>
class QWidget;class QMessageBox;
namespace putgd {
class MainWindow;class AboutWindow;class PageComposer;
class UiApplicationController final:public QObject {
 Q_OBJECT
public:
 UiApplicationController(UiSession&,UiControl&,QJsonObject state,QObject* parent=nullptr);
 ~UiApplicationController() override;
 // The notice an error the window can't show in place opens (not yet shown; it deletes itself when closed).
 static QMessageBox* errorNotice(QWidget* parent,const Error&);
 // Council 2026-12-02, launchers (worker L): Make an album from images… opens the multi-select image picker
 // (for the composer when it shows, else put.gd's window) and passes the chosen paths to addAlbumImages. A cancel
 // changes nothing. The bar's ▾, the tray row, ui.show albumImages and the composer's Add images… run it.
 void chooseAlbumImages();
 // album core (worker A) replaces this stub
 // Adds local images to the unfinished album (page.addToDraft {paths}) and opens or raises the composer.
 void addAlbumImages(const QStringList& paths);
signals:
 void exitRequested();
protected:
 bool eventFilter(QObject*,QEvent*)override;
private:
 QWidget* view(const QString&);
 void receive(const QString&,const QString&,const QJsonObject&);
 QJsonObject snapshot()const;
 void finishShortcutRecordingRequests(Error);
 // Upload files…: the chosen files go to upload.files as the file manager's entry sends them; a refusal shows,
 // and an encrypted upload whose check must pass first opens that destination's Encrypted links card.
 void uploadFiles(const QStringList& paths,bool encrypt);void uploadRefused(const Error&);
 void clearPendingAction(bool restore);void requestAction(const QString&,const QJsonObject& options={});void requestEdit(const QString& source,const QString& path,bool captureStyle=false);void prepareAction();void invokeAction();
 void requestQuit();void requestClose(QWidget*);void submitClose();void checkpoint();void notify(const Error&);void allowClose();
 UiSession& session_;UiControl& control_;QJsonObject saved_;
 // The colour scheme in use: the appearance setting, or the desktop's (#60).
 Appearance appearance_;
 // A theme picked in Settings and shown before the resident accepts it (#237).
 QString themePreview_;
 void followAppearance();
 std::unique_ptr<MainWindow> main_;
 std::unique_ptr<AboutWindow> about_;
 // #2179 Share as one page: the composer, made on first use and kept while the interface runs.
 std::unique_ptr<PageComposer> page_;PageComposer* composer();void showComposer();
 struct RecordingRequest {bool active;std::function<void(Error)> reply;};
 QHash<QString,RecordingRequest> recordingRequests_;
 QTimer recordingDeadline_;
 QTimer checkpointDelay_,closeDeadline_,quitDelay_,actionDelay_,captureDelay_;
 QString pendingAction_;QJsonObject pendingOptions_;QList<QPointer<QWidget>> actionWindows_;
 QString checkpointSequence_,closeSequence_,closeCancelSequence_;
 QPointer<QWidget> closing_;
 QSet<QWidget*> openViews_;
 bool dirtyCheckpoint_=false,exiting_=false,quitting_=false,actionDispatching_=false;
};
}
