#pragma once
#include "UiSession.h"
#include "encrypt/PageBundle.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPointer>
#include <QSet>
#include <QWidget>
#include <QHash>
#include <QImage>
#include <functional>
#include <optional>
class QLabel;class QLineEdit;class QDragEnterEvent;class QDragMoveEvent;class QDropEvent;class QPushButton;class QScrollArea;class QStackedWidget;class QVBoxLayout;class QHBoxLayout;class QBoxLayout;class QTimer;class QComboBox;
namespace putgd {
namespace Ui { class ActivityStrip;class WindowHeader; }
namespace page { class RowWidget;class RowList;class BlockingLine;class NoteLine;class DestinationBox; }
// #2179 Share as one page, called an album wherever people see it (council 2026-12-02): the composer, a sovereign
// window ("Album — put.gd") over the one page draft (the unfinished album) the resident keeps. The window holds no draft of its own beyond edits on their way to the
// resident: every change goes to page.draft set, and every page.draftChanged, destination check or
// passphrase change re-reads page.draft get, so agents, History and this window always agree.
class PageComposer final:public QWidget {
 Q_OBJECT
public:
 explicit PageComposer(UiSession&,QWidget* parent=nullptr);
 ~PageComposer() override;
 // Reads the draft (page.draft get) and shows it.
 void load();
 // Shows a page.draft answer (get, set or addToDraft): {revision, draft, rows, destinations, defaultProfileId},
 // through adopt() like every other answer.
 void apply(const QJsonObject& answer){adopt(answer);}
 // One list item shared by the album and History notices.
 static QString leftOutItem(const QJsonObject& item);
 // History added items (page.addToDraft's answer): shows it, marks and scrolls to the new rows and says what was
 // added and left out until the next change.
 void showAdded(const QJsonObject& answer);
 // Edit page / Edit as new page: the page's manifest becomes the draft, unless another draft holds items.
 // asNew: Edit as new page (true) or Edit page (false); unset, the page's own state decides (shared or not).
 void editPage(const QString& historyId,std::function<void(Error)> done={},std::optional<bool> asNew={});
 // The draft came back from a page that didn't share (Cancel at the sensitive text check).
 void showReturned();
 // Council 2026-12-02: images from this computer go into the album (page.addToDraft {paths}): "Adding N images…" while
 // the copies take longer than 400 ms, then the add's lines as History's adds have. `reply` gets the window's state
 // with the add's added, leftOut and overLimit.
 void addImages(const QStringList& paths,std::function<void(Error,QJsonObject)> reply={});
 // ui.page: drives the window as its controls do and answers its state (see state()).
 void command(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply);
 QJsonObject state() const;
 // Follows the resident live (the default). The UI catalog shows fixed answers, so it turns this off.
 void setLive(bool live){live_=live;}
 // #2288: the size the window opens at in a screen area of `room`: as tall as its rows need, up to heightShare of the
 // room (History's default 880 px of a 1080p screen's free 1,040), and as wide as its content, up to widthShare.
 QSize openingSize(const QSize& room);
 static constexpr double heightShare=0.85,widthShare=0.9;
 // The screen area the window sizes itself in: the screen's free area unless set (the UI catalog and tests set a
 // 1080p screen's, since the offscreen screen is 800×600).
 void setScreenRoom(const QSize& room){room_=room;}
 bool previewsLoading() const {return !thumbLoading_.isEmpty();}
 // Unsaved title, caption, ordering, removal or destination edits not yet acknowledged by the resident (#2976).
 bool hasUnsavedEdits() const {return pendingEdits();}
 // The status lines as the window shows them, for the catalog and tests.
 // A blocking reason (error, and it disables Share unless blocks is false) or a note, with its action.
 // body: a note in body text rather than muted (a privacy fact the person should not miss).
 // warning: a fact the person should weigh before sharing (items uploaded encrypted), with a warning glyph; it never blocks.
 // actionName: the action's full name (its tooltip and accessible name) when actionLabel is shortened.
 // setup: a step still to take (run the test, unlock the passphrase), in main text with a muted glyph, not error red.
 struct Line {QString text,action,actionLabel;bool error=true,blocks=true,body=false,warning=false;QString actionName;bool setup=false;};
 QList<Line> blockingLines() const {return blocking_;}
 QList<Line> noteLines() const {return notes_;}
 // The whole bundle's bytes for these rows and captions (4 + manifest + items), as the resident counts it.
 static qint64 bundleBytes(const QString& title,const QJsonArray& draftRows);
 static constexpr qint64 limitBytes=encrypt::pageLimit;
 static constexpr qint64 manifestLimit=encrypt::maximumManifestBytes;
 static constexpr int titleLimit=encrypt::maximumPageTitle,captionLimit=encrypt::maximumPageCaption,captionCountFrom=850;
signals:
 void historyRequested();
 // Open Destinations: the destination's Encrypted links card, focused on what the reason needs ("test" or
 // "passphrase"); an empty profile opens the Destinations tab.
 void destinationsRequested(const QString& profileId,const QString& focus);
 // The resident accepted Share: the window closes, the page is an ordinary operation.
 void shared(const QString& operationId);
 // Add images… (the empty state's, or the header's once the album has items): the controller opens the picker.
 void addImagesRequested();
 // Files dropped on the window: the controller adds them (addImages) as it does the picker's.
 void imagesDropped(const QStringList& paths);
protected:
 void keyPressEvent(QKeyEvent*) override;
 void dragEnterEvent(QDragEnterEvent*) override;
 void dragMoveEvent(QDragMoveEvent*) override;
 void dropEvent(QDropEvent*) override;
 void resizeEvent(QResizeEvent*) override;
 void showEvent(QShowEvent*) override;
 void hideEvent(QHideEvent*) override;
 void changeEvent(QEvent*) override;
 bool eventFilter(QObject*,QEvent*) override;
private:
 friend class page::RowWidget;friend class page::RowList;
 // Local edits, kept in draft_ and sent to the resident one at a time.
 void edited(bool immediate=true);void save();void saved(quint64 save,Error,const QJsonObject&);
 // #2179 round 6: the person's (or an agent's) unsaved changes, one generation per field: the title, the caption of
 // each row, the order, each removal, the destination and Encrypt. Every change raises its field's generation, even
 // one back to an earlier value. A save records the generations it carried; a field is clean once a save carrying its
 // latest generation is answered (Sol S17). Rows are known by the resident's rowId (Sol S18). The edits ride on every
 // draft the window adopts; an edit of a row that is gone leaves (a caption is named).
 struct Edits {
  quint64 title=0,profile=0,encrypt=0,order=0;QString titleText,profileId;QJsonValue encryptChoice;QStringList orderIds;
  QHash<QString,std::pair<quint64,QString>> captions;QHash<QString,quint64> removed;
  bool empty()const{return !title&&!profile&&!encrypt&&!order&&captions.isEmpty()&&removed.isEmpty();}
 };
 Edits edits_,sent_;quint64 editCount_=0;
 // Each row's resolved facts (name, preview, copy, privacy) by rowId, from the newest answer; rows_ is only ever these,
 // in the order the window shows, made again whenever that order changes (Sol S27).
 QHash<QString,QJsonObject> facts_;void alignFacts();
 bool pendingEdits() const{return !edits_.empty();}
 // `theirs` with the edits on it; lost names the rows whose typed caption had nowhere to go (the row is gone).
 QJsonObject withEdits(QJsonObject theirs,QStringList* lost) const;
 // draft_ again from base_ and the edits, shown.
 void reshow(QStringList* lost=nullptr);void forgetGoneRows();void acknowledge(const Edits& sent);
 static QString rowIdOf(const QJsonObject& row,int index);static QStringList rowKeys(const QJsonArray& rows);
 // The one way an answer that carries a draft reaches the window (reads, Edit page, adds, saves, conflicts, Share and
 // Discard). An older revision than the window holds is ignored. The same revision brings only what isn't the draft
 // (destination checks, which items have copies), and only from a read newer than the one those facts came from:
 // reads go one at a time, numbered (`read`), so a repeated or older one never puts older facts back (Sol S22), and a
 // save's or an add's answer of that revision may have been decided before it. A newer revision becomes the base,
 // with the edits re-applied and saved on it.
 struct Adopted {bool draft=false,kept=false;QStringList lost;};
 Adopted adopt(const QJsonObject& answer,quint64 read=0);
 quint64 readCount_=0,factsRead_=0;
 // The revision a pending Share or Discard expects the draft at: the one shown when it was selected, moved on only by
 // this window's own saves. The resident refuses either when the draft isn't there (Sol S19, S20).
 std::optional<qint64> shareExpect_,discardExpect_;qint64 sentRevision_=-1;
 // "The draft changed." plus what happened to the person's edits, for a conflict.
 QString changedText(const Adopted&,const QString& then) const;
 // While Share admission or Discard is outstanding the draft's controls are read-only (#2179 Sol S13).
 bool locked() const{return sharing_||discarding_;}void updateLocks();
 // false when it can't move: out of range, or a row with no copy left (it can only be removed).
 bool moveRow(int from,int to,bool keepFocus=true);void removeRows(QList<int> rows,bool ask,std::function<void(bool)> done={});
 void setCaption(int row,const QString& text);void setTitle(const QString& text);
 void setDestination(const QString& profileId,bool user);void setEncrypt(bool on,bool user);
 void discard(bool ask,std::function<void(Error)> done={});void share(std::function<void(Error,QJsonObject)> reply={});
 void replaceEarlier(bool ask,std::function<void(bool)> done={});void removeUnavailable(bool ask,std::function<void(bool)> done={});
 // Rebuilds or updates the row widgets from draft_ and rows_, keeping focus on the same row.
 void rebuildTabOrder();void ensureFits();
 // #2288: sizes the window to its content (fitToContent), until the person sizes it themselves (sizeChosen_): on open,
 // and again, only ever taller, when rows are added while it is open. fitted_ is the size it last gave itself;
 // a different one (beyond a compositor's rounding) is the person's.
 void fitToContent(bool shrink);bool personSized() const;QSize screenRoom() const;
 QSize fitted_,room_;int fittedRows_=-1;bool sizeChosen_=false,fitOnRead_=false;
 // The band's width in one row, To at its shortest.
 int bandOneRow() const;
 void syncRows();void renumber();void updateBand();void updateLines();void placeBand();void scrollToRow(int row);
 bool typed() const;bool captioned(const QList<int>& rows) const;
 QJsonObject destination(const QString& profileId) const;QString chosenProfile() const;
 // A saved destination by its id, whether or not it can show pages; empty when it's gone.
 QJsonObject anyDestination(const QString& profileId) const;
 QString destinationName(const QJsonObject&) const;
 // The Encrypt toggle: its default rule, whether it is on, and why it can't be.
 bool encryptDefault() const;bool encryptOn() const;
 // What Share needs: empty when it can share.
 QString shareBlocker() const;
 // What the empty list says to do next.
 QString emptyHint() const;
 QJsonObject encryptState() const;QJsonArray rowsState() const;QJsonObject destinationState() const;
 void setStatus(const QString& text,bool error=false);
 void lineAction(const QString& action);void fitNotes();
 // Runs once every local edit reached the resident (or failed to).
 void flush(std::function<void(Error)> done);
 bool canEncrypt() const;
 static encrypt::PageManifest manifest(const QString& title,const QJsonArray& draftRows,const QJsonArray& resolved);
 static qint64 localBundleBytes(const QString& title,const QJsonArray& draftRows,const QJsonArray& resolved);
 qint64 manifestBytes() const;qint64 contentBytes() const;
 // The rows the page holds (a row with no copy left can't) and their resolved rows; the total they add up to.
 QJsonArray countedRows(QJsonArray* resolved) const;qint64 totalBytes() const;
 void clearAddStatus();
 // A question the window asks before acting (Discard draft…, Remove on a captioned row): true when accepted.
 bool ask(const QString& topic,const QString& text,const QString& action);
 UiSession& session_;
 Ui::WindowHeader* header_=nullptr;QVBoxLayout* top_=nullptr;
 QLineEdit* title_=nullptr;QLabel* keeps_=nullptr;QLabel* receipt_=nullptr;
 // "Unfinished album · not shared yet" and the header's Add images… (council 2026-12-02).
 QLabel* unfinished_=nullptr;QPushButton* addImages_=nullptr;void updateUnfinished();
 // Adds of images on their way (adding_), the last one's count, and whether "Adding N images…" shows yet.
 int adding_=0,addingCount_=0;bool addingShown_=false;QTimer* addingDelay_=nullptr;
 QStackedWidget* stack_=nullptr;QScrollArea* scroll_=nullptr;page::RowList* list_=nullptr;QVBoxLayout* rowsLayout_=nullptr;QWidget* empty_=nullptr;
 QWidget* blockingBox_=nullptr;QVBoxLayout* blockingLayout_=nullptr;
 QWidget* band_=nullptr;QBoxLayout* bandLayout_=nullptr;QHBoxLayout *firstRow_=nullptr,*secondRow_=nullptr;bool bandWrapped_=false;
 QPushButton *discard_=nullptr,*encrypt_=nullptr,*share_=nullptr;QLabel *toLabel_=nullptr,*total_=nullptr;page::DestinationBox* to_=nullptr;
 QScrollArea* notesScroll_=nullptr;QWidget* notesBox_=nullptr;QVBoxLayout* notesLayout_=nullptr;
 QList<page::RowWidget*> rowWidgets_;
 QTimer* saveDelay_=nullptr;
 // The draft as last known plus local edits, its revision, and the resident's resolved rows and destinations.
 // revision_ is the resident's draft revision this window shows, a whole number (-1 until read).
 // base_: the draft as the resident last confirmed it. draft_ is base_ with the person's edits (edits_) on it.
 QJsonObject base_;
 QJsonObject draft_;QJsonArray rows_,destinations_;qint64 revision_=-1;QString defaultProfile_;bool loaded_=false,saving_=false,dirty_=false,discarding_=false;
 // The save on its way (0 when none): an answer for any other is a repeat or out of date, and only its draft counts.
 quint64 saveCount_=0,inFlightSave_=0;
 // After an add: the new rows (marked for a moment), the count before, and the add's lines until the next change.
 // The rows that were in the draft before the last add (by rowId): what Replace the earlier N removes.
 QSet<int> marked_;QStringList earlier_;QList<int> earlierRows()const;QList<Line> addLines_;QTimer* markTimer_=nullptr;
 // A refusal or outcome in the status area ("Nothing was shared.", an admission error), until the next change.
 QString status_;bool statusError_=false;
 // Captions that had nowhere to go (another writer removed their rows): named in their own line until the next edit, so
 // no other status replaces it unseen.
 QStringList lostCaptions_;
 // The first read failed and is being tried again (every readRetryMs_, doubling to 8 s).
 bool readRetrying_=false;int readRetryMs_=500;
 // Why the last page.draft set failed; it blocks Share until a save succeeds.
 QString saveError_;
 // Previews by path, loaded off the UI thread once.
 QHash<QString,QImage> thumbs_;QSet<QString> thumbLoading_;
 QList<Line> blocking_,notes_;
 bool sharing_=false,live_=true,focusOnOpen_=true;
 // A page.draft get is on its way (the window opened, or an agent asked): Share waits for it.
 bool refreshing_=false;
 // page.draft get, one at a time, each numbered (`read`, for adopt()). Requests made while a read is on its way share
 // the next.
 void readDraft(std::function<void(Error,const QJsonObject&,quint64 read)> then);
 void startRead(QList<std::function<void(Error,const QJsonObject&,quint64)>> waiting);
 bool reading_=false;QList<std::function<void(Error,const QJsonObject&,quint64)>> readAfter_;
 Ui::ActivityStrip* loading_=nullptr;QTimer* loadingDelay_=nullptr;
 QList<std::function<void(Error)>> afterSave_;
 // The rows the over-limit line suggests removing (draft indexes), for its Remove action.
 QList<int> overRows_;
 // What the reasons, notes and To list last showed: they are rebuilt only when it changes.
 QString linesShown_,toShown_;
};
}
