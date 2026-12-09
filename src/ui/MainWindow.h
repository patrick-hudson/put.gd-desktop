#pragma once
#include <QMainWindow>
#include <QJsonObject>
#include <QList>
#include <QHash>
#include <functional>
#include "FileDialog.h"
#include "core/Error.h"
class QListWidget;class QBoxLayout;class QHBoxLayout;class QVBoxLayout;class QToolButton;class QTabBar;class QStackedWidget;class QLabel;class QPushButton;class QMimeData;class QScrollArea;class QSpacerItem;
namespace putgd {
class UiSession;class SettingsWindow;class HistoryWindow;
class MainWindow final:public QMainWindow {
 Q_OBJECT
public:
 explicit MainWindow(UiSession&,QWidget* parent=nullptr);
 ~MainWindow()override;
 void navigate(const QString&);
 // Settings → Error log on one entry (#1753), and Destinations on one destination.
 Q_SLOT void showErrorLog(const QJsonObject& target);
 Q_SLOT void showDestination(const QString& profileId);
 Q_SLOT void showLocalCopySettings();void showCaptureSettings(const QStringList& actions={});void showActionFailure(const QString& action,const Error&);
 // Asks for a PNG or JPEG to edit through the desktop's chooser (#259), then
 // emits editRequested; false while that chooser is already open.
 bool chooseImageToEdit();FileDialog& editImageDialog(){return *chooser_;}
 // How that chooser ended: a chosen image opens in the editor, a cancel does
 // nothing, a failure shows under the command band with Try again.
 void imageChooserFinished(const FileDialog::Result&);QJsonObject saveViewState()const;bool restoreViewState(const QJsonObject&,bool restorePage=true);
 // settings() initializes on demand; passive lifecycle checks use existingSettings().
 SettingsWindow* settings();SettingsWindow* existingSettings()const{return settings_;}
 HistoryWindow* history()const{return history_;}
 // The absolute path of a single dropped local PNG or JPEG file, else empty.
 static QString droppedImage(const QMimeData*);
 // Every dropped local file's absolute path (Make an album: the resident leaves out what isn't an image), else empty.
 static QStringList droppedFiles(const QMimeData*);
 // The rows whole groups of these widths take within `available` px, as each row's first group: filled from the
 // last group back, so the fewest rows and the lead's group alone on the first of two.
 static QList<int> bandPlan(const QList<int>& groups,int divider,int available);
 // Council 2026-12-02: Upload files… (encrypt: Upload encrypted files…) and Make an album from images…, the
 // multi-select pickers. Each emits its chosen paths; a cancel does nothing, a failure shows under the command
 // band with Try again. False while that picker is already open. owner: the window the album picker opens for
 // (the composer when it shows), else this one.
 bool chooseFilesToUpload(bool encrypt);FileDialog& uploadFilesDialog(){return *uploadChooser_;}bool uploadFilesEncrypted()const{return uploadEncrypted_;}
 bool chooseAlbumImages(QWidget* owner=nullptr);FileDialog& albumImagesDialog(){return *albumChooser_;}
signals:void settingsCreated(SettingsWindow*);void viewStateChanged();void actionRequested(const QString&);
 // Edit & upload from a source other than a region: "clipboard" or "file" with a path.
 void editRequested(const QString& source,const QString& path,bool captureStyle=false);void quitRequested();void aboutRequested();
 // #2179: History's Share as one page, Page draft (N), Edit page and Edit as new page, for the composer.
 void pageDraftAdded(const QJsonObject& answer);void pageDraftRequested();void pageEditRequested(const QString& historyId);
 // Council 2026-12-02: Capture region (encrypted); Upload files… and Upload encrypted files… (to be opened by the
 // resident, which checks the route first); files chosen for upload; Make an album from images…; images chosen in
 // its picker or dropped on Make an album.
 void encryptedActionRequested(const QString& action);void uploadFilesRequested(bool encrypt);void filesChosenForUpload(const QStringList& paths,bool encrypt);
 void albumImagesRequested();void albumImagesChosen(const QStringList& paths);
protected:
 bool eventFilter(QObject*,QEvent*)override;
private:
 QString sourceGaps_; // the last capture-kind gaps seen, so statusChanged rebuilds the output popup only on change
 QHash<QString,QString> explanations_; // each action button's description
 // A picker's end: a failure shows under the command band with Try again (retry); a cancel or a choice hides it.
 void chooserFinished(const FileDialog::Result&,std::function<void()> retry);
 static QString chooserFailureText(const FileDialog::Result& result);
 void updateOutputSummary();void fitBand();void updateSaveStatus();void updateAvailability();void updateDelay();void refreshCommands();
 UiSession& session_;QToolButton* editButton_=nullptr;SettingsWindow* settings_=nullptr;HistoryWindow* history_=nullptr;QTabBar* tabs_;QStackedWidget* pages_;QToolButton* destination_=nullptr;QLabel *saveStatus_=nullptr,*version_=nullptr;QPushButton* versionLink_;QPushButton* updateLink_=nullptr;FileDialog* chooser_=nullptr;QLabel* explanation_=nullptr;QWidget* outputGroup_=nullptr;
 // Edit an image file… whose chooser failed: its reason and Try again, under the command band.
 QWidget* chooserFailure_=nullptr;QLabel* chooserError_=nullptr;
 QWidget* outputWarning_=nullptr;QLabel* outputWarningText_=nullptr;QWidget* band_=nullptr;QList<QToolButton*> actionButtons_;bool fittingBand_=false,statusFitPending_=false;
 // The command band's four groups (Settings::actionTable), each kept whole on one of up to four rows (fitBand):
 // bandStarts_ is the first group of each row, the dividers sit between groups on one row.
 QVBoxLayout* bandBox_=nullptr;QList<QWidget*> bandGroups_,bandDividers_;QList<QHBoxLayout*> bandRows_;QList<int> bandStarts_;
 // Make an album, which carries the unfinished album's count badge, and the pickers of Upload files… and Make an album from images….
 QToolButton* albumButton_=nullptr;FileDialog *uploadChooser_=nullptr,*albumChooser_=nullptr;bool uploadEncrypted_=false;
 // What a failed chooser's Try again opens again.
 std::function<void()> retryChooser_;
 QToolButton* delay_=nullptr; // the status band's Capture delay control
};
}
