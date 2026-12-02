#pragma once
#include "OperationService.h"
#include <QObject>
#include <QSet>
#include <memory>
namespace putgd {
// Share as one page (#2179): the page draft, page.share, page.inspect and page.addToDraft.
//
// There is one draft. The resident is its only writer (the composer window and agents change it through these
// methods); it is kept in the data folder as page-draft.json with a revision that grows on every change. Each
// distinct source operation of the draft is pinned in OperationService, so artifact cleanup can't take its bytes,
// from the moment a row is added until it is removed, the draft is discarded or it is shared.
class PageService final:public QObject {
 Q_OBJECT
public:
 explicit PageService(OperationService&,QObject* parent=nullptr);
 // Most items a page holds, and most History IDs one page.addToDraft takes.
 static constexpr int maximumItems=50,maximumAdd=500,maximumTitle=120,maximumCaption=1000,maximumName=200;
 // page.share, its params already checked for shape by LocalServer.
 void share(const QJsonObject& params,JsonReply);
 void inspect(const QString& historyId,JsonReply);
 // page.draft get, set (with the revision it was based on) and discard.
 void draft(const QString& action,const QJsonObject& params,JsonReply);
 void addToDraft(const QStringList& historyIds,JsonReply);
 // What ui.snapshot carries: {revision, rows, typed}. typed: the draft holds typed work (a title, or a caption), so
 // it counts as a draft even without rows.
 QJsonObject snapshot() const {return {{"revision",double(revision_)},{"rows",draft_.value("rows").toArray().size()},{"typed",typed()}};}
 // The UI view a returned draft opens ("page:returned").
 void setUiActivation(std::function<void(const QString&)> activate) {activate_=std::move(activate);}
 // Tests: runs on the worker that looks up a draft's pins, before it does, so a test can hold it there, or fail the
 // lookup by setting the error.
 void setRepinGateForTesting(std::function<void(Error&)> gate) {repinGateForTesting_=std::move(gate);}
 // Runs on the worker that reads a draft answer's rows, before it reads them (a test stalls it there, as a dead mount would).
 void setAnswerGateForTesting(std::function<void()> gate) {answerGateForTesting_=std::move(gate);}
 // Tests: runs on the worker that looks up a share's items, before it does, so a test can hold it there (a stalled lookup).
 void setAdmissionGateForTesting(std::function<void()> gate) {admissionGateForTesting_=std::move(gate);}
 // The draft's shape, as page.draft set takes it; invalid_request when it is wrong.
 static Error validateDraft(const QJsonObject&);
 // #2179: every row of the draft has a rowId, the resident's own name for it. rowIds come only from a counter kept
 // with the draft (across restarts), so none is ever given out twice. A row keeps the rowId it carries only when
 // `allowed` (the rowIds the draft holds right now) names it for the same source (History item and SHA-256); any
 // other rowId (one a removed row had, one from an earlier page, one now on another source) is replaced by a new one
 // (Sol S25, S32, S35). The window keys rows, captions, order and removals by it.
 QJsonObject withRowIds(QJsonObject draft,const QHash<QString,QString>& allowed,bool* assigned=nullptr);
 // A row's source, for withRowIds: its History item (or, for a row kept from an earlier page, that page) and SHA-256.
 static QString rowSource(const QJsonObject& row);
 // The rowIds a draft's rows hold, by source.
 static QHash<QString,QString> rowIdsOf(const QJsonObject& draft);
 // The name an item goes on a page under: the one it was uploaded under, else the one its upload would get now.
 static QString pageName(const QJsonObject& record,const Settings&);
signals:
 // The draft changed (page.draftChanged): ui.snapshot's pageDraft.revision tells the window.
 void draftChanged(qint64 revision);
private:
 // Typed work in the draft (a title or a caption); an empty draft has neither that nor rows, and only an empty
 // draft takes a returned one.
 bool typed() const {bool any=!draft_.value("title").toString().trimmed().isEmpty();for(const auto& row:draft_.value("rows").toArray())any|=!row.toObject().value("caption").toString().trimmed().isEmpty();return any;}
 bool empty() const {return draft_.value("rows").toArray().isEmpty()&&!typed();}
 void load();
 // Writes this draft and revision to the data folder (atomically); history_io when it couldn't.
 Error persist(const QJsonObject& draft,qint64 revision) const;
 // Replaces the draft (revision + 1) once it is saved, pins its sources, says so, and then calls `done`; a draft
 // that couldn't be saved changes nothing and `done` gets the error.
 // `done` also gets the revision and draft this change committed, as they were when it was saved: another writer's
 // change that lands before the pins are taken never replaces them (#2279).
 void replace(const QJsonObject& draft,std::function<void(Error,qint64 committed,const QJsonObject& saved)> done={});
 // Pins the draft's source operations, then releases the earlier pins, then calls `done`. When the lookup fails the
 // earlier pins stay and cleanup is held off entirely (it removes no source at all, pinned or not) until a lookup,
 // retried with backoff, succeeds. `done` still runs then: the change is acknowledged once cleanup can't take any of
 // its sources, so the draft keeps working while History can't be read.
 void repin(std::function<void()> done={});
 // Answers the current draft, as get does.
 void answerDraft(QJsonObject extra,JsonReply);
 // Answers exactly this draft at this revision: a change's own committed draft, whatever the draft is by then.
 void answerDraft(QJsonObject extra,JsonReply,const QJsonObject& draft,qint64 revision);
 void admit(const QJsonObject& params,JsonReply);
 // page_draft_conflict with the current draft's whole answer, for a share of a draft that moved on.
 void conflict(JsonReply);
 // The draft is no longer `snapshot` at `revision`: another revision, or other rows (rowId and source) or order.
 bool moved(const QJsonObject& snapshot,qint64 revision) const;
 OperationService& operations_;
 QString path_;
 QJsonObject draft_;
 qint64 revision_=0,pinGeneration_=0;
 QStringList draftPins_;
 std::function<void(const QString&)> activate_;
 // Revisions of the draft a page.share is resolving or admitting: a second Share of the same revision is refused
 // (operation_busy) until the first is answered (#2179 P15). It never holds set, add or discard (Sol S29, S33, S36).
 QSet<qint64> sharing_;
 // The next rowId's number, saved with the draft.
 qint64 nextRowId_=1;
 std::function<void()> admissionGateForTesting_;
 // The draft read at startup holds cleanup off until its pins are taken.
 bool startupPinning_=false;
 // The last pin lookup failed: cleanup is held off (one beginPinning) until a later lookup succeeds.
 bool pinsUnknown_=false;
 // The next retry of a failed pin lookup: 0.5 s, doubling to at most a minute, back to 0.5 s once one succeeds.
 int repinRetryMs_=500;
 std::function<void(Error&)> repinGateForTesting_;
 std::function<void()> answerGateForTesting_;
};
}
