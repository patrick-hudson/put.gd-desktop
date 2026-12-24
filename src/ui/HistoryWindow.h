#pragma once
#include "HistoryModel.h"
#include "RetainedWindow.h"
#include <atomic>
#include <memory>
#include <functional>
#include <QPointer>
#include <QSet>
class QTextDocument;class QGridLayout;class QCheckBox;class QDialog;class QMessageBox;class QSplitter;class QVBoxLayout;class QScrollArea;class QStackedWidget;class QResizeEvent;class QListView;class QLabel;class QPushButton;class QPlainTextEdit;class QTimer;class QAction;class QLineEdit;class QComboBox;class QProgressBar;class QToolButton;
namespace putgd {
class FileDialog;class QrCodeWindow;namespace Ui { class ElidedLabel;class Banner; }
class HistoryStrip;class HistoryStage;
class HistoryWindow final:public RetainedWindow {
 Q_OBJECT
public:HistoryWindow(UiSession&,QWidget* parent=nullptr);void refresh();QJsonObject saveViewState()const;bool restoreViewState(const QJsonObject&);void releasePreview();
 // Selects the failed row for an operation (or a file's history ID) and clicks Save
 // diagnostics for this upload, answering with the saved package (#122).
 void saveDiagnosticsFor(const QString& id,std::function<void(Error,QJsonObject)> reply);
 // #259: Save as… through the desktop's chooser. ui.fileDialog opens it for the
 // selected file (or the row with this history or operation ID), reads its
 // state or cancels it; the reply is the chooser's state.
 void saveAsDialogCommand(const QString& action,const QString& id,std::function<void(Error,QJsonObject)> reply);
 FileDialog& saveAsDialog(){return *chooser_;}
 // The compact failure metadata line in row coordinates, shared with tests.
 static QRect failureTextArea(const QSize& row,bool gallery,bool dayHeading);
 // Row metadata, shared by the delegate and document-format regression tests.
 // failureFacts: a compact failure's first detail facts, shown between its label and time.
 // gallery: a gallery card's detail line, which gives a page items · size · state.
 static void metadataDocument(QTextDocument&,const QModelIndex&,int width,bool createdColumn,bool bounded=false,bool compact=false,bool separated=false,int failureFacts=0,bool gallery=false);
 // ui.history: drive the open page as its controls do. Actions: inspect,
 // retryLoading, copyDeletionDetails, clearFilters (scope "filters" or "all"), select (ids), clearSelection,
 // openDetails, closeDetails, expandPreview, closePreview, showSavedCopy and
 // copySavedPath, dismissSavedCopy, cancelAll, confirmCancelAll and keepUploading. The reply includes copyJob and
 // savedCopyVisible alongside the page state (historyState).
 void command(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply);
 QJsonObject historyState()const;
 void chooseView(const QString& mode);
 // Whether the wide list opens details for a selection, as put.gd last left it (#3237). Later choices come as detailsChosen.
 void startWithDetails(bool wanted);
 // history.qr show (#1428): the resident refreshed the link and asks for its
 // window; params historyId, url. The reply is the window's state.
 void showQrCode(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply);
 // Why Copy text (a retained local PNG or JPEG, as Edit again) or Show QR code
 // (the link Copy link would copy) cannot apply to this record; empty when it can.
 static QString copyTextUnavailable(const QJsonObject& record);
 static QString qrUnavailable(const QJsonObject& record);
 void confirmUploads(const QStringList& ids);void showFailedUploads();
 // The Error log's Show in History: the item selected, its page found with filters cleared.
 void showItem(const QString& historyId);
 // The remote-deletion confirmation for a delete.prepare reply: each exact
 // target by file name, then the full preparation under Technical details.
 // Cancel is the default and Escape choice; accepting is the named action.
 // names maps history IDs to file names; skipped counts selected files that
 // were not sent because they have no deletable remote target.
 // The deletion dialog's third outcome (#1759): Remove from History only, for files whose destination was removed.
 static constexpr int forgetResult=2;
 // #2179: pages holds the targets that are pages (Delete page, and what happens to their items); a target that
 // is on live pages (its onPages) gains a line naming them.
 static QDialog* deletionConfirmation(QWidget* parent,const QJsonObject& preparation,const QHash<QString,QString>& names,const QJsonArray& profiles,int skipped=0,const QSet<QString>& pages={});
 // #2179: the paragraphs a deletion or a revoke adds for items that are also on live pages (onPages, as delete.prepare
 // and history.detail give them): empty when none is. items counts the targets, alsoDeleting the pages in the same
 // deletion; itemNames, parallel to onPages, lets a batch name its one item on a page.
 static QStringList pagesLine(const QList<QJsonArray>& onPages,int items,const QSet<QString>& alsoDeleting={},const QStringList& itemNames={});
 // Forget key…'s confirmation (#2079): Forget key (historyForgetKeyConfirm) is its Yes, Cancel the default.
 static QMessageBox* forgetKeyConfirmation(QWidget* parent);
// The active operations History last read (operation.recent); activityChanged follows them.
 QJsonArray activeOperations()const;
signals:void viewChosen(const QString& mode);void detailsChosen(bool wanted);void viewStateChanged();void activityChanged();
 // Open error log on History's error notice: the entry {id}, or the newest about {historyId, kind} (#1753).
 void errorLogRequested(const QJsonObject& target);
 // Open destination settings for a file whose destination's credentials aren't loaded.
 void destinationSettingsRequested(const QString& profileId);
 void captureSettingsRequested();void localCopySettingsRequested();
 // "Choose what happens" on a request a destination rule stopped: Destinations → that destination, Other uploads focused.
 void otherUploadsRequested(const QString& profileId);
 // Edit & upload from another source: "clipboard", or "file" with a path.
 void editRequested(const QString& source,const QString& path,bool captureStyle=false);void chooseImageRequested();
 // #2179 Share as one page. History asked the resident (page.addToDraft) and some items went in: the
 // composer opens or raises, scrolls to and marks the new rows and shows the add's status (the answer).
 void pageDraftAdded(const QJsonObject& answer);
 // Page draft (N) in the header: open or raise the composer.
 void pageDraftRequested();
 // Edit page (a page that failed before it was shared) or Edit as new page (a shared one): the
 // composer loads that page's manifest into the draft, or shows why it can't.
 void pageEditRequested(const QString& historyId);
protected:bool eventFilter(QObject*,QEvent*) override;void hideEvent(QHideEvent*) override;void showEvent(QShowEvent*) override;void resizeEvent(QResizeEvent*) override;
private:
 // History's error notice (#1753): an error shows briefly with Open error log, then clears;
 // notice() is the same line for a warning with no entry. Neither is kept in view state.
 static constexpr int errorNoticeMs=12000;
 static constexpr int savedCopyMs=10000;
 // The status line's notes put.gd clears later carry a kind, so clearing one never reads its words.
 enum class StatusNote { None, DeletionProgress, DeletionAccepted };
 void setStatus(const QString& text,StatusNote note);StatusNote statusNote()const;StatusNote statusNote_=StatusNote::None;QString statusNoteText_;
 void notify(const Error&,const QString& success={},StatusNote note=StatusNote::None);void showError(const QString& text,const QJsonObject& target);void notice(const QString& text);void dismissNotice();void notifyLocked(const Error&,const QString& entry);void credentialsUnlocked(const QString& entry);static QString keychainEntry(const QJsonObject& item);
 void localError(const QString& kind,const QString& code,const QString& text,const QString& historyId={},const QString& operationId={});
 static QJsonObject errorTarget(const Error&,const QString& historyId={},const QString& kind={});
 Ui::Banner* errorNotice_=nullptr;QTimer* errorNoticeTimer_=nullptr;QJsonObject errorNoticeTarget_;
 QPushButton *deletionUnlock_=nullptr,*deletionDestination_=nullptr;
 // A deletion or link change seen running in this window: its outcome is announced once.
 bool deletionAnnounce_=false,sharingAnnounce_=false,deletionProgressShown_=false;quint64 noticeSerial_=0;
 QString lockedEntry_; // the keychain entry the shown notice says is locked, if it says only that
 void refreshPreview(const QString& id,bool remote=false,const QString& job={});
 void startPreview();void previewFailure(const Error&);void updatePreviewState();void updateActions();
 bool expandPreview();void updateSavedCopy();void showSavedCopy();void copySavedPath();void dismissSavedCopy();
 QPointer<QDialog> expandedPreview_;QPushButton* expandPreview_=nullptr;
 QJsonObject copyJob_;bool savedCopyDismissed_=false;bool rowMenuOpen_=false;
 QString savedPath_;QJsonObject savedFolderResult_;QWidget* savedCopy_=nullptr;Ui::ElidedLabel* savedLabel_=nullptr;QTimer* savedCopyTimer_=nullptr;
 QGridLayout* actions_=nullptr;QWidget* browserAction_=nullptr;QLabel* previewStatus_=nullptr;QPushButton* retryPreview_=nullptr;QHash<QString,Error> previewErrors_;
 // #190: ask the resident for a selected image's or video's missing preview,
 // once the selection has settled, one request at a time.
 void requestPreview();bool previewMissing(const QJsonObject& detail)const;
 void updateSummary();void updateInspectorLayout();void setGridMode(bool,bool film=false);
 void updateStage();
 bool filmMode_=false,storedPreview_=true;
 HistoryStage* stage_=nullptr;
 HistoryStage* enlargedStage_=nullptr;
 QPointer<QWidget> previewReturn_;
 void leaveStage();
 HistoryStrip* strip_=nullptr;
 QWidget* quickRow_=nullptr;
 Ui::ElidedLabel* quickTitle_=nullptr;
 QPushButton* quickAction_=nullptr;
 QPushButton* failedShortcut_=nullptr;
 QToolButton* filmButton_=nullptr;
 QLabel* consequence_=nullptr;
 void applyFilters();void showRowMenu(const QModelIndex&,const QPoint&,bool overflow=false,bool collective=false);void primaryAction(const QModelIndex&);void operationAction(const QString&,const QJsonObject& extra={});bool finishShareLink();QStringList finishableIds()const;void copyHistoryLink(const QJsonObject& record,const QString& format=QStringLiteral("link"));void updateActivity();void updateActivityLayout();void exportLocal(bool);void editAgain(const QJsonObject& record);static bool editable(const QJsonObject& record);void saveDiagnostics(const QString& operationId,std::function<void(Error,QJsonObject)> done={});bool diagnosticsAvailable(int row)const;
 void changeSharing(const QString&);void startSharing(const QString& action,const QString& historyId);void pollSharing();void selectionChanged();void loadSelectedItem();void resetSelectedItem(const QString& next);void showRowActions(const QModelIndex& index,const QJsonObject& group);void clearSelectedDeletion();void showDetailsText();void prepareDelete();void prepareDelete(const QStringList& ids,int skipped);void pollDeletion();QStringList selectedIds()const;QJsonObject selectedRecord()const;QString destinationLabel(const QJsonObject&)const;
 // #2182: the rows a drag from the History list carries, the pressed row (the current
 // one when pressed is -1) first, and the drag itself.
 QList<QJsonObject> dragRows(int pressed=-1)const;void dragOut(const QModelIndex& pressed);QString dragNotice_;
 // The stored files of the selected rows, and those delete.prepare can take.
 QList<QJsonObject> selectedFiles()const;QStringList deletableIds()const;QStringList selectedLinkIds()const;bool selectionHasLinks()const;void copySelectedLinks(const QString& format=QStringLiteral("link"));
 // Filters · N, its description and Clear filters follow the applied query.
 void updateFilterSummary();QStringList activeFilters()const;void clearFilters(bool all);
 void updateMultiSummary();void prepareCancelAll();void confirmCancelAll();void cancelUploads(const QStringList& ids);
 QJsonObject selectionSummaryState_;QPointer<QDialog> cancelAllConfirmation_;QStringList cancelAllIds_;QWidget *singleInspector_=nullptr,*selectionInspector_=nullptr,*selectionSummary_=nullptr;
 void updateSelectionBar();void updateFooterLayout();void openBrowser(const QString& url);void forgetEncryptKey(const QString& id);
 // Below the width both panes need at this text size, the inspector opens
 // over the list on request (Enter, Show details) instead of squeezing it.
 bool compact()const{return compact_;}void setDetailsOpen(bool);void openSelectedDetails();
 void inspectSelectedDeletion();void deletionAction(const QString&);QJsonObject selectedDeletion_;quint64 deletionRequest_=0,deletionAnswered_=0;QHash<QString,QString> deletionNames_;QLabel* deletionStatus_=nullptr;QPushButton *deletionRetry_=nullptr,*deletionCancel_=nullptr,*deletionForget_=nullptr;void forgetSelectedDeletion();
 QPushButton* forgetShortLink_=nullptr;
 QSet<QString> pendingLinks_;
 void changeShortLink(const QString& id,bool remote);
 void updateShortLinkButtons(const QJsonObject& item);
 void updateHeading();bool previewRetry_=false;QToolButton* heading_=nullptr;
 UiSession& session_;HistoryModel* model_=nullptr;QListView*table_=nullptr;QSplitter* split_=nullptr;QScrollArea* inspectorScroll_=nullptr;QStackedWidget*list_=nullptr;QLabel *status_=nullptr,*count_=nullptr,*preview_=nullptr,*empty_=nullptr,*title_=nullptr,*outcome_=nullptr,*activeLabel_=nullptr;QPlainTextEdit *details_=nullptr;QWidget*summary_=nullptr;QLabel*capabilityHint_=nullptr;QSet<QString> outcomeSaid_;QPushButton*changeLocalCopies_=nullptr;QPushButton*chooseOtherUploads_=nullptr;QLineEdit*link_=nullptr;QLabel* linkExpiry_=nullptr;QLabel* browserFeedback_=nullptr;QWidget* previousLink_=nullptr;QLineEdit* previousUrl_=nullptr;QComboBox*items_=nullptr;QProgressBar*progress_=nullptr;QWidget* activeBanner_=nullptr;QToolButton *grid_=nullptr;QCheckBox*showCancelled_=nullptr;QPushButton *copy_=nullptr,*open_=nullptr,*share_=nullptr,*revoke_=nullptr,*inspectLink_=nullptr,*retry_=nullptr,*cancel_=nullptr,*copyImage_=nullptr,*saveAs_=nullptr,*editAgain_=nullptr,*saveDiagnostics_=nullptr;
 QString unlockLinkItemId_,unlockLinkFormat_;
 // Copy text and Show QR code (#1428), beside Edit again and Copy link.
 QPushButton *copyText_=nullptr,*showQr_=nullptr;QPointer<QrCodeWindow> qrWindow_;QTimer* textPoll_=nullptr;QString textOperation_;
 void copyText(const QJsonObject& record);void requestQrCode(const QJsonObject& record);void pollText();
 QStringList restoreSelection_;QString selectedItemId_,sharingId_,sharingFeedback_,deletionId_,activeId_;QJsonObject currentDetail_;bool restoringSelection_=false,deleteAccepting_=false,sharingFeedbackError_=false,sharingStopped_=false,sharingAccepting_=false,sharingPollActive_=false,deletionPollActive_=false,awaitingInitialization_=false,previewLoading_=false;
 QTimer *sharingTimer_=nullptr,*deletionTimer_=nullptr,*searchTimer_=nullptr,*previewRequestTimer_=nullptr;QString previewRequestId_,previewCandidate_;QSet<QString> previewRefused_;quint64 selectionRequest_=0;std::shared_ptr<std::atomic_bool> previewCancelled_;QString pendingPreviewPath_,pixelDimensions_;
 // The item and preview file the inspector shows now, kept across reloads.
 QString shownItemId_,shownPreviewPath_;
 FileDialog* chooser_=nullptr;
 QToolButton *filtersToggle_=nullptr,*clearFilters_=nullptr,*detailsBack_=nullptr,*detailsClose_=nullptr;QWidget *selectionBar_=nullptr,*emptyState_=nullptr;QLabel *selectionCount_=nullptr,*selectionLinkHint_=nullptr,*emptyBody_=nullptr;QPushButton *copyLinks_=nullptr,*deleteSelected_=nullptr,*resetView_=nullptr,*retryLoading_=nullptr,*remove_=nullptr;bool compact_=false,detailsOpen_=false,detailsFromGallery_=false,restoreDetailsOpen_=false,restoreScroll_=false;int galleryScroll_=0,listScroll_=0;
 void chooseCategory(const QString& key);QString category_;QHash<QString,QAction*> categories_;QWidget *footerBar_=nullptr,*footerRow_=nullptr;QWidget* columns_=nullptr;
 // The page heading's count note and the pager's position.
 void updateCountNote();void updatePager();QString countNote()const;QJsonObject pageState()const;
 void goToPage(int page);int pageCount()const;int pagerTotal_=0;
 // Details (P6): wanted stays as chosen (and across sessions) in the wide list;
 // the gallery and compact window open the pane on request.
 bool detailsWanted_=true;void setDetailsWanted(bool);void toggleDetails();bool paneVisible()const;void closeDetails();
 QToolButton *detailsToggle_=nullptr,*selectionDetailsClose_=nullptr,*selectionClear_=nullptr;QLabel *selectionNote_=nullptr,*pagePosition_=nullptr;
 // Filters as chips (P8): each opens its own editor; the panel stays for every filter at once.
 QAction* allFilters_=nullptr;QWidget* filterChips_=nullptr;void updateFilterChips();std::function<void(const QString&,QWidget*)> editFilter_;
 struct FilterEntry {QString key,label,value;};QList<FilterEntry> filterEntries()const;void setFilter(const QString& key,const QString& value);
 // Whether the selection bar replaces the header's heading and tools (P7).
 bool selectionHeader()const;
 // #2179 Share as one page: the selection's action (Share as one page, or Add to page draft while a draft
 // exists), the header's Page draft (N), a page's inspector (its items, Edit as new page) and its recovery.
 struct PageAction {QString label,tooltip,reason;bool enabled=false,visible=false;};
 PageAction pageAction()const;void sharePage(std::function<void(Error,QJsonObject)> done={});void updatePageDraft();void updatePageActions();
 void showPageItems(const QJsonObject& detail);void editPage(const QString& historyId);QJsonObject pageShareState()const;
 QPushButton *sharePage_=nullptr,*editAsNew_=nullptr,*showAllPageItems_=nullptr;QLabel* pageReason_=nullptr;QWidget* pageItems_=nullptr;
 QAction *inspectorPage_=nullptr,*forgetKey_=nullptr;QJsonArray pageItemsShown_;bool pageAdding_=false,revokeReading_=false,pageItemsExpanded_=false;QString pageItemsFor_;
 // The items the last add left out: their reason shows in the inspector, as it does while a draft exists.
 QSet<QString> pageLeftOut_;QString pageReasonShown_;
 // Runs once the selected file's detail arrives (true) or fails (false).
 std::function<void(bool)> afterDetail_;std::function<void()> fitFilters_;
};
}
