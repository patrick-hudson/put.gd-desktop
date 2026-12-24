#pragma once
#include "UiSession.h"
#include <QAbstractListModel>
#include <QCache>
#include <QDateTime>
#include <QElapsedTimer>
#include <QImage>
#include <QJsonArray>
#include <QSet>
namespace putgd {
struct UiHistoryQuery { int limit=50,offset=0;QString search,category,mime,profileId,uploadStatus,localStatus,remoteStatus,from,to; };
class HistoryModel final:public QAbstractListModel {
 Q_OBJECT
public:
 enum Role { RecordRole=Qt::UserRole+1, SubtitleRole, DayRole, ThumbnailRole, ActiveRole, FailedRole, ProgressRole, PrimaryActionRole,
  // The History list's Destination and Created columns (2026-10-26).
  OutputRole, CreatedRole,
  // Day sections: SectionRole is the section a row belongs to ("In progress",
  // "Today", "Saturday, November 7 · continued"); DayRole is the same text on
  // the row that starts a section and empty on the others. DayCountRole is
  // that section's stored files within the query ("14 items"), empty while
  // unknown. CreatedTipRole is the full timestamp behind the time column.
  SectionRole, DayCountRole, CreatedTipRole,
  // The primary action as a RowAction (int). Code decides by this, never by PrimaryActionRole's words.
  PrimaryKindRole,
  // The detail line as facts (QVariant of QList<Fact>): SubtitleRole is their words joined with " · ".
  FactsRole };
 // What a row's primary action does. Its label (PrimaryActionRole) is only what the button says.
 enum class RowAction { None, RetryDeletion, EditAlbum, RetryUpload, CopyResult, FinishShareLink, RetryLocalSave, CopyLink };
 explicit HistoryModel(UiSession&,QObject* parent=nullptr);
 int rowCount(const QModelIndex& parent={})const override;
 QVariant data(const QModelIndex&,int role=Qt::DisplayRole)const override;
 // #2182: a row with a saved local copy or a live link can be dragged out.
 Qt::ItemFlags flags(const QModelIndex&)const override;
 void setQuery(const UiHistoryQuery&);void refresh();void retryLoad(bool filtered=false);QJsonObject record(int)const;bool linkAvailable(int)const;
 bool busy()const{return queryBusy_||initialLoading_;}
 bool initialLoading()const{return initialLoading_;}
 qint64 total()const{return total_;}
 // Rows with no stored file that have ended (refused, failed or cancelled before storing one): shown under All items
 // beside the stored files, so the All items, search, pager and day counts include them; paging stays by stored files.
 qint64 noFileRows()const{return noFileRows_;}
 qint64 noFileRows(const QDate& day)const{return noFileByDate_.value(day);}
 qint64 allNoFileRows()const{return allNoFileRows_;}
 const UiHistoryQuery& query()const{return query_;}
 // Stored files the page holds (history.list records, not grouped rows).
 int filesReturned()const{return records_.size();}
 // Failed uploads: no day sections; the time column carries the date.
 bool daySections()const{return query_.uploadStatus!="failed";}
 // history.counts for the page shown: totals per category (all, images,
 // videos, text+other, links, failed) ignoring the search and filters, empty until
 // known ("all" includes ended no-file rows); and each day's count on the page within the query.
 QJsonObject categoryTotals()const;
 QJsonArray dayCounts()const;
 // One long date form for the details pane and tooltips; the time column's text.
 static QString longTimestamp(const QDateTime&);
 static QString timeColumn(const QDateTime&,bool withDate);
 void setShowCancelled(bool);bool showCancelled()const{return showCancelled_;}
 QJsonArray activeOperations()const;static int operationProgress(const QJsonObject&);
 void releaseThumbnails();
 // KB to hold a page's largest thumbnails, 32 bits a pixel once loaded. A view repaints
 // every visible tile in order, and an LRU cache smaller than that misses on all of them.
 static int thumbnailCacheCost(int rows){return qMax(8192,rows*(360*220*4/1024+1));}
 // Reads a preview again once it has been made (#190) at a path whose earlier read failed.
 void reloadThumbnail(const QString& path);
 // A video poster's length (#112): the PNG text key the helper writes, and m:ss.
 static constexpr const char* durationKey="putgd-duration-ms";
 static QString duration(qint64 milliseconds);
 // A request a destination rule stopped before anything was stored (Error.h refusedByRule): "Didn't start", muted,
 // not failed, no Retry and no diagnostics. Its cause (the notice without its recovery sentence), and the
 // destination whose Other uploads would fix it (empty when that can't).
 static bool refusedByRule(const QJsonObject& row);
 static QString refusalCause(const QJsonObject& row);
 static QString refusalProfile(const QJsonObject& row);
 static QString fileSize(qint64);static QString friendlyAction(const QString&);
 // One fact of a row's detail line or status ("Uploaded", "Shared link", "PNG"), with what it is. The window lays
 // facts out, colours and wraps them from these fields, never from their words.
 enum class FactRole { Kind, Size, Count, Destination, Label, State };
 enum class Tone { Neutral, Danger, Success };
 struct Fact {
  QString text;FactRole role=FactRole::State;Tone tone=Tone::Neutral;
  // What it says, as code reads it ("uploaded", "shared_link", "error", "note"): equal keys say the same outcome.
  QString key;
  // A state word the row's status also says, shown in the outcome font.
  bool outcome=false;
 };
 // The row's status as facts: its failure label first when it failed. failedTarget names where a failed upload
 // was going: its label then reads "Upload to <name> failed".
 enum class Presentation { Full, Row };
 static QList<Fact> statusFacts(const QJsonObject&,const QString& failedTarget={},Presentation=Presentation::Full);
 // Facts' words, joined with " · ".
 static QString joined(const QList<Fact>&);
 static QString statusText(const QJsonObject&);
 // failureLead is set when the text starts with the row's failure label (failureLabel).
 static QString statusText(const QJsonObject&,bool* failureLead);
 // The remote or share state that outranks the upload's own outcome, as code reads it ("deletion_failed",
 // "share_changed"), and its words; both empty when none does.
 static QString remoteState(const QJsonObject&);
 static QString remoteStateText(const QJsonObject&);
 // The inspector's state rows (Upload, Local copy, Link, Remote file) leave out what its outcome line and its
 // no-local-copy note already say. Which they say is read from the keys of the facts they show, never their words.
 enum class InspectorRow { Upload, LocalCopy, Link, Remote };
 // What a list of shown facts says for record r: each fact's key, and "failure:upload" or "failure:local_save"
 // when one is r's failure label.
 static QSet<QString> saidKeys(const QList<Fact>& facts,const QJsonObject& r);
 // Whether said (saidKeys of the outcome line and of a shown note) already says row's value for record r. link is
 // the Link row's value as code reads it (inspectorLink).
 static bool inspectorRowSaid(InspectorRow row,const QJsonObject& r,const QSet<QString>& said,const QString& link={});
 // The Link row's value for r as code reads it: not_created, expired, created, not_given_out, not_finished, or
 // share:<shareStatus>.
 static QString inspectorLink(const QJsonObject& r);
 static bool localCopyUnavailable(const QJsonObject&);
 // A failure that stored no file, such as an image too large to edit. There is
 // nothing to upload, save or copy again; only a new capture can follow.
 static bool storedNothing(const QJsonObject&);
 // Short failure label: what failed, not the error message.
 static QString failureLabel(const QJsonObject&);
 // What failed, as code reads it: failureLabel is only its words.
 enum class Failure { Upload, LocalSave, AlbumNotShared, Edit, TextRecognition, Capture };
 static Failure failure(const QJsonObject&);
 // #2079: "Encrypted" or "Encrypted, key forgotten" for an encrypted record; empty otherwise.
 static QString encryptedLabel(const QJsonObject&);
 // #2179 Share as one page. A page is one History record (mime pageMime) whose `page` holds its manifest and
 // sources; a row of it has exactly one file.
 static constexpr const char* pageMime="application/vnd.putgd.page";
 static bool isPage(const QJsonObject& record);
 static QJsonObject page(const QJsonObject& record){return record.value("page").toObject();}
 // The page's items as its manifest lists them ({name, type, size, caption}), in order.
 static QJsonArray pageItems(const QJsonObject& record);
 static int pageItemCount(const QJsonObject& record);
 // A failed or cancelled page's recovery: "Edit page" when it has no built page to send (it failed before its
 // upload, or cleanup took the built file) or its upload was cancelled before it completed, "Retry upload" when it
 // does; empty when its upload completed before the cancel (a shared page: Edit as new page), when it isn't such
 // a page, or when it was shared again.
 static QString pageRecovery(const QJsonObject& record);
 // The same recovery as an action: RowAction::EditAlbum, RowAction::RetryUpload or RowAction::None.
 static RowAction pageRecoveryAction(const QJsonObject& record);
 // The button text of a row action on this row ("Retry 3 uploads", "Finish share links").
 static QString actionLabel(RowAction,const QJsonObject& record);
 // Edit as new page: only a page whose upload is done, not shared again and not running or settling.
 static bool pageEditableAsNew(const QJsonObject& record);
 // An untitled album, whose name already says "Album · N items", or "Page · N items" when it was shared before albums
 // were called that (council 2026-12-02): both prefixes count, so an older row's name never reads as a title.
 static bool untitledPage(const QJsonObject& record);
 // The name a row shows: an untitled album's older "Page · N items" reads "Album · N items".
 static QString shownName(const QJsonObject& record);
 // Why one stored file can't go on a page (the resident's pageAddable reason, word for word); empty when it can.
 static QString pageUnaddable(const QJsonObject& file);
 // The same for a row: empty when any of its files can go on a page, else the first file's reason.
 static QString pageRowUnaddable(const QJsonObject& row);
 // What a row (a capture group) can do now. The inline action, the inspector,
 // the row menu and the selection strip all ask these, so none of them offers
 // a command the resident would refuse for this row's state and receipts.
 static bool failed(const QJsonObject&);static bool retryUpload(const QJsonObject&);
 // #2287: Retry upload re-runs the whole operation (OperationService::retry), so a file whose row offers it says how
 // many uploads it starts: "Retry upload", or "Retry 3 uploads" when other files of the same upload go again too,
 // which retryScope names; empty when only this file goes.
 static QString retryUploadLabel(const QJsonObject&);static QString retryScope(const QJsonObject&);
 // The same for Copy result, which copies every saved local result of the operation: "Copy 3 results".
 static QString copyResultLabel(const QJsonObject&);
 // #2287: whether the row is running work it can cancel, and what its Cancel says: on a file of a batch it stops only
 // that file (operation.cancel itemId), so it says so ("Cancel this file"); the row menu, else, says "Cancel operation"
 // and the details pane "Cancel this upload". The feedback after a file's Cancel says the other files go on.
 static bool cancellable(const QJsonObject&);static QString cancelLabel(const QJsonObject&,bool menu);static QString cancelFeedback(bool oneFile);
 // #1496: a row whose files are all uploaded and some of whose wanted links were not
 // confirmed or not made. Its label is "Finish share link", or "Finish share links"
 // when the link-only retry may make more than one; empty when it does not apply.
 static bool finishShareLink(const QJsonObject&);static bool settling(const QJsonObject&);static QString finishShareLabel(const QJsonObject&);
 static bool retryLocalSave(const QJsonObject&);static bool copyLocalResult(const QJsonObject&);
 // One stored file whose original remote target delete.prepare can accept.
 static bool remoteDeletable(const QJsonObject& file);
signals:void activityChanged();void busyChanged(bool);void loaded();void error(const QString&);void countsChanged();
private:
 void rebuild();void loadThumbnail(const QString&)const;void nextThumbnail()const;bool scanDestinations()const;
 // One counts request per change of the page's files (never per progress update).
 void requestCounts();QString section(int row)const;QString destination(int row,bool* onDevice=nullptr)const;
 // The detail line's facts: kind · size · count · destination · state.
 QList<Fact> subtitleFacts(int row)const;
 static QList<Fact> statusFactsOf(const QJsonObject&,const QString& failedTarget,Presentation);
 // Rows in the same section have the same key: "active", or the row's local date.
 QString sectionKey(int row)const;
 // What the row offers and whether it failed: fixed until the next rebuild.
 struct RowFacts {bool active=false,failed=false,draggable=false;RowAction action=RowAction::None;QString primary;bool operator==(const RowFacts&)const=default;};
 static RowFacts rowFacts(const QJsonObject&);
 QString dayLabel(int row)const;
 // Per row, kept with rows_: the parsed local creation time and facts that
 // every paint asks for many times (#1064).
 UiSession& history_;UiHistoryQuery query_;QList<QJsonObject> rows_;QList<QDateTime> createdAt_;QList<RowFacts> facts_;mutable QStringList dayLabels_;mutable QDate dayLabelsFor_;bool multipleDestinations_=false;QJsonArray records_,operations_;qint64 total_=0;quint64 request_=0;
 qint64 allNoFileRows_=0,noFileRows_=0;QHash<QDate,qint64> noFileByDate_;
 QJsonObject categoryTotals_;QHash<QDate,qint64> dayCounts_;QDate continued_;QString countsKey_;QElapsedTimer countsAge_;quint64 countsRequest_=0;
 bool queryBusy_=false,initialLoading_=false,hasLoadedOnce_=false,loadInFlight_=false,loadPending_=false,showCancelled_=false;
 mutable QCache<QString,QImage> thumbnails_{8192};mutable QStringList thumbnailQueue_;mutable QSet<QString> thumbnailRequested_;mutable int thumbnailsLoading_=0;mutable quint64 thumbnailTicket_=0;mutable QHash<QString,quint64> thumbnailTickets_;mutable quint64 thumbnailGeneration_=0;qint64 timesMinute_=0;
};
}
Q_DECLARE_METATYPE(QList<putgd::HistoryModel::Fact>)
