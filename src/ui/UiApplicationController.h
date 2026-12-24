#pragma once
#include "ipc/UiControl.h"
#include "UiSession.h"
#include "Appearance.h"
#include <QElapsedTimer>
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
 // Council 2026-12-02, albums from images on this computer: adds them to the unfinished album (page.addToDraft
 // {paths}) and opens or raises the composer, which says "Adding N images…" while that takes longer than 400 ms,
 // then what went in and what was left out.
 void addAlbumImages(const QStringList& paths);
 // The multi-select image picker ("Make an album from images — put.gd"); its paths go to addAlbumImages.
 void chooseAlbumImages();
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
 // Upload files… from put.gd's window: settings saved first, as every action waits for them (prepareAction).
 void requestUploadFiles(bool encrypt);
 void clearPendingAction(bool restore);void requestAction(const QString&,const QJsonObject& options={});void requestEdit(const QString& source,const QString& path,bool captureStyle=false);void prepareAction();void invokeAction();
 // How long the desktop may keep showing the windows just hidden and the menu used.
 int closingMs()const;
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
 QElapsedTimer menuClosed_;std::unique_ptr<QObject> popupWatch_;
 QString pendingAction_;QJsonObject pendingOptions_;QList<QPointer<QWidget>> actionWindows_;
 QString checkpointSequence_,closeSequence_,closeCancelSequence_;
 QPointer<QWidget> closing_;
 // "Choose what happens": Destinations → that destination with Other uploads focused, or Destinations when it is gone.
 void showOtherUploads(const QString& profileId);
 // A destination rule's refusal (isRuleRefusal): "Upload didn't start — put.gd", the body, and "Choose what happens"
 // (when profileId is set) and Close.
 QMessageBox* showUploadRefused(QWidget* parent,const QString& message,const QString& profileId);
 QSet<QWidget*> openViews_;
 bool dirtyCheckpoint_=false,exiting_=false,quitting_=false,actionDispatching_=false,uploadFilesWaiting_=false,mainClosedByUser_=false,closingForAction_=false;
 // Sol L4: a picker an acknowledged activation will open (it opens on the next turn of the event loop); a second
 // activation for that picker is refused until then, as one already open is.
 bool uploadPickerPending_=false,albumPickerPending_=false;
};
}
