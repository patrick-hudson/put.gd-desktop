#pragma once
#include <tuple>
#include "core/HistoryStore.h"
#include "core/SourceAdapter.h"
#include "core/EditorJob.h"
#include "RecordingService.h"
#include "ScrollCaptureService.h"
#include "TextService.h"
#include "OcrModelService.h"
#include "core/SettingsService.h"
#include "UploadSlots.h"
#include "FileUploads.h"
#include <QElapsedTimer>
#include <QObject>
#include <QQueue>
#include <QThread>
#include <QSet>
#include <QTimer>
#include <QLockFile>
#include <atomic>
#include <mutex>
#include <future>
#include <optional>
#include "putgd/strings/resident.h"
namespace putgd {
using JsonReply=std::function<void(Error,QJsonObject)>;
class CredentialStore;
class FalseAlarmReports;
class UnavailableSource final:public SourceAdapter {
public:
 quint64 clipboardRevision() const override {return 0;}
 QJsonObject capabilities() const override;
 void acquire(const QString&,const ResourceLimits&,std::function<void(PayloadResult)>) override;
 void cancelAcquisition() override {}
 void copy(const CopyPayload&,std::function<void(Error)>) override;
};
class OperationService final:public QObject {
 Q_OBJECT
public:
 OperationService(QString dataRoot,SettingsService&,ProviderRegistry&,SourceAdapter&,QObject* parent=nullptr);
 ~OperationService() override;
 // `edit` accepts options {source: region|window|desktop|clipboard|file, path}.
 // region, window, monitor, desktop, repeat and edit (of a screen capture) accept {delaySeconds: 0|3|5|10}.
 // Any action takes sensitiveText (#1804): "prompt" shows the sensitive text
 // prompt to a person; "report" (the default for session requests) pauses the
 // operation for operation.decide instead. The tray, hotkeys and the main window send prompt.
 // agent: an agent's request, whose Copy text withholds a code that holds a secret (#1962).
 void invoke(const QString& action,JsonReply,const QJsonObject& options={},bool agent=false);
 // #1804, #1898: settles an operation waiting in sensitive_text_found: redact_upload, edit, upload or cancel.
 // `prompt`, when above 0, must be the number in the operation's sensitive.prompt.
 void decideSensitive(const QString& id,const QString& choice,JsonReply,int prompt=0);
 // #1804: brings a waiting capture's prompt forward (a tray click, a notification's Show). Whether one waits.
 bool raiseSensitivePrompt(const QString& activationToken={});
 bool raiseSensitivePrompt(const QString& id,const QString& activationToken);
 // Whether this capture's prompt is open for a person, waiting for a decision (#1829).
 bool sensitivePromptWaiting(const QString& id) const;
 // The number of the prompt a person is shown now for this capture (a file selection can ask once per
 // file), 0 when its prompt was answered, -1 when no check runs for it: read from the helper's session,
 // phase and number together.
 int sensitivePromptNumber(const QString& id) const;
 // Relays one editor.* command to the open editor for this operation.
 void editorCommand(const QString& id,const QString& command,const QJsonObject& params,JsonReply);
 // #2134: Not sensitive for this capture's check, while its prompt (a panel, or report mode) waits or in the
 // editor it opened: saves a false-alarm report. Replies {saved, name, path, bytes}.
 void reportFalseAlarm(const QString& id,JsonReply);
 // Where reports are saved; unset, Not sensitive answers false_alarm_unavailable.
 void setFalseAlarmReports(FalseAlarmReports* reports) {falseAlarms_=reports;}
 FalseAlarmReports* falseAlarmReports() const {return falseAlarms_;}
 QString editingOperation() const {return editingId_;}
 // Handover busy probes (#2976): every active work path on OperationService.
 bool hasActiveEditor() const {return !editingId_.isEmpty()||bool(editor_);}
 bool hasActiveCaptureOrSelection() const {return !selectingId_.isEmpty()||imageCopy_.has_value();}
 bool hasActiveSensitiveCheck() const {return !checkSessions_.isEmpty()||!checkQueue_.isEmpty();}
 bool hasActiveUploads() const {return !active_.isEmpty()||!queue_.isEmpty()||running_>0||storageRequests_>0;}
 bool hasActiveClipboardWork() const {return shorteningClipboard_||!copies_.isEmpty()||bool(currentCopy_);}
 // Relays one recording.* command to the shared recording service.
 void recordingCommand(const QString& command,const QJsonObject& params,JsonReply);
 // Tests inject a fake backend; production installs the helper supervisor.
 void setRecordingBackend(std::unique_ptr<RecordingBackend> backend) {recording_->setBackend(std::move(backend));}
 // The interface's resolved scheme ("dark" or "light"), passed to each editor
 // helper so Edit image matches the other windows (#198's rule for putgd-record).
 void setEditorAppearance(const QString& scheme) {editorAppearance_=scheme=="light"?QStringLiteral("light"):QStringLiteral("dark");if(editor_)editor_->setAppearance(editorAppearance_);}
 ScrollCaptureService& scroll() {return *scroll_;}
 void scrollCommand(const QString& command,const QJsonObject& params,JsonReply reply) {if(command=="prepare"){emit explicitRequest();if(!scroll_->active())scrollSensitiveMode_=QStringLiteral("report");}scroll_->command(command,params,std::move(reply));}
 void setScrollBackend(std::unique_ptr<ScrollBackend> backend) {scroll_->setBackend(std::move(backend));}
 RecordingService& recording() {return *recording_;}
 // Text recognition (#1428): what the Copy text action, text.recognize and
 // History's Copy text call. Its host journals the operation, removes a completed
 // or cancelled one's row and copies through the explicit-copy path.
 TextService& text() {return *text_;}
 // Tests inject a fake backend; production runs the putgd-ocr helper.
 void setTextBackend(std::unique_ptr<TextBackend> backend) {text_->setBackend(std::move(backend));}
 // PaddleOCR model lifecycle & ORT availability service (#2364).
 void setOcrModelService(OcrModelService* models);
 // text.inspect and text.cancel, answered from the service's live state and terminal record.
 void textCommand(const QString& command,const QJsonObject& params,JsonReply);
 // Recognizes text from a source (decision 8): the Copy text action,
 // text.recognize and History's Copy text. params, already checked for shape:
 // {source: region|window|monitor|desktop|clipboard|file|history, path?,
 //  historyId?, languages?, copy?, keepResult?, delaySeconds?}.
 // Screen sources go through the adapter's prepareAcquisition at the points a
 // capture uses; a region is the adapter's `text` action, which selects as a
 // region does and never changes what Repeat last region remembers.
 // Answers {operationId, state} once the operation is journaled.
 void recognizeText(const QJsonObject& params,JsonReply);
 // Copy image from region (#2178), action.invoke {"action":"copyimage", delaySeconds?}:
 // a region selected as for Capture region (the adapter's `copyimage` action, which
 // never changes what Repeat last region remembers), its pixels re-encoded as a PNG
 // with no metadata, and one explicit copy. Nothing is saved, uploaded, journaled or
 // listed in History, and no sensitive text check runs, because nothing is shared.
 // Answers {operationId, state: "accepted"}; operation.inspect and operation.cancel
 // follow it from memory (the last 32 are kept, nothing on disk).
 void copyRegionImage(const QJsonObject& options,JsonReply);
 // The live or terminal record of a Copy image operation; false when the ID is not one.
 bool inspectImageCopy(const QString& id,QJsonObject& record) const;
 // The internal action of a diagnostics package upload (#123), outside the
 // sharing actions: recorded in history and deletable like any upload.
 static constexpr const char* diagnosticsAction="diagnostics";
 static constexpr int diagnosticsShareDays=7;
 // Uploads one finished diagnostics package to a destination through the
 // normal pipeline as putgd-diagnostics-<uuid>.zip: no naming template, no
 // local archive copy, never an overwrite, a link requested (expiring after
 // diagnosticsShareDays where the provider makes share links). `accepted`
 // answers when the operation is durable; `finished` gets its terminal state.
 void uploadDiagnostics(const QString& path,const QString& profileId,JsonReply accepted,std::function<void(const Operation&)> finished);
 // Files and folders chosen with "Upload with put.gd" in a file manager (#1105),
 // outside the sharing actions like a diagnostics upload: the installation is
 // checked first, then every path, folders are expanded, and the destination is
 // resolved once and stored with the operation. Never a local-only save. Links
 // are copied as for a capture. Answers with the operation ID once it is durable.
 static constexpr const char* fileManagerAction="files";
 // encrypt (#2079): {enabled, passphrase?} overrides the destination's Encrypted links setting; absent keeps it.
 void uploadFiles(const QStringList& paths,const QString& profileId,const QString& installation,JsonReply,const QString& sensitiveMode=QStringLiteral("report"),const QJsonObject& encrypt={});
 // Refuses upload.files with a retryable error (initializing) while it answers one,
 // e.g. while the startup read of saved credentials is still running.
 void setUploadGate(std::function<Error()> gate) {uploadGate_=std::move(gate);}
 // Share as one page (#2179): a page is an operation of this action with exactly one item (OperationItem::page).
 static constexpr const char* pageAction="page";
 static constexpr const char* pageMime="application/vnd.putgd.page";
 // #2179: what a covered page item records in place of its SHA-256 while its covered copy isn't kept (yet, or at all).
 static constexpr const char* coveredCopyLost="covered-copy-lost";
 // The manifest's exact bytes (compact, keys in the format's order) and the bundle's size for it.
 static QByteArray pageManifestBytes(const QJsonObject& manifest);
 static qint64 pageBundleBytes(const QJsonObject& manifest);
 // The format's manifest rules (page_damaged with details.rule when one breaks).
 static Error checkPageManifest(const QJsonObject& manifest);
 // One item's bytes as admission resolved them: the retained artifact, a local copy of equal size, or a page's
 // covered copy. The page job checks size and SHA-256 again while it reads.
 // offset >= 0: the bytes are a slice of another page's retained bundle or kept copy at `path`; sharePage copies them into the new
 // page's own folder (and checks their SHA-256) before anything else uses them.
 struct PageSource {QString historyId,operationId,path,sha256,name,type,caption,pageSource,coveredPath;qint64 bytes=0,offset=-1;bool video=false,covered=false,copy=false;};
 // What PageService admitted: the sources in order, the manifest, the destination and encryption, and the
 // draft it came from (empty for page.share with items). `composer`: the draft returns to the composer if the
 // sensitive text check is cancelled or fails.
 struct PageAdmission {QList<PageSource> sources;QJsonObject manifest,draft,encrypt;QString title,profileId,sensitiveMode,passphrase;qint64 contentBytes=0;bool composer=false;QStringList pins;
  // Image-only council 2026-12-08: the destination the album was meant for, when it went to that one's Other uploads.
  QString routedFrom;};
 // Where an album meant for `requested` (empty: the capture default) goes: a destination that takes only some types and
 // can't show albums sends it to its linked destination when that one can (`from` is then set); with none that can,
 // `refusal` is the rule refusal ("Imgur can't show albums." with R).
 QString albumProfile(const QString& requested,QString& from,Error& refusal) const;
 // Creates the page's operation and starts it (sensitive text check, then the build in run()). The pins in the
 // admission pass to the operation and are released when its job ends. Answers {operationId} once it is durable.
 void sharePage(PageAdmission,JsonReply);
 // Whether Cancel or a failed check returns a composer page's draft (PageService answers): true when it did.
 void setPageDraftReturn(std::function<bool(const QJsonObject& draft)> hook,std::function<bool()> draftEmpty) {pageDraftReturn_=std::move(hook);pageDraftEmpty_=std::move(draftEmpty);}
 // Counted pins (#2179): artifact cleanup skips these operations' folders, next to the active ones. A pin is
 // not a hold: Retry, Delete and Forget key on a pinned operation go on working. Session thread only.
 void pinSources(const QStringList& operationIds);
 void unpinSources(const QStringList& operationIds);
 QStringList pinnedSources() const {std::lock_guard lock(pinsMutex_);return pins_.keys();}
 // A draft is being saved and its pins looked up (#2179 Sol P6): from before its write until its pins are taken,
 // cleanup removes no operation folder at all, since it can't yet know which ones the draft will hold.
 void beginPinning() {std::lock_guard lock(pinsMutex_);++pinsPending_;}
 void endPinning() {std::lock_guard lock(pinsMutex_);if(pinsPending_>0)--pinsPending_;}
 // Whether cleanup must leave this operation's folder: it is pinned, or a draft's pins are still being taken.
 bool cleanupMustKeep(const QString& operationId) const {std::lock_guard lock(pinsMutex_);return pinsPending_>0||pins_.contains(operationId);}
 QStringList activeOperationIds() const {return active_.keys();}
 // A manual Clear temporary files is running: a page's Share is refused with cleanup_busy.
 bool manualCleanupRunning() const {return cleanupInProgress_&&!automaticCleanup_;}
 // An automatic cleanup pass is stopped, and `next` runs when it has ended (at once when none runs).
 void afterAutomaticCleanup(std::function<void()> next);
 // The destination answer of page.draft get: every saved destination with what a page there needs, and its
 // fingerprint: a hash of where it uploads (its connection, as destinationcheck::fingerprint has it, and Encrypted links). The window sends back the
 // one it showed with Share, and admission refuses a destination changed since (#2179).
 QJsonArray pageDestinations() const;
 // The destination a new album goes to: the capture default, or its "Other uploads go to" destination
 // when the default can't show albums and that one can (empty when there is no default).
 QString defaultProfileId() const;
 // Tests: the page limit (64 MiB of content).
 void setPageLimitForTesting(qint64 bytes) {pageLimit_=bytes;}
 qint64 pageLimit() const {return pageLimit_;}
 // Install the resident key cache before accepting uploads. Workers never prompt.
 void deleteShortLink(const QString& historyId,JsonReply);
 void setShortenerCredentials(const CredentialStore* store){shortenerCredentials_=store;}
 // Encrypted links (#2079): the destination's Test check ({state, reason}, DestinationStatus) and
 // its Encrypted links passphrase from the credential cache (empty when not loaded). Both may be
 // called from upload workers. Unset: no destination counts as checked.
 // Both get the destination's profile as the upload accepted it (op.settings), never today's.
 void setEncryptHooks(std::function<QJsonObject(const QString& profileId,const QJsonObject& profile)> check,std::function<QString(const QString& profileId,const QJsonObject& profile)> passphrase)
  {std::lock_guard lock(encryptHooksMutex_);encryptCheck_=std::move(check);encryptPassphrase_=std::move(passphrase);}
 // #2079: the Encrypt toggle beside Upload in the editor and recording review, and agents:
 // sets this waiting operation's own Encrypt choice until its upload starts encrypting.
 void setEncrypt(const QString& id,bool enabled,JsonReply reply);
 // The choice itself, from the editor's toggle or setEncrypt.
 void recordEncrypt(const QString& id,bool enabled);
 // The shared destination check (Catbox, Litterbox and any destination with file rules): why this
 // operation's upload can't go to `profileId` (empty: its own destination) with these files, saying
 // which saved destinations would take them (details.alternatives); no error when it can. The
 // alternatives always come from op.settings, the ones the review or editor offered; the Settings
 // argument is kept for callers and no longer read.
 // `upTo`: the sizes are only upper bounds (a folder before it is zipped; FileUploads::fileProblem).
 Error uploadRefusal(const Operation&,const Settings& current,const QString& profileId,const QList<FileUploads::File>& files,bool encrypt,bool upTo=false) const;
 // Applies the editor's Upload to choice (destinationChoices_) to an edit being handed off; true when the
 // choice could no longer be used and the edit is only kept on this computer (History says why).
 bool applyEditorDestination(Operation&);
 // #2406: why a Retry can't send this operation's files to its destination (ProviderCapabilities::fileProblem,
 // as the first attempt was checked): every file still to send, encrypted ones by what encrypting wrote or
 // will write, with the saved destinations that would take them. Error{}: Retry may start.
 Error retryRefusal(const Operation&) const;
 // Moves an operation that hasn't been admitted yet (a recording in review, an edit not yet
 // queued) to the saved destination `profileId`: its destination, its route in its own settings
 // and so its History record. Refused, with the operation unchanged, when that destination isn't
 // saved, can't take this upload (sharing, encryption, settings) or can't be bound.
 Error rebindDestination(Operation&,const QString& profileId);
 // Points an accepted operation at another saved destination, as its own settings describe it,
 // without touching the session's state (any thread): rebindDestination's checks and route rewrite.
 Error moveDestination(Operation&,const QString& profileId,bool encrypt) const;
 // The destination an encrypted upload routed to `profileId` goes to: that one when its provider can
 // encrypt, else its "Other uploads go to" destination when that one can, else empty.
 QString encryptingProfile(const Settings&,const QString& profileId) const;
 // #2431: where a private upload routed to `profileId` goes. A destination that takes only some types and can't upload
 // privately sends it to its linked destination when that one can; with none that can, `refusal` is the rule refusal
 // (no "Choose what happens") and `profileId` comes back. Every other destination: `profileId`, no refusal.
 QString privateProfile(const Settings&,const QString& profileId,const QString& publicationMode,Error& refusal) const;
 // "Imgur can't make encrypted links." / "Neither Imgur nor Files can make encrypted links." with R, when an encrypted
 // upload routed to `profileId`, a destination that takes only some types, has nowhere to go; Error{} otherwise.
 Error imageHostEncryptRefusal(const QString& profileId) const;
 // An encrypted upload `from` requires a passphrase for, going to `to` that would encrypt it with a key only: refused
 // (encrypt_passphrase_required), unless the request brings its own passphrase.
 Error passphraseCarried(const Settings&,const QString& from,const QString& to,bool requestPassphrase) const;
 // The recording review's upload check (RecordingService::Host::uploadCheck): the destination's own rules, Other uploads'
 // reasons, and the passphrase rule an encrypted clip carries when it follows the link.
 Error recordingUploadCheck(const Operation&,const QString& profileId,const QString& name,qint64 bytes,bool encrypt) const;
 static QString privateBecause() { return strings::resident::operation_service::because_no_private_uploads(); }
 // Image-only council 2026-12-08: the operation now goes to its own destination because `from` refused it; History's
 // note ("Destination changed to Files because Imgur …") and request.routedFrom/because for the notice.
 // `reason` is the stable key the notice decides by (type, encryptedLinks, albums, private); `because` is only words.
 static void routed(Operation&,const Settings&,const QString& from,const QString& because,const QString& reason=QStringLiteral("type"));
 // A rule refusal of a file manager's request (it names its installation): the resident says it (ruleRefused), and
 // the menu entry's client posts nothing of its own (build note 3).
 void announceRefusal(const QString& installation,const Error&);
 // #2430: a file selection refused before anything was sent leaves a "Didn't start" row in History, as a refused
 // clipboard request does. `count` is how many paths it named. Recorded quietly: the refusal's notice is said elsewhere.
 // `recorded` gets the row's operation id once it is saved (empty when it couldn't be), which the refusal names.
 void recordRefusal(const Settings&,const QString& revision,const FileUploads::Route&,const Destination&,const Error&,int count,std::function<void(const QString&)> recorded);
 // What the recording review and the editor say before Upload: {profileId, label, fileRules,
 // alternatives: [{profileId, label, fileRules, summary, sharingMode, links, encrypt}], otherUploads?}, the
 // operation's destination's file rules and the other saved destinations it could go to instead,
 // and the one a file it refuses for its type goes to without a choice; empty where it doesn't upload.
 QJsonObject uploadChoices(const Operation&) const;
 // The editor's destination switcher: the saved destination this edit uploads to once submitted
 // (empty: the operation's own). Recorded only while the editor is open; applied at submission.
 void recordDestination(const QString& id,const QString& profileId);
 // What an upload of this operation would do about encrypting: {on, setting, available,
 // reason?, passphrase, checkRequired?}. `on` is the operation's own choice, else the destination's.
 // checkRequired (#2118) is true when only the destination's encrypted-page check stands in the way.
 QJsonObject encryptOptions(const Operation&) const;
 // #2145: the editor's and recording review's Encrypt toggle as it opens: {available, on, reason?,
 // shown?}, or empty where the operation doesn't upload (no toggle). shown is false where the
 // destination's type or settings can't make encrypted links at all (Proton Drive, Nextcloud, SFTP
 // without a Link address) and the choice is off: the toggle isn't shown, and the reason answers an
 // agent asking for On. A choice that is on there keeps the toggle, so Off stays reachable.
 QJsonObject encryptToggle(const Operation&) const;
 // Whether an upload of this action, as Settings routes it now, could be encrypted (the tray's row).
 bool encryptAvailableFor(const QString& action) const;
 // The same as encryptOptions, with the route's profileId. For an action that doesn't upload (a
 // local route, or no destination) it is only {available: false}: no profileId, no checkRequired.
 QJsonObject encryptStateFor(const QString& action) const;
 // #2118: an upload request that asks to encrypt (putgd-cli upload --encrypt, MCP encrypt true) on a
 // destination whose encrypted-page check hasn't passed is refused before anything is captured or
 // sent, saying why and what to do; empty otherwise. action is an action name, or the file
 // manager's for upload.files with its profileId and installation; another installation's request
 // gets installation_mismatch first, as uploadFiles answers it. #2136: upload.files is also refused
 // up front where its destination can't encrypt at all (encrypt_unavailable, encrypt_needs_link).
 Error encryptRefusal(const QString& action,const QString& profileId={},const QString& installation={}) const;
 // #2136: whether file managers show "Upload encrypted with put.gd". {shown, reason?, message?,
 // provider?, profileId?} for the destination Upload with put.gd goes to (FileUploads::resolve).
 // It hides only where encrypting can't work whatever is tested: no destination at all
 // (reason no_destination), or one whose type or settings can't serve an encrypted page
 // (encrypt_unavailable: Proton Drive, Nextcloud, SFTP without a Link address). An untested
 // destination, private sharing and several destinations without a capture default show it, and
 // choosing it says what to change.
 QJsonObject encryptedEntryState() const;
 // The types "Upload with put.gd" takes from a file manager when its destination takes only some
 // and links no other for the rest ("Other uploads go to"); empty when it takes any file.
 QStringList fileManagerTypes() const;
 // Council 2026-12-02: the view Upload files… (encrypt: Upload encrypted files…) opens from the bar, the tray and
 // ui.show, decided before any picker opens so a choice of files is never wasted: "uploadFiles" or
 // "uploadFiles:encrypted" for the picker; "encryptedLinks:<profileId>" with the encrypt_check_required refusal when
 // the destination's check must pass first (#2118/#2119, as the file manager's entry); else the refusal alone (no
 // destination for the file manager's route, or one that can't encrypt).
 QString uploadFilesView(bool encrypt,Error& refusal);
 // #2079/#2118: Capture region (encrypted), in the tray and Capture region's ▾: {shown, checkRequired, profileId}.
 // It shows where the region route can encrypt, or encrypts by default and its check needs Test upload and link;
 // with checkRequired, choosing it opens that destination's Encrypted links card instead of capturing.
 QJsonObject encryptedRegionEntry() const;
 // Make an album and Album from images…: available while one destination can show a put.gd page
 // (its provider's pageUnavailable is empty), else why not. {available, reason?, reasonCode?}
 QJsonObject albumEntry() const;
 // Every hotkey command's availability as its destination allows it, for the tray, Settings → Hotkeys,
 // the CLI and MCP: {action: {available, profileId?, acceptedTypes?, otherUploads?, reason?, reasonCode?}}.
 // A command that still works for some content (Upload clipboard on an image host: images go, text
 // doesn't) stays available, with a reason that says what can't go and where to fix it.
 QJsonObject routes() const;
 // #2145: why this destination can never make encrypted links (its provider's encryptUnavailable),
 // empty where it can. ui.encryptedLinks show refuses with it while the mode is off, as Settings
 // shows no card there.
 QString encryptUnavailableFor(const QString& profileId) const;
 // #2119: a person's menu entry was refused by encryptRefusal; emits encryptCheckRequired.
 void announceEncryptCheckRequired(const QString& profileId) {if(!profileId.isEmpty())emit encryptCheckRequired(profileId);}
 // Tests may point encrypting at another putgd-cli.
 void setEncryptHelperForTesting(const QString& path) {encryptHelper_=path;}
 // Tests may lower the encrypting size limits (64 MiB for one page, 2 GiB in all).
 void setEncryptLimitsForTesting(qint64 inlineBytes,qint64 totalBytes) {encryptInlineLimit_=inlineBytes;encryptTotalLimit_=totalBytes;}
 // This resident's installation class ("system" or "appimage"); tests may set it.
 void setInstallation(QString installation) {installation_=std::move(installation);}
 QString installation() const {return installation_;}
 void inspect(const QString& id,JsonReply);
 // The operation has finished but still holds its slot; a Retry now is answered operation_settling (#1578).
 bool operationSettling(const QString& id) const {return settling(id);}
 // Whether this operation still holds its slot (call on the resident's thread).
 bool operationActive(const QString& id) const {return active_.contains(id);}
 // #2079: keeps Retry off an operation while History rewrites its record (Forget key).
 // False when it is running or already held. Call both on the resident's thread.
 bool holdOperation(const QString& id) {if(active_.contains(id)||held_.contains(id))return false;held_.insert(id);return true;}
 void releaseOperation(const QString& id) {held_.remove(id);}
 void recent(JsonReply);
 // Session-thread snapshot of bounded live observations; no SQL or provider IO.
 QJsonArray activeObservations() const;
 // Tests make reading a just-saved final row back fail, which must not mark the operation (#1579).
 void setFinalReadbackFailureForTesting(bool fail) {failFinalReadbackForTesting_=fail;}
 bool storageActive() const {return storageRequests_>0;}
 Settings settingsSnapshot() const {return settings_.snapshot();}
 // The tray needs only the desktop report, without querying storage providers.
 QJsonObject shortcutStatus() const {return source_.capabilities()["shortcuts"].toObject();}
 QJsonObject desktopSetup() const {return source_.desktopSetup();}
 void recheckDesktopSetup(std::function<void(QJsonObject)> reply) {source_.recheckDesktopSetup(std::move(reply));}
 QString settingsRevision() const {return settings_.revision();}
 // The tray's capture delay choice (#1363): saves preferences.captureDelaySeconds.
 void setCaptureDelayPreference(int seconds);
 // #3331: a live region chosen from the tray menu may open its selector at once where the desktop's adapter can
 // hold back the picture. True: it holds from now until releaseMenuCapture(), which the caller owes it.
 bool holdMenuCapture(const QString& action);
 void releaseMenuCapture(){source_.releasePixels();}
 // #3763: fallback gate that closes put.gd's own recent routine notification banners before
 // reading screen pixels when the desktop adapter does not hide them in-compositor.
 using BannerGate = std::function<bool(const QString& source, std::function<void()> ready)>;
 void setBannerGate(BannerGate gate) {bannerGate_=std::move(gate);}
 bool sourceHidesOwnBanners() const {return source_.hidesOwnBanners();}
 bool windowCaptureOverlapsScreen() const {return source_.windowCaptureOverlapsScreen();}
 // With an item ID, cancels only that file's upload; the batch's other files continue.
 void cancel(const QString& id,JsonReply,const QString& itemId={});
 // sharingOnly (#1496): finish the operation's wanted share links and nothing else.
 // Refused with retry_would_upload while any file still needs its upload; skips
 // local saves, which keep their own Retry local save.
 void retry(const QString& id,JsonReply,bool sharingOnly=false);
 void retryLocalSave(const QString& id,JsonReply);
 void copyResult(const QString& id,JsonReply);
 void copyHistoryImage(const QString& id,JsonReply);
 void copyHistoryUrl(const QString& url,JsonReply,quint64 ticket=0);
 // History's QR code image (#1428): an explicit copy of a PNG the caller made,
 // superseded like copyHistoryUrl when a newer explicit copy took the ticket.
 quint64 clipboardRevision() const {return source_.clipboardRevision();}
 void copyHistoryQr(QByteArray png,JsonReply,quint64 ticket,quint64 revision);
 // A history item's missing preview (#190): an image's or a video's that was
 // never made, failed or was removed by cleanup, made from the retained
 // artifact or a verified local copy through the one-at-a-time poster queue.
 // Answers with the preview path, or why there is none.
 // retry: an explicit Retry preview forgets an earlier failure for this item.
 void makePreview(const QString& historyId,JsonReply,bool retry=false);
 quint64 invalidateCopyEligibility();
 void cleanup(JsonReply);
 // Applies retention.failedArtifactDays without the user (#202): a minute after
 // journal recovery and then hourly. A pass removes at most `batch` expired
 // operations' artifacts (aborting their retained uploads, #146), and follows up a
 // minute later when more remain. A Retry or a manual cleanup that arrives stops the
 // pass at the next operation and runs once it ends; shutdown stops it too.
 void cleanupExpired();
 struct CleanupSchedule {int startupDelayMs=60*1000,intervalMs=60*60*1000,followUpMs=60*1000,batch=50;};
 // Tests substitute the schedule (before ready) and the clock retention compares against.
 void setCleanupScheduleForTesting(CleanupSchedule schedule) {cleanupSchedule_=schedule;cleanupTimer_.setInterval(schedule.intervalMs);}
 void setClockForTesting(std::function<QDateTime()> clock) {clock_=std::move(clock);}
 // Tests: runs on the cleanup worker as a pass reaches each operation folder, before it decides to remove it.
 void setCleanupVisitForTesting(std::function<void(const QString& operationId)> visit) {cleanupVisitForTesting_=std::move(visit);}
 // Tests: adopting a page's covered copies fails right after their items are journaled as covered.
 void setAdoptFailureForTesting(bool fail) {adoptFailureForTesting_=fail;}
 // Tests: saving a covered copy the check made (its staging write) fails.
 void setStageFailureForTesting(bool fail) {stageFailureForTesting_=fail;}
 void shutdown();
 QJsonObject capabilities() const;
 // Shared text capability builder (Sol S6) allowing text.status to inject an
 // async/verified PaddleOCR status without contradicting sources or errors.
 QJsonObject textCapabilities(const QJsonObject& paddleOverride={}) const;
 QJsonObject diagnostics() const;
 // The active configuration/data roots and any retained earlier layout (#56).
 void setLocations(QJsonObject locations) {locations_=std::move(locations);}
 QString databasePath() const {return root_+"/history.sqlite";}
 // Free space, system reserve and in-flight imports on the upload store's filesystem.
 QJsonObject artifactDisk() const {return ArtifactStore::diskBudget(root_+"/artifacts").toJson();}
 ProviderRegistry& providers() {return providers_;}
 // Shared services run SQL, encoding, and file/network work on workers. Each
 // finished worker arms the idle heap reclamation once the resident is ready.
 // Shutdown suppresses replies and discards new work once the final drain begins.
 void background(std::function<QJsonObject(Error&)>,JsonReply);
 // A timed mutex, so a deletion can stop waiting for it when put.gd quits (#1602).
 std::shared_ptr<std::timed_mutex> objectLock(const Destination&,const QJsonObject&,const QString& candidate);
 // A provider that takes one request at a time for a destination (its credential
 // reference) is leased to one operation's provider work at a time.
 std::shared_ptr<DestinationLease> destinationLease(const Destination&);
 bool ready() const {return ready_;}
 // S3 and B2 destination tests may start: this resident holds the journal lock and has scrubbed
 // earlier tests' journals (#1680). Unlike ready(), it doesn't wait for History recovery.
 bool destinationTestsReady() const {return destinationTestsReady_.load();}
 // Why the journal is not ready: the error that stopped its recovery (kept while the recovery is retried), or "initializing" while the
 // first attempt is still running. Every reply to a call that needs the journal carries this, never a bare wait message (#1576).
 Error notReadyError() const {return ready_?Error{}:startupError_?startupError_:Error{"initializing",putgd::strings::resident::operation_service::wait_resident_journal_recovery(),{}};}
 // Tests shorten the pause before a failed recovery is retried.
 void setRecoveryRetryForTesting(int ms) {recoveryRetryMs_=ms;}
 // Ask the idle gate to return freed heap once current work drains (#1149): a
 // closed interface leaves its buffers free but resident. background() arms it itself.
 void requestHeapReclamation();
 // Release the clean library pages a periodic probe mapped again (#1187), after
 // the usual quiet. Unlike an interaction, it never postpones a release already due.
 void requestImagePageRelease();
signals:
 // A destination that put.gd can't reach on this computer handed the upload to the person (Imgur with no supported
 // browser installed): the image is on the clipboard, and this page should open in their default browser.
 void browserHandoff(const QUrl& page,bool copied);
 void initialized();
 void changed(const QString& id);
 // One notification for a live observation batch, independent of durable results.
 void observationsChanged();
 void storageActivityChanged();
 // #1804: a capture's sensitive text prompt is open for a person; the tray offers it, or a notification does.
 void sensitivePromptShown(const QString& id);
 // The accepted configuration changed (Settings, the tray, a patch): what a menu
 // shows from it is stale until it is read again.
 void settingsAccepted();
 // An attempt failed outside normal terminal-result delivery (e.g. local retry).
 // Deliver its durable snapshot with the signal: inspecting it asynchronously
 // can report an already acknowledged failure after a subsequent retry.
 void operationError(const QString& operationId,const QJsonObject& operation);
 // A terminal/copy result is durably observable; progress never emits this.
 void resultReady(const QString& id);
 // The committed snapshot (publicJson) with each resultReady, and after Retry local save,
 // so a reader never has to look the operation up again after a newer attempt began (#1753).
 void outcome(const QJsonObject& operation);
 // An explicit copy of a finished operation's result (Copy result, operation.copy): only the copy
 // changed, so the error log looks only at it. copy carries the copy's own error.
 void copyFinished(const QJsonObject& operation,const QJsonObject& copy);
 void sharingStopped(const QJsonObject& document,const putgd::Error& error);
 // An automatic cleanup kept uploads the destination refused to abort that the user
 // has not heard of yet (#226): {count, bytes, buckets, labels, providers, error, hint, message}.
 void incompleteUploadsKept(const QJsonObject& notice);
 // History could not save an operation's result (#1579); sent once per resident session.
 void historyResultsUnsaved();
 void shortenedLinkSaved();
 // A text recognition ended (#1428). record is its terminal record, which holds
 // nothing recognized; notification is the Copy text message for an operation
 // that asked for a copy (after the clipboard's acknowledgement), else empty.
 void textFinished(const QString& operationId,const QJsonObject& record,const QString& notification);
 // A Copy image operation ended (#2178). record is its terminal record: state,
 // copyStatus, the image's size, and error when it failed. Never the pixels.
 void imageCopyFinished(const QString& operationId,const QJsonObject& record);
 // upload.files found no destination to upload to (#1105): Settings should open.
 void destinationRequired();
 // A destination rule refused a request before any operation existed (announceRefusal).
 void ruleRefused(const putgd::Error&);
 // #2119: an encrypted upload.files from a menu entry (it names its installation) was refused because
 // this destination hasn't passed Test upload and link: its Encrypted links card should open.
 void encryptCheckRequired(const QString& profileId);
 // An upload operation's provider work starts, and the operation ends (#1692): the record of
 // its destination's last check follows what the upload found. Both are sent on this thread.
 void uploadStarting(const putgd::Operation& operation);
 void uploadSettled(const putgd::Operation& operation);
 // Someone asked for a capture, the editor or a recording (tray, shortcut, CLI or
 // MCP): an explicit request that shows a put.gd window, so the no-tray startup
 // recovery must not open Settings over it (#1252).
 void explicitRequest();
private:
 // Scoped provider calls count requests, independently of queue/encoding/journal work.
 class StorageActivity {
 public:
  explicit StorageActivity(OperationService& owner,bool active=true):owner_(owner) {set(active);}
  ~StorageActivity() {set(false);}
  void set(bool active) {if(active!=active_){active_=active;owner_.storageActivityDelta(active?1:-1);}}
 private:
  OperationService& owner_;bool active_=false;
 };
 void storageActivityDelta(int);
 template<class T,class Start> T storageRequest(Start);
 // Aborts the remote uploads failed items' journals still hold once their artifacts
 // retire (#146); counts them in `outcome` and records refusals on the items.
 void abandonUploads(HistoryStore&,Operation&,QJsonObject& outcome);
 // One cleanup pass, run on a worker. A manual pass also retires finished uploads
 // and clears the preview cache; an automatic one applies only the retention age.
 struct CleanupPass {bool automatic=false;int failedArtifactDays=0,batch=0;QDateTime now;QStringList activeIds;std::shared_ptr<std::atomic_bool> stop;};
 QJsonObject cleanArtifacts(const CleanupPass&,Error&);
 void startCleanup(bool automatic,JsonReply);
 void finishCleanup(const QJsonObject& outcome);
 // Words the pass's newly kept uploads for the user, the log and diagnostics (#226).
 void announceIncompleteUploads(QJsonObject& outcome,bool automatic);
 QJsonObject lastIncompleteNotice_;
 QTimer cleanupTimer_;
 std::function<QDateTime()> clock_=[]{return QDateTime::currentDateTimeUtc();};
 bool automaticCleanup_=false;CleanupSchedule cleanupSchedule_;
 std::shared_ptr<std::atomic_bool> cleanupStop_;
 // Retry and manual cleanup requests that arrived during an automatic pass.
 QList<std::function<void()>> afterCleanup_;
 QJsonObject lastCleanup_;
 // localOnly (#1804): a capture whose sensitive text check was cancelled keeps only its local copy.
 struct Job {Operation op;ClipboardPayload payload;bool acquire=false;std::shared_ptr<std::atomic_bool> cancelled;std::shared_ptr<qint64> payloadLease;QStringList origins={};bool sharingOnly=false;bool localOnly=false;
  // #1804: each checked file's identity (device, inode, size, mtime in ns) when it was checked; the upload refuses one that changed.
  QHash<QString,QString> checkedFiles={};
  // #1820: a covered upload. `original` is the capture before covering, saved locally with Keep a local copy on;
  // replacedFiles maps a selected file's place in the selection (as a number) to its covered PNG staged under
  // covered/ (#1898: a file chosen twice may be covered at one place only); covered sums the kinds covered.
  // originalIdentities: by the same place, the file's identity when checked. originalFiles: a covered selected
  // file's item index, its path and its identity when checked.
  // originalPath: a covered capture's original, written as a private PNG at once so no raster waits in memory;
  // empty when none was kept, "-" when writing it failed.
  QString originalPath={};QHash<QString,QString> replacedFiles={};QJsonObject covered={};
  // #2179 Sol CR-04: places of a page the check covered whose covered copy couldn't be saved. Recorded apart from the
  // staging write, so the item is journaled as covered with no copy, never left as its original.
  QSet<QString> coverLost={};
  QHash<QString,QString> originalIdentities={};QList<std::tuple<int,QString,QString>> originalFiles={};
  // #1893: the PNG came from an editor (Redact and upload), which drew its own style or none.
  bool fromEditor=false;
  // #1893: originalPath holds the capture before its style, not before covering.
  bool styleOriginal=false;
  // #1893: the capture before its style, stored instead when the store refuses the styled PNG for size or space.
  QByteArray unstyled={};
  // #1893: the style applied to the payload ({applied, pictureMissing?}), recorded once it is stored.
  QJsonObject style={};
  // #2079: a passphrase this upload's request carried (putgd-cli upload --passphrase-file); memory only.
  QString encryptPassphrase={};
  // #2179: a page's check: each item's label ("Item 2 of 5: name") by its place, and the prompt's page mode.
  QStringList pageLabels={};QString pageMode={};};
 // #1893: whether a job's capture goes on its capture style, and doing it (on the worker).
 static bool needsStyle(const Job&);
 // #1893: edits of a new capture (region, window, desktop, scrolling): their editor starts styled.
 QSet<QString> styledEdits_;
 void styleCapture(Job&,Operation&);
 // #1820: saves a covered upload's original to the archive beside the covered copy; never uploaded.
 void keepOriginals(Job&,Operation&);
 // #1820: operations with a check that couldn't finish: their notification never says what was covered.
 QSet<QString> unfinishedChecks_;
 static void discardCovered(const QHash<QString,QString>& replaced);
 // #1804: an upload whose capture is checked for sensitive text first, one check at a time.
 void admitUpload(Job);
 bool needsSensitiveCheck(const Job&) const;
 void pumpChecks();
 void runCheck(Job);
 void checkPhase(const QString& id,const QString& phase,const QJsonObject& findings);
 void checkFinished(const QString& id,std::shared_ptr<Job>,std::shared_ptr<EditorResult>,qint64 elapsedMs);
 QQueue<Job> checkQueue_;QString checkingId_;bool checkWaitingForProbe_=false;
 QHash<QString,std::shared_ptr<EditorSession>> checkSessions_;
 QHash<QString,Operation> checkOperations_;
 QHash<QString,std::shared_ptr<Job>> checkJobs_;
 QHash<QString,QString> sensitiveModes_;
 QString scrollSensitiveMode_=QStringLiteral("report");
 void observe(const QJsonObject&);
 QJsonObject currentObservation(QJsonObject) const;
 void clearObservation(const QString&);
 void enqueue(Job);
 void pump();
 bool heapReclamationIdle() const;
 void scheduleHeapReclamation();
 Operation run(Job,bool* persistedFinal=nullptr);
 void finish(Operation,JsonReply={},bool alreadySaved=false);
 void handOff(const Operation&);
 // #112: video poster frames, made one item at a time after its operation
 // ends, so a slow or failing decode never delays its upload, link or copied
 // result. #190: a preview History asks for on selection goes ahead of those
 // and answers when it is made.
 struct PosterTask {QString operationId,itemId;bool onDemand=false,allCores=false,highResolution=false,keep=true;qint64 budget=0,maximumPixels=0;QElapsedTimer waiting;QList<JsonReply> replies;};
 void queuePosters(const Operation&);
 void pumpPosters();
 void settlePreview(const PosterTask&,Error,QJsonObject);
 QList<PosterTask> posterQueue_;bool posterRunning_=false;
 // Items whose preview could not be made in this run: selecting one again
 // answers at once instead of decoding the same file again.
 QHash<QString,Error> previewFailures_;
 std::shared_ptr<std::atomic_bool> shutdownCancel_=std::make_shared<std::atomic_bool>(false);
 void releaseActive(const QString&);
 // Operations whose result History could not save (#1579). Their rows stay as last saved until a restart's
 // recovery fixes them; Retry refuses them until then. One notification per session says so.
 QSet<QString> unsavedHistory_;
 bool unsavedHistoryNotified_=false,failFinalReadbackForTesting_=false;
 void rememberUnsavedHistory(const QString& id);
 // A finished operation keeps its slot until its link copy and source cleanup are done, while its outcome is already
 // visible. A Retry then is answered operation_settling, which is worth repeating in a moment (#1578).
 QSet<QString> finishing_;
 bool settling(const QString& id) const;
 void settled(const QString& id);
 void performCopy(Operation,bool explicitCopy,JsonReply,quint64 ticket=0);
 // Which guard refused a copy, for the putgd.clipboard log record (#473): the
 // clipboard revision moved, the epoch/invocation moved (`epochGuard` names
 // what that means at the call site), the operation was cancelled or the
 // resident is stopping. Empty while the copy is still eligible.
 static QJsonObject copyGuard(bool stopping,bool cancelled,const char* epochGuard,quint64 epoch,quint64 currentEpoch,quint64 revision,quint64 currentRevision);
 // A copy_suppressed answer from the native clipboard itself (ownership moved
 // before the result was acknowledged); its message never carries the payload.
 static QJsonObject nativeCopyGuard(const Error&);
 void deliverCopy(const CopyPayload&,std::function<void(Error)>,std::function<bool()> eligible={},bool upload=false);
 struct CopyPreparationState {quint64 revision=0;std::shared_ptr<std::atomic_bool> cancelled=std::make_shared<std::atomic_bool>(false);};
 using CopyPreparation=std::function<void(std::function<void(Error)>)>;
 void queueCopy(std::function<CopyPayload()>,std::function<void(Error)>,std::function<bool()>,bool,CopyPreparation={},QStringList={},std::shared_ptr<CopyPreparationState> = {});
 void interruptUploadCopy(const QString& id={});
 void pumpCopies();
 struct PendingCopy;struct UploadCopy;struct UploadCopyGroup;
 void beginUploadCopies(const Operation&,bool importing=false);
 // A split request's next part joins the copy of the part `with`: the same epoch, revision and list group.
 void joinUploadCopies(const Operation&,const QString& with);
 // Image-only council 2026-12-08: an imported payload (copied text or files) checked as one request against a
 // destination that takes only some types before admitUpload: refused whole, moved to its linked destination, or split.
 void admitImported(Operation,std::shared_ptr<std::atomic_bool>,ClipboardPayload);
 void startEditing(Operation,std::shared_ptr<std::atomic_bool>,ClipboardPayload);
 // The sharing actions and Repeat last region, after invoke() has handled recording.
 void invokeCapture(const QString& action,JsonReply,const QJsonObject& options,const QString& activationToken,const QString& sensitiveMode);
 QString editorDestination(const Operation&) const;
 void copyEditedImage(const QString& id,QByteArray png,std::function<void(Error)> done);
 // The editor's Copy text (#1428): recognized text or a code's content, as an explicit copy.
 void copyEditedText(const QString& id,QString text,std::function<void(Error)> done);
 void abandonUploadCopies(const QString&);
 void queueLinkCopy(const std::shared_ptr<UploadCopy>&,const QString& item,int index);
 bool detachCompletedUploadCopies(const QString&,JsonReply&);
 // A file's link is ready: with each_link it is copied now, in finish order (#2289); a list waits for its group.
 void uploadLinkReady(const QString&,const QString&,int,const QString&);
 void finishUploadCopies(Operation,JsonReply);
 void settleUploadGroup(const std::shared_ptr<UploadCopyGroup>&);
 void recordUploadCopy(const std::shared_ptr<UploadCopy>&);
 static void refreshUploadLinks(UploadCopy&,const Operation&);
 void acknowledgeCopyRevision(quint64,quint64);
 QHash<QString,std::shared_ptr<UploadCopy>> uploadCopies_;
 std::shared_ptr<UploadCopyGroup> collectingUploadGroup_;
 QQueue<std::shared_ptr<PendingCopy>> copies_;
 std::shared_ptr<PendingCopy> currentCopy_;
 QSet<QString> clipboardImports_;
 // What a provider readied ahead of an operation's requests (StorageProvider::anticipate), by operation.
 // final: the upload's Encrypt choice can no longer change (enqueue()).
 void anticipate(const Operation&,bool final=false);
 QHash<QString,std::shared_ptr<void>> anticipated_;
 quint64 uploadCopyEpoch_=0;
 QString root_;
 QJsonObject locations_;
 std::unique_ptr<QLockFile> journalOwner_;
 SettingsService& settings_;
 void shortenClipboard(JsonReply);
 bool shorteningClipboard_=false;
 const CredentialStore* shortenerCredentials_=nullptr;
 std::mutex shortenerMutex_;
 QHash<QString,QJsonObject> shortenersByProfile_;
 void rememberEditorColors(const QStringList&);
 ProviderRegistry& providers_;
 SourceAdapter& source_;
 QList<QThread*> threads_;
 bool workersClosed_=false;
 QQueue<Job> queue_;
 std::shared_ptr<std::atomic<qint64>> payloadBytes_=std::make_shared<std::atomic<qint64>>(0);
 QHash<QString,std::shared_ptr<std::atomic_bool>> active_;
 QHash<QString,std::function<void(const Operation&)>> finishWatchers_;
 QHash<QString,std::weak_ptr<std::timed_mutex>> locks_;
 QHash<QString,std::weak_ptr<DestinationLease>> leases_;
 std::mutex locksMutex_;
 // Upload slots shared by every operation, and each active item's own cancellation.
 UploadSlots uploadSlots_;
 std::shared_ptr<std::atomic_bool> itemCancellation(const QString& operation,const QString& item);
 void forgetItemCancellations(const QString& operation);
 mutable std::mutex itemCancelsMutex_;QHash<QString,QHash<QString,std::shared_ptr<std::atomic_bool>>> itemCancels_;

