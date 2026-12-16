#pragma once
#include "CaptureStyle.h"
#include "Error.h"
#include <QByteArray>
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <QStringList>

class QFile;

namespace putgd {
// Thread-safe handle to one live editor. The session thread queues agent
// commands; the editor worker relays them over the helper's private pipes.
class EditorSession final {
public:
 using Reply=std::function<void(Error,QJsonObject)>;
 // Replies run on the editor worker thread; callers marshal them.
 void request(const QString& command,const QJsonObject& params,Reply);
 // #1804: a decision for the prompt now shown. `prompt` above 0 must be that prompt's number
 // (prompts are counted per session, one per checked file); checked under the same lock that queues it.
 void decide(const QString& choice,int prompt,Reply);
 void notePrompt(){std::lock_guard lock(mutex_);++prompts_;phase_="prompt";}
 // The prompt now waiting, by number, or 0: phase and number read together (#1829).
 int waitingPrompt() const {std::lock_guard lock(mutex_);return phase_=="prompt"?prompts_:0;}
 void setAppearance(const QString&);
 QString takeAppearance();
 void cancel() {cancelled_.store(true);}
 bool cancelled() const {return cancelled_.load();}
 // starting → editing → finalizing → closed; a recoverable preparation
 // failure returns finalizing → editing.
 QString phase() const;
 struct Pending {QString command;QJsonObject params;Reply reply;};
 QList<Pending> take();
 void setPhase(const QString&);
 // Copy image: the resident puts the helper's checked PNG on the clipboard
 // and calls `done` once (from any thread); the worker relays the outcome.
 using CopyHandler=std::function<void(QByteArray png,std::function<void(Error)> done)>;
 void setCopyHandler(CopyHandler);
 CopyHandler copyHandler() const;
 void finishCopy(Error);
 std::optional<Error> takeCopyResult();
 // Copy text (#1428): the editor's recognized text or a code's content, which
 // the resident copies as an explicit copy; `done` once, from any thread.
 using TextCopyHandler=std::function<void(QString text,std::function<void(Error)> done)>;
 void setTextCopyHandler(TextCopyHandler);
 TextCopyHandler textCopyHandler() const;
 void finishTextCopy(const QString& copyId,Error);
 QList<std::pair<QString,Error>> takeTextCopyResults();
 // #1804: a check reached its prompt ("prompt", with kinds and counts only) or
 // became an edit ("editing"). Called on the editor worker thread.
 using PhaseHandler=std::function<void(const QString& phase,const QJsonObject& findings)>;
 void setPhaseHandler(PhaseHandler);
 PhaseHandler phaseHandler() const;
 // #2079: the window's Encrypt toggle changed. Called on the editor worker thread.
 using EncryptHandler=std::function<void(bool on)>;
 void setEncryptHandler(EncryptHandler);
 EncryptHandler encryptHandler() const;
 // The window's destination switcher chose another saved destination (empty: the operation's
 // own). Called on the editor worker thread.
 using DestinationHandler=std::function<void(const QString& profileId)>;
 void setDestinationHandler(DestinationHandler);
 DestinationHandler destinationHandler() const;
 // #2134: Not sensitive in a check's prompt or its editor. The worker hands over the original image as it was
 // staged (byte for byte, `suffix` png or jpg), the covered PNG and the helper's report JSON (checked against the
 // digests it announced), `from` prompt or editor. The resident saves the report and calls `done` once, from any
 // thread, with {name, bytes} or an error; the worker relays it as reportResult.
 struct Report {QByteArray original;QString suffix;QByteArray covered;QByteArray json;QString from;};
 using ReportHandler=std::function<void(Report,std::function<void(Error,QJsonObject)> done)>;
 void setReportHandler(ReportHandler);
 ReportHandler reportHandler() const;
 void finishReport(const QString& reportId,Error,QJsonObject);
 struct ReportResult {QString reportId;Error error;QJsonObject saved;};
 QList<ReportResult> takeReportResults();
private:
 PhaseHandler phaseHandler_;int prompts_=0;EncryptHandler encryptHandler_;DestinationHandler destinationHandler_;
 ReportHandler reportHandler_;QList<ReportResult> reportResults_;
 mutable std::mutex mutex_;
 QList<Pending> queue_;
 CopyHandler copyHandler_;std::optional<Error> copyResult_;
 TextCopyHandler textCopyHandler_;QList<std::pair<QString,Error>> textCopyResults_;
 QString phase_="starting",pendingAppearance_;
 std::atomic_bool cancelled_{false};
};

// recentColors is set whenever the helper reached its checkpoint.
// `check` (#1804) is how a check ended without an edit: clean, upload, cancel or expired.
// `covered` (#1820): with a png, the counts of each kind the check covered automatically (redact kinds); empty after an edit.
// `check` "upload_original" (#2183): the Too large to edit panel's Upload without editing; png holds the staged input
// as it was staged (digest checked), with its width and height.
struct EditorResult {QByteArray png;int width=0,height=0;Error error;std::optional<QStringList> recentColors;QString check;QJsonObject findings;QJsonObject covered;};

// Synchronous supervision of `putgd-ui --edit-image`. Run on a background
// worker. Startup and finalization have deadlines; editing itself does not.
class EditorJob final {
public:
 static constexpr qint64 admissionPixels=24000000;
 static constexpr int maximumQueuedCommands=16;
 // The largest edited PNG the editor hands to the clipboard.
 static constexpr qint64 maximumCopyBytes=128LL*1024*1024;
 // #2134: the largest report JSON a helper may hand over with a false-alarm report.
 static constexpr qint64 maximumReportJsonBytes=9LL*1024*1024;
 // The longest text the editor hands to the clipboard, and how many such copies may wait.
 static constexpr qsizetype maximumTextCopyCharacters=4*1024*1024;
 static constexpr int maximumTextCopies=4;
 EditorJob(QString stagingRoot,QString helperPath={},int startupTimeoutMs=20000,int finalizeTimeoutMs=120000,int commandTimeoutMs=8000);
 // Custom colors the editor offers as quick picks; it reports them back.
 EditorJob& withAnnotationDefaults(QJsonObject defaults){annotationDefaults_=std::move(defaults);return *this;}
 EditorJob& withRecentColors(QStringList colors){recentColors_=std::move(colors);return *this;}
 // An existing image can be edited and saved without a submission output.
 EditorJob& withSubmissionError(Error error){submissionError_=std::move(error);return *this;}
 // Whether the destination gives a link (commandtext::givesLinks): the upload bar says so, not the
 // label. Unset, the editor promises no link.
 EditorJob& withLinks(bool links){links_=links;return *this;}
 // The route as data beside the summary: the destination's name and its sharing mode ("private", another
 // upload mode, or "local"), so the editor never reads them from the summary's words.
 EditorJob& withRoute(QString label,QString sharingMode){routeLabel_=std::move(label);sharingMode_=std::move(sharingMode);return *this;}
 // #2079: the Encrypt toggle beside Upload, {available, on, reason?, shown?} (#2145: shown false hides it); its changes come back through the session's encrypt handler.
 EditorJob& withEncrypt(QJsonObject encrypt){encrypt_=std::move(encrypt);return *this;}
 // What the destination takes and where else the image could go (OperationService::uploadChoices):
 // the editor says before Upload that the PNG won't fit, and its switcher's choice comes back
 // through the session's destination handler. Empty: none.
 EditorJob& withUpload(QJsonObject upload){upload_=std::move(upload);return *this;}
 // "dark" or "light": the helper's scheme, the interface's resolved one.
 EditorJob& withAppearance(QString scheme){appearance_=std::move(scheme);return *this;}
 // The saved text recognition languages (#1428) for Copy text and Quick redact.
 EditorJob& withTextLanguages(QStringList languages){textLanguages_=std::move(languages);return *this;}
 // The selected text recognition engine (#2364): "tesseract" or "paddle" (default) + optional model directory.
 EditorJob& withTextEngine(QString engine,QString modelDirectory={}){textEngine_=std::move(engine);textModelDirectory_=std::move(modelDirectory);return *this;}
 // Unhinged mode (#1937): the editor's text recognition uses every CPU.
 EditorJob& withAllCores(bool allCores){allCores_=allCores;return *this;}
 // #1618: Quick redact's saved words and patterns; each key reaches the editor only when its list is not empty.
 EditorJob& withRedactList(QStringList terms,QStringList patterns){redactTerms_=std::move(terms);redactPatterns_=std::move(patterns);return *this;}
 // #1804: check the image for these Quick redact categories before it uploads.
 // `prompt` shows the prompt to a person; without it the check waits for an
 // agent's decide. `redact` offers Open in editor (#1898; Redact and upload is offered whenever
 // something is found). `file` names the file
 // of a selection ("File 2 of 3: notes.png"). `cover` (#1820), a subset of
 // categories, is covered without asking: with nothing else found the helper
 // hands off the covered PNG, and Upload anyway keeps those covers.
 // redact: Open in editor is offered (one file only). page (#2179): a page's check, "composer" when Cancel returns the
 // draft to the composer, "row" when it stays on the page's History row; empty for every other check.
 struct Check {QStringList categories;bool prompt=true,redact=true;QString file;QStringList cover={};QString page={};};
 EditorJob& withCheck(Check check){check_=std::move(check);return *this;}
 // #2183: a capture over the admission opens the helper's Too large to edit panel instead of failing with
 // input_excessive. Its Upload without editing ends the job with check "upload_original", the staged original
 // in png and its size. Discard is cancelled; Save a copy… stays in the helper.
 // `sensitiveCheck`: Check captures for sensitive text is on, so the panel says this image can't be checked.
 EditorJob& withTooLarge(bool offer,bool sensitiveCheck=false){tooLarge_=offer;tooLargeChecks_=sensitiveCheck;return *this;}
 // #1893: the Settings capture style for the Style tool, and whether the document starts with it
 // on: a new capture while Capture style is on, or a file asked for with captureStyle (Edit again of an -original).
 // `maxPixels`: the largest styled image the configured image limits allow (the editor also keeps to its own admission).
 EditorJob& withStyle(CaptureStyle saved,bool start,qint64 maxPixels=admissionPixels){style_=std::move(saved);styleStart_=start;styleMaxPixels_=maxPixels;return *this;}
 // The longest a check may take to say what it found, from the helper's start.
 static constexpr int checkTimeoutMs=40000;
 // An agent's decision: the helper cancels after 5 minutes; this backstop follows.
 static constexpr int decisionBackstopMs=5*60*1000+30000;
 // Writes `image` to private staging, then releases it before the helper
 // starts. Returns only bytes that pass identity and sanitized-PNG checks.
 EditorResult run(QImage& image,const QString& destination,qint64 outputBytes,const std::shared_ptr<EditorSession>&) const;
 // Stages encoded PNG bytes (a scrolling capture, #1804) without decoding them here.
 EditorResult runEncoded(const QByteArray& png,const QString& destination,qint64 outputBytes,const std::shared_ptr<EditorSession>&) const;
 // Stages a PNG/JPEG file's bytes without decoding them in this process.
 EditorResult runFile(const QString& path,qint64 maximumInputBytes,const QString& destination,qint64 outputBytes,const std::shared_ptr<EditorSession>&) const;
 // Removes abandoned staging left by an earlier resident. Call before editing.
 static void discardStaging(const QString& stagingRoot);
private:
 EditorResult supervise(const std::function<bool(QFile&)>& stage,const QString& destination,qint64 outputBytes,const std::shared_ptr<EditorSession>&) const;
 CaptureStyle style_;bool styleStart_=false;qint64 styleMaxPixels_=admissionPixels;
 QJsonObject annotationDefaults_;
 QString root_,helperPath_,appearance_=QStringLiteral("dark"),textEngine_,textModelDirectory_;QStringList recentColors_,textLanguages_,redactTerms_,redactPatterns_;
 bool allCores_=false;
 Error submissionError_;
 std::optional<bool> links_;QString routeLabel_,sharingMode_;
 QJsonObject encrypt_,upload_;
 std::optional<Check> check_;
 bool tooLarge_=false,tooLargeChecks_=false;
 int startupTimeoutMs_,finalizeTimeoutMs_,commandTimeoutMs_;
};
}
