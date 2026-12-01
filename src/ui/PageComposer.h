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
class QLabel;class QLineEdit;class QPushButton;class QScrollArea;class QStackedWidget;class QVBoxLayout;class QHBoxLayout;class QBoxLayout;class QTimer;class QComboBox;
namespace putgd {
namespace Ui { class ActivityStrip; }
namespace page { class RowWidget;class RowList;class BlockingLine;class NoteLine;class DestinationBox; }
// #2179 Share as one page: the composer, a sovereign window ("Share as one page — put.gd") over the one
// page draft the resident keeps. The window holds no draft of its own beyond edits on their way to the
// resident: every change goes to page.draft set, and every page.draftChanged, destination check or
// passphrase change re-reads page.draft get, so agents, History and this window always agree.
class PageComposer final:public QWidget {
 Q_OBJECT
public:
 explicit PageComposer(UiSession&,QWidget* parent=nullptr);
 ~PageComposer() override;
 // Reads the draft (page.draft get) and shows it.
 void load();
 // Shows a page.draft answer (get, set or addToDraft): {revision, draft, rows, destinations, defaultProfileId}.
 void apply(const QJsonObject& answer);
 // History added items (page.addToDraft's answer): shows it, marks and scrolls to the new rows and says what was
 // added and left out until the next change.
 void showAdded(const QJsonObject& answer);
 // Edit page / Edit as new page: the page's manifest becomes the draft, unless another draft holds items.
 // asNew: Edit as new page (true) or Edit page (false); unset, the page's own state decides (shared or not).
 void editPage(const QString& historyId,std::function<void(Error)> done={},std::optional<bool> asNew={});
 // The draft came back from a page that didn't share (Cancel at the sensitive text check).
 void showReturned();
 // ui.page: drives the window as its controls do and answers its state (see state()).
 void command(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply);
 QJsonObject state() const;
 // Follows the resident live (the default). The UI catalog shows fixed answers, so it turns this off.
 void setLive(bool live){live_=live;}
 bool previewsLoading() const {return !thumbLoading_.isEmpty();}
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
 // "passphrase"); an empty profile opens Settings → Destinations.
 void destinationsRequested(const QString& profileId,const QString& focus);
 // The resident accepted Share: the window closes, the page is an ordinary operation.
 void shared(const QString& operationId);
protected:
 void keyPressEvent(QKeyEvent*) override;
 void resizeEvent(QResizeEvent*) override;
 void showEvent(QShowEvent*) override;
 void hideEvent(QHideEvent*) override;
 void changeEvent(QEvent*) override;
 bool eventFilter(QObject*,QEvent*) override;
private:
 friend class page::RowWidget;friend class page::RowList;
 // Local edits, kept in draft_ and sent to the resident one at a time.
 void edited(bool immediate=true);void save();void saved(Error,const QJsonObject&);
 // The title and captions this person changed since the resident last confirmed the draft, put back on `theirs` (the
 // rows that are still there); `kept` says whether any was.
 // lost, when given, names the rows whose typed caption had nowhere to go (the other writer removed them).
 QJsonObject keepLocalEdits(QJsonObject theirs,bool& kept,QStringList* lost=nullptr) const;
 // false when it can't move: out of range, or a row with no copy left (it can only be removed).
 bool moveRow(int from,int to,bool keepFocus=true);void removeRows(QList<int> rows,bool ask,std::function<void(bool)> done={});
 void setCaption(int row,const QString& text);void setTitle(const QString& text);
 void setDestination(const QString& profileId,bool user);void setEncrypt(bool on,bool user);
 void discard(bool ask,std::function<void(Error)> done={});void share(std::function<void(Error,QJsonObject)> reply={});
 void replaceEarlier(bool ask,std::function<void(bool)> done={});void removeUnavailable(bool ask,std::function<void(bool)> done={});
 // Rebuilds or updates the row widgets from draft_ and rows_, keeping focus on the same row.
 void rebuildTabOrder();void fitHeightOnce();void ensureFits();bool fitted_=false;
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
 bool ask(const QString& title,const QString& text,const QString& action);
 UiSession& session_;
 QLineEdit* title_=nullptr;QLabel* keeps_=nullptr;
 QStackedWidget* stack_=nullptr;QScrollArea* scroll_=nullptr;page::RowList* list_=nullptr;QVBoxLayout* rowsLayout_=nullptr;QWidget* empty_=nullptr;
 QWidget* blockingBox_=nullptr;QVBoxLayout* blockingLayout_=nullptr;
 QWidget* band_=nullptr;QBoxLayout* bandLayout_=nullptr;QHBoxLayout *firstRow_=nullptr,*secondRow_=nullptr;bool bandWrapped_=false;
 QPushButton *discard_=nullptr,*encrypt_=nullptr,*share_=nullptr;QLabel *toLabel_=nullptr,*total_=nullptr;page::DestinationBox* to_=nullptr;
 QScrollArea* notesScroll_=nullptr;QWidget* notesBox_=nullptr;QVBoxLayout* notesLayout_=nullptr;
 QList<page::RowWidget*> rowWidgets_;
 QTimer* saveDelay_=nullptr;
 // The draft as last known plus local edits, its revision, and the resident's resolved rows and destinations.
 // revision_ is the resident's draft revision this window shows, a whole number (-1 until read).
 // base_: the draft as the resident last confirmed it; sending_: the draft a save is carrying. Edits since base_ are
 // the person's own, and survive a conflict.
 QJsonObject base_,sending_;
 QJsonObject draft_;QJsonArray rows_,destinations_;qint64 revision_=-1;QString defaultProfile_;bool loaded_=false,saving_=false,dirty_=false,reloadPending_=false;
 // After an add: the new rows (marked for a moment), the count before, and the add's lines until the next change.
 QSet<int> marked_;int earlier_=0;QList<Line> addLines_;QTimer* markTimer_=nullptr;
 // A refusal or outcome in the status area ("Nothing was shared.", an admission error), until the next change.
 QString status_;bool statusError_=false;
 // Why the last page.draft set failed; it blocks Share until a save succeeds.
 QString saveError_;
 // Previews by path, loaded off the UI thread once.
 QHash<QString,QImage> thumbs_;QSet<QString> thumbLoading_;
 QList<Line> blocking_,notes_;
 bool sharing_=false,live_=true,focusOnOpen_=true;
 // A page.draft get is on its way (the window opened, or an agent asked): Share waits for it.
 bool refreshing_=false;
 // page.draft get, one at a time; `then` is told whether the answer may be shown: its revision isn't older than
 // the one the window holds (an error is always current). Requests made while a read is on its way share the next.
 void readDraft(std::function<void(Error,const QJsonObject&,bool current)> then);
 void startRead(QList<std::function<void(Error,const QJsonObject&,bool)>> waiting);
 // Shows a current read: the first one keeps a title typed before it (and saves it); later ones wait for unsaved edits.
 void showRead(const QJsonObject& answer);
 bool reading_=false;QList<std::function<void(Error,const QJsonObject&,bool)>> readAfter_;
 Ui::ActivityStrip* loading_=nullptr;QTimer* loadingDelay_=nullptr;
 QList<std::function<void(Error)>> afterSave_;
 // The rows the over-limit line suggests removing (draft indexes), for its Remove action.
 QList<int> overRows_;
 // What the reasons, notes and To list last showed: they are rebuilt only when it changes.
 QString linesShown_,toShown_;
};
}