 QTimer heapReclamationTimer_,imagePageTimer_,observationTimer_;
 mutable std::mutex observationsMutex_;QHash<QString,QJsonObject> observations_;QSet<QString> observationsDirty_;bool observationScheduled_=false;
 bool heapReclamationPending_=false;
 quint64 heapReclamationCount_=0;
 qint64 lastHeapReclamationUsec_=0;
 bool imagePagesPending_=false;
 quint64 imagePageReleaseCount_=0;
 qint64 lastImagePageReleaseUsec_=0,lastImagePageReleaseBytes_=0;
 int running_=0,storageRequests_=0;
 quint64 invocation_=0;
 QString selectingId_;
 // At most one editor session exists; it holds no pixels on the session thread.
 QString editingId_,editorAppearance_=QStringLiteral("dark");std::shared_ptr<EditorSession> editor_;
 Error acceptScroll(Operation&);
 Error acceptDestination(Destination&) const;
 QHash<QString,std::function<void()>> scrollEditorReleases_;
 std::unique_ptr<ScrollCaptureService> scroll_;
 Error acceptRecording(Operation&);
 std::unique_ptr<RecordingService> recording_;
 Error acceptText(Operation&,const TextService::Acceptance&);
 // The text operation's own completion branch: no items, uploads or copies of a link.
 void finishText(Operation);
 void copyRecognizedText(const Operation&,const QString& text,std::function<void(Error)> done);
 // The sources this desktop cannot read for text, each with its adapter's own error.
 QHash<QString,Error> textSourceErrors() const;
 std::unique_ptr<TextService> text_;
 QPointer<OcrModelService> ocrModels_;
 // Copy image from region (#2178): one at a time, in memory only.
 struct ImageCopy {Operation op;std::shared_ptr<std::atomic_bool> cancel;bool delivered=false,nativeCopy=false;};
 std::optional<ImageCopy> imageCopy_;QHash<QString,QJsonObject> imageCopyRecords_;QStringList imageCopyOrder_;
 Error imageCopySourceError() const;
 Error desktopLoginRefusal() const;
 void imageCopyAcquired(const QString& id,PayloadResult result);
 void endImageCopy(const QString& id,const QString& state,Error error,const QString& copyStatus,QJsonObject facts={});
 QSet<QString> preparedOwners_,finishedPrepared_;
 std::mutex acquisitionMutex_;
 bool ready_=false,stopping_=false,cleanupInProgress_=false;
 std::atomic_bool destinationTestsReady_{false};
 QString installation_;
 void afterOwnBanners(const QString& source,std::function<void()> run);
 BannerGate bannerGate_;
 std::function<Error()> uploadGate_;
 mutable std::mutex encryptHooksMutex_;
 std::function<QJsonObject(const QString&,const QJsonObject&)> encryptCheck_;
 std::function<QString(const QString&,const QJsonObject&)> encryptPassphrase_;
 QString encryptHelper_;
 qint64 encryptInlineLimit_=67108864LL,encryptTotalLimit_=2147483648LL;
 QHash<QString,bool> encryptChoices_; // guarded by encryptHooksMutex_
 // The editor's destination choice by operation (recordDestination); session thread only.
 QHash<QString,QString> destinationChoices_;
 FileUploads::Policy uploadPolicy(const Operation&,bool encrypt) const;
 // Operations whose Encrypt toggle still counts (an open editor, a recording, a check's editor);
 // enqueue() closes it. Guarded by encryptHooksMutex_.
 QSet<QString> encryptOpen_;
 QSet<QString> held_;
 // A request's passphrase while its sensitive text check runs; enqueue() takes it. Memory only.
 QHash<QString,QString> checkPassphrases_;
 FalseAlarmReports* falseAlarms_=nullptr;
 // #2179: pages.
 // Guarded by pinsMutex_: cleanup's worker reads it live while it removes a folder (#2179 P6).
 QHash<QString,int> pins_;mutable std::mutex pinsMutex_;int pinsPending_=0;
 std::function<void(const QString&)> cleanupVisitForTesting_;
 std::atomic_bool adoptFailureForTesting_{false},stageFailureForTesting_{false};
 QHash<QString,QStringList> pagePins_; // a page operation's pins, released when its job ends
 std::function<bool(const QJsonObject&)> pageDraftReturn_;std::function<bool()> pageDraftEmpty_;
 qint64 pageLimit_=67108864LL; // encrypt::pageLimit
 // Builds the page of a page operation that has none (or none left) before naming; false when its journal write failed.
 // Stops the run (returns false) when the page couldn't be built or its journal write failed; the operation is then failed.
 bool buildPage(Operation& op,const Job& job,const ProviderCapabilities&,const std::function<bool(const OperationItem&)>& saveItem);
 // Cancel or a failed check of a page shared from the composer: its draft goes back there when PageService takes it.
 void returnPageDraft(Operation& op);
 // After a page's check: covered copies move into the page's folder and are recorded; then the page queues to build.
 // cancel / failure: the page ends cancelled or failed once its covers are adopted, never marked checked.
 void adoptPageCovers(Job job,bool cancel=false,Error failure={});
 void releasePagePins(const QString& id);
 // Edit page of a failed page was shared again as a new page: that page's row says so.
 void markSharedAgain(const QString& id);
 // Copies `bytes` at `offset` of a page's retained bundle into a new private file (Edit as new page). `link`: `from` is
 // an album's own copy of an image from this computer, which may become the new file's second name instead.
 static bool copySlice(const QString& from,qint64 offset,qint64 bytes,const QString& to,bool link=false);
 // #2134: saves one report the check's helper handed over, then answers it.
 void saveFalseAlarm(const QString& id,EditorSession::Report,QJsonObject resident,std::function<void(Error,QJsonObject)> done);
 // Encrypts the items of an upload that are to be encrypted and not yet (#2079). False when the
 // journal write failed; items that can't be encrypted fail with their own error.
 // Whether this upload is to be encrypted: its own choice, else its destination's setting.
 bool encryptWanted(const Operation& op) const;
 // The one rule every send obeys, without exceptions: an upload that is to be encrypted sends an
 // item only once it is encrypted.
 // #2179: a page sends only its built file; a page not built is never sent.
 static bool sendable(const OperationItem& item,bool encryptWanted) {if(item.isPage()&&item.page.value("file").toObject().isEmpty())return false;return !encryptWanted||item.encrypted();}
 bool encryptItems(Operation& op,const ProviderCapabilities&,const QString& publicationMode,const QString& requestPassphrase,const std::shared_ptr<std::atomic_bool>& cancelled,const std::function<bool(const OperationItem&)>& saveItem);
 Error startupError_;
 // Recovers the journal on a worker; a failure (a full disk, an I/O error, a database another tool holds, or a lock that cannot be taken: QLockFile
 // reports a stale lock it failed to remove the same way as a live owner) is retried with a growing pause until it succeeds, so a fault that
 // passes does not leave the resident dead until the next start.
 void recoverJournal();
 int recoveryRetryMs_=2000,recoveryAttempts_=0;
};
// Callback adapters complete once, including ambiguous outcomes. Waiting occurs
// exclusively on a worker, so the user session remains responsive.
template<class T,class Start> T awaitProvider(Start start) {
 auto promise=std::make_shared<std::promise<T>>();auto future=promise->get_future();
 start([promise](T value) {promise->set_value(std::move(value));});return future.get();
}
template<class T,class Start> T OperationService::storageRequest(Start start) {
 StorageActivity activity(*this);
 return awaitProvider<T>(std::move(start));
}

}
