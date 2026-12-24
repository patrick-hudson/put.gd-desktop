#pragma once
#include "core/DestinationRules.h"
#include "editor/EditorCanvas.h"
#include "editor/EditorCommands.h"
#include "core/Error.h"
#include "core/StorageProvider.h"
#include "core/TextJob.h"
#include "editor/FalseAlarmReport.h"
#include "editor/QuickRedact.h"
#include "editor/TextLayer.h"
#include <QJsonArray>
#include <QUrl>
#include <memory>
#include "Ui.h"
#include <QHash>
#include <QJsonObject>
#include <QPointer>
#include <QWidget>
#include <functional>
#include "putgd/strings/editor.h"
class QTimer;class QCheckBox;class QThread;class QSplitter;class QVBoxLayout;class QScrollArea;class QLabel;class QPushButton;class QToolButton;class QComboBox;class QSlider;class QButtonGroup;class QFontComboBox;class QSpinBox;class QHBoxLayout;class QGridLayout;class QBoxLayout;class QDialog;

namespace putgd {
class FileDialog;
// Text recognition in the editor (#1428): the Copy text tool and Quick redact
// read one result per recognition revision. The editor starts the putgd-ocr
// helper as its own child through TextJob, on a worker thread that outlives it.
//
// What recognition reads is the source inside the crop with every Redact mark
// applied as opaque black; arrows, text, blur and highlight are not part of it.
// The revision changes only with a Redact mark or the crop (TextLayer::
// inputSignature). A new revision cancels a running job and discards its
// result, the selection and the codes; a late result for an old revision is
// rejected; and only while Copy text is the active tool does it start again.
// Any word, candidate or code touching a Redact mark is dropped.
class EditorTextRecognition final:public QObject {
 Q_OBJECT
public:
 // How a job runs: TextJob in production, a fake in tests.
 using Runner=std::function<TextResult(QImage image,const textjob::Options&,Error&,TextJob::Cancel)>;
 explicit EditorTextRecognition(editor::EditDocument&,QObject* parent=nullptr);
 ~EditorTextRecognition() override;
 void setRunner(Runner);
 void setLanguages(QStringList languages) {languages_=std::move(languages);}
 // Recognition engine selection (#2364): "tesseract" or "paddle" (default) + optional modelDirectory.
 void setEngine(QString engine,QString modelDirectory={}) {engine_=engine.isEmpty()?QStringLiteral("paddle"):std::move(engine);modelDirectory_=std::move(modelDirectory);}
 // #3220: TextJob takes red spelling lines out of the copy that PaddleOCR reads.
 bool readsWithoutSpellingLines() const {return engine_==QLatin1String("paddle");}
 // Test-only locale override (e.g. "de_DE") for Automatic language coverage tests (Sol S5).
 void setLocaleForTesting(QString locale) {localeOverride_=std::move(locale);}
 // Unhinged mode (#1937): recognition uses every CPU.
 void setAllCores(bool allCores) {allCores_=allCores;}
 // idle (nothing for this revision), recognizing, done, failed.
 QString state() const {return state_;}
 Error error() const {return error_;}
 // The identity of the current result; 0 without one. It changes with every result.
 quint64 identity() const {return layer_.identity();}
 // Counts every change to what recognition reads (a Redact mark or the crop), so a change that is undone is still a new revision.
 quint64 revision() const {return revision_;}
 editor::TextLayer& layer() {return layer_;}
 const editor::TextLayer& layer() const {return layer_;}
 // Every recognized word, unfiltered, with what touches a Redact mark dropped (Quick redact).
 const QList<editor::RecognizedWord>& candidates() const {return candidates_;}
 // #1941, #3777: all non-binary decoded codes from the current recognition result, read before codes
 // under a Redact mark are dropped from the Copy text layer: such a code can still decode through its
 // error correction. Kept in memory for Quick redact only; never saved, logged or sent to inspect().
 struct DecodedCode {QString text;QPolygon quad;};
 const QList<DecodedCode>& decodedCodes() const {return decodedCodes_;}
 bool truncated() const {return truncated_;}
 // Languages asked for that had no data (#1804: the sensitive text check reads that as unfinished).
 QStringList languagesSkipped() const {return languagesSkipped_;}
 // #2134: how the current result was read, for a false-alarm report: engine (name, version, scale, bands),
 // languages used and skipped, the script check, truncated, banded, timings and the crop's offset. No text.
 QJsonObject details() const {return details_;}
 // The Copy all text clipboard text: what Copy text from region gives, with each text code on a line of
 // its own (textjob::copyText's rule). When a Redact mark dropped a word, rebuilt from what is left.
 // withhold (#1941): a copy an agent asked for, a secret code's content replaced by quickRedact::withheldText.
 QString allText(bool withhold=false) const;
 // Recognizes the current revision unless it has a result or a job for it
 // runs; after a failure it tries again.
 void start();
 // Copy text is the active tool: a new revision starts recognition by itself.
 void setActive(bool);
 bool active() const {return active_;}
 // Call after any change to the document; a new revision starts over.
 void documentChanged();
 // Quick redact and redactText: runs `done` once the current revision has a
 // result (starting or joining its job), or with edit_stale when a Redact mark
 // or the crop changes first, or with the job's failure.
 void whenRecognized(std::function<void(Error)> done);
 // editor.inspect's text block: state, result, words, codes, selection, truncated.
 QJsonObject inspect() const;
 // Code content Open link may open (decision 10): http or https with a host,
 // no control character, at most 2,048 characters. Invalid for anything else.
 static QUrl openableLink(const QString& content);
 // Code content as its row shows it: any unusual character escaped as \u{XXXX}.
 static QString shown(const QString& content);
 // The input of the current revision: the crop, with Redact marks black.
 static QImage input(const QImage& base,const QRect& crop,const QList<QRect>& redactions);
signals:
 void changed();
private:
 void run();
 void finished(quint64 revision,Error,std::shared_ptr<TextResult>,const QStringList& kinds);
 void fail(const Error&);
 editor::EditDocument& doc_;
 Runner runner_;
 QStringList languages_;
 QString engine_=QStringLiteral("paddle"),modelDirectory_,localeOverride_;
 bool allCores_=false;
 editor::TextLayer layer_;
 QList<editor::RecognizedWord> candidates_;
 QList<DecodedCode> decodedCodes_;
 QString text_;QList<int> lineTops_;QList<TextResult::Sides> lineSides_;  // text_: the result's own text, empty when the words left no longer make it up
 bool truncated_=false,active_=false,restart_=false;QStringList languagesSkipped_;
 QJsonValue detection_;  // #1981: the result's script check, null when it did not run
 QJsonObject details_;
 QString state_="idle";Error error_;
 QByteArray signature_;quint64 revision_=1,jobRevision_=0,nextIdentity_=1;
 TextJob::Cancel cancel_;
 QPointer<QThread> worker_;
 QList<std::function<void(Error)>> waiting_;
};

// One themed review window for one image. It owns no storage, credentials or
// history; the hosting helper turns its explicit Upload into a private export.
class EditorWindow final:public QWidget {
 Q_OBJECT
public:
 EditorWindow(editor::EditDocument&,QWidget* parent=nullptr);
 ~EditorWindow() override;
 editor::EditorCanvas& canvas() {return *canvas_;}
 void setBusy(const QString& message);
 void setFailure(const QString& message);
 // A recoverable Upload failure (encoding, size): editing resumes with every
 // control back, and the reason sits above the actions with Keep editing and
 // Save a copy….
 void showPreparationFailed(const QString& reason);
 // Finishes text entry and applies a pending crop. Upload and Save a copy…
 // both run it first, so each exports exactly what the window shows.
 void finishPendingEdits();
 // Cancel / Discard…: with edits, opens the discard confirmation (not modal
 // to the event loop, so editor.view can read and answer it); emits
 // cancelRequested at once without edits, or when the user agrees.
 void requestCancel();
 void allowClose() {closing_=true;}
 void selectTool(editor::Tool);
 // Agent commands change the document directly; refresh selection, tiles and controls.
 void documentEdited();
 static QSize initialSize(const QSize& image,const QSize& availableScreen);
 // Custom colors picked in the editor, most recent first (#rrggbb). The host
 // seeds them from settings and reports them back when the editor closes.
 void setAnnotationDefaults(const QJsonObject& defaults){annotationDefaults_=defaults;}
 void setRecentColors(const QStringList&);
 QStringList recentColors() const {return recentColors_;}
 // The output Upload uses, as the resident phrases it, shown in the footer.
 // `links`: whether the destination gives a link (commandtext::givesLinks); the mode comes from it.
 // The upload route as data: summary is what the bar says when nothing uploads; label is the destination's name and
 // sharingMode the route's ("private", another upload mode, "local" for the archive, "none" for no output enabled,
 // or empty for a legacy upload route). Nothing is read from the summary's words.
 void setDestination(const QString& summary,const QString& label,const QString& sharingMode,bool links);
 bool isLocalOnly() const {return localOnly_;}
 // #2079: the Encrypt toggle beside Upload: {available, on, reason?}. Empty: no toggle (no upload route).
 void setEncrypt(const QJsonObject& encrypt);
 // The toggle as a click sets it; refused while encrypting isn't available here.
 bool setEncryptOn(bool on,QString* refusal);
 QJsonObject encryptState() const;
 // The destination check before Upload (Catbox, Litterbox, an image-only host): what Upload's destination
 // takes and the saved destinations the image could go to instead (OperationService::uploadChoices:
 // {profileId, label, fileRules, alternatives: [{profileId, label, fileRules, summary, links, encrypt}]}).
 // Empty: none to check. Call after setDestination.
 void setUploadChoices(const QJsonObject& upload);
 // Why Upload's destination can't take the edited PNG of `bytes` ({} when it can).
 Error uploadProblem(qint64 bytes) const;
 // Upload found the PNG too large (or of a type) its destination doesn't take: nothing was handed off,
 // editing resumes, and the notice says the exact size and the limit, offering Upload to a destination
 // that takes it beside Keep editing and Save a copy….
 void showUploadRefused(const Error& problem,qint64 bytes);
 // The destination switcher, as a choice there sets it: a saved destination that takes this image, or ""
 // for the capture's own. False, with the reason, for one that can't.
 bool chooseDestination(const QString& profileId,QString* refusal);
 QJsonObject uploadState() const;
 // Save a copy…: the desktop's chooser (#259), then the sanitized PNG; false
 // while busy or while the chooser is already open. editor.fileDialog drives it.
 bool saveCopy();
 FileDialog& fileDialog() {return *chooser_;}
 // Snapshots pending edits, then renders and writes off the GUI thread.
 // Completion preserves editor.saveCopy's saved bytes/digest reply.
 using CopyDone=std::function<void(const QByteArray&,const QString&)>;
 bool writeCopy(const QString& path,CopyDone done={});
 bool savingCopy() const {return savingCopy_;}
 static QString pngCopyPath(const QString& path);
 // A copy written by the window or by editor.saveCopy: its name, Show in
 // folder and Copy path over the canvas, the full path in the
 // tooltip and accessible description. It is recorded against the
 // document's generation: after another edit it reads "Earlier copy saved"
 // while the header keeps "Not uploaded". A failure (an empty path: the
 // chooser itself failed) keeps the draft and offers Choose another location….
 void showSaved(const QString& path);
 void showSaveFailed(const QString& path,const QString& reason);
 // Show in folder for the last saved copy (the host's file manager or portal).
 bool showSavedCopy();
 // Copy path: the last saved copy's full path to the clipboard.
 bool copySavedPath();
 void dismissSavedCopy();
 // editor.view: the tool, selection, crop draft, zoom and pan as the window
 // shows them, and one control per call through the same methods as the
 // window's own controls (see ImageEditor.cpp for the actions).
 QJsonObject viewState() const;
 QJsonObject viewCommand(const QJsonObject& params,QString& code,QString& message);
 // Copy image (Ctrl+Shift+C): the host hands the PNG from exportForCopy to
 // the resident, which owns the clipboard; the window shows the outcome.
 bool requestCopy();
 // `stage` runs on the worker after encoding (the host writes and hashes the
 // staged file there); `done` gets the PNG, its size and stage's result.
 using ExportDone=std::function<void(const QByteArray& png,const QSize& size,const QString& staged)>;
 bool exportForCopy(ExportDone done,std::function<QString(const QByteArray&)> stage={});
 bool copying() const {return copying_;}
 void showCopied();
 void showCopyFailed(const QString& reason);
 // Copy text (#1428): the tool's recognition and selection.
 EditorTextRecognition& text() {return *text_;}
 // The resident owns the clipboard: the host sends it the text and `done`
 // gets its answer (copy_suppressed when the user copied something since).
 using TextCopier=std::function<void(const QString& text,std::function<void(Error)> done)>;
 void setTextCopier(TextCopier copier) {textCopier_=std::move(copier);}
 // Copy selection, Copy all text and a code's Copy and Open link, as the
 // panel's buttons. `done` gets {copyStatus, characters} or the launch result.
 using TextDone=std::function<void(Error,QJsonObject)>;
 // agent (#1941): asked for through a session command, so a code holding a secret is withheld: replaced in
 // the copied text, refused as a code of its own (code_withheld). A person's own copy keeps it.
 void copyRecognizedText(bool all,TextDone done={},bool agent=false);
 void copyCode(int index,TextDone done={},bool agent=false);
 void openCode(int index,TextDone done={});
 // After an agent changed the text selection: the tint and the panel follow.
 void textSelectionEdited();
 // Quick redact (#1428): suggested Redact marks for these categories, added as
 // one undo step once the current revision is recognized (starting or joining
 // its job). edit_stale when a Redact mark or the crop changes first. `done`
 // gets {created: [shape ids], counts: {category: matches}}.
 // #1618: `terms` and `patterns` (an agent's redactText) join the saved ones for this run only.
 // `first` (#1820): categories matched before the others, so their words go to them even where another kind matches too.
 void quickRedact(const QStringList& categories,TextDone done={},QStringList terms={},QStringList patterns={},QStringList first={});
 // Checks one redactText command: categories (1 to 7 of quickRedact::categories()),
 // and optional terms and patterns (#1618) that follow the Settings rules and need
 // the list category. On failure `code` is edit_command_invalid and `message` names the
 // entry's position, never its text. Pure: it starts no recognition.
 static bool parseRedactText(const QJsonObject& entry,QStringList& categories,QStringList& terms,QStringList& patterns,QString& code,QString& message);
 // How long Quick redact's result waits for a drag in progress before it gives up and adds nothing; the agent
 // supervisor answers editor_timeout after about this long, so a late result must not add marks nobody asked for.
 void setQuickRedactGestureWaitMs(int ms){quickRedactGestureWaitMs_=ms;}
 void setQuickRedactBudgetMs(int ms){quickRedactBudgetMs_=ms;}
 // The saved Quick redact words and patterns (Settings), from the bootstrap.
 void setRedactList(QStringList terms,QStringList patterns);
 // #1893: the look saved in Settings → Capture → Capture style, offered as Saved look when it
 // is not one of the presets. Seeded from the bootstrap.
 void setSavedStyle(const CaptureStyle& style);
 // editor.apply: the commands as one undo step, answered with the ids created and the document's state. A pointer
 // drag in progress owns the document's current undo step, so any change an agent asks for meanwhile answers
 // editor_busy instead of joining a step the drag may roll back (U13). On failure `code` and `message` say why.
 QJsonObject applyCommands(const QJsonArray& commands,QString& code,QString& message);
 // Removes every suggested mark as one undo step; hand-drawn marks stay. Returns how many.
 int removeSuggestions();
 // #2134: the last Quick redact run whose marks were added: the words it matched on, each match with the
 // marks it placed, and the codes covered with Keys and tokens (kind and box). In memory only, for the
 // false-alarm report the sensitive text check's editor can save.
 using QuickRedactRun=editor::falseAlarm::Run;
 const QuickRedactRun& lastQuickRedact() const {return lastQuickRedact_;}
 // #2134: Not sensitive in the Redact tool's panel, offered in the editor the sensitive text check opened.
 // showFalseAlarm sets its line: "saving", "saved" or "failed" with the text to show.
 void offerFalseAlarm(bool offered);
 void showFalseAlarm(const QString& state,const QString& text,const QString& name={});
 QJsonObject falseAlarmState() const;
signals:
 void falseAlarmRequested();
 void encryptToggled(bool on);
 // The destination switcher chose another saved destination ("" for the capture's own).
 void destinationChosen(const QString& profileId);
 void uploadRequested();
 void cancelRequested();
 void copyRequested();
protected:
 void closeEvent(QCloseEvent*) override;
 void showEvent(QShowEvent*) override;
 void resizeEvent(QResizeEvent*) override;
 bool eventFilter(QObject*,QEvent*) override;
private:
 void chooseCopy(const QString& path);
 void setSavingCopy(bool saving);
 void refresh();
 void syncSaved();
 void placeDestination();
 void placeSaveFeedback();
 void placeTools();
 void placeDocument();
 void placeProperties();
 // The preparation failure strip; empty hides it. While it shows, its own
 // Save a copy… stands in for the footer's.
 void setNotice(const QString& reason);
 void answerDiscard(bool discard);
 void syncGeometry();
 void applyGeometry();
 QList<QWidget*> actionable() const;
 void syncStyle(bool applyToSelection);
 QToolButton* makeSwatch(const QColor&);
 void useColor(const QColor&);
 void pickCustomColor();
 void rebuildRecentColors();
 editor::EditDocument& doc_;
 editor::EditorCanvas* canvas_=nullptr;
 QButtonGroup* tools_=nullptr;
 QHash<int,QToolButton*> toolButtons_;
 QList<QToolButton*> swatches_,recentSwatches_;
 QJsonObject annotationDefaults_;
 QHash<int,editor::ToolStyle> sessionStyles_;
 void showWidth(int pixels);
 void restoreDrawingStyle();
 QStringList recentColors_;
 QButtonGroup* swatchGroup_=nullptr;
 QHBoxLayout* recentLayout_=nullptr;
 QToolButton* customColor_=nullptr;
 QFontComboBox* font_=nullptr;
 QSpinBox* textSize_=nullptr;
 QToolButton* status_=nullptr;
 QToolButton *undo_=nullptr,*redo_=nullptr;
 QToolButton* savedMore_=nullptr;
 QWidget *colorRow_=nullptr,*widthRow_=nullptr,*blurRow_=nullptr,*textRow_=nullptr,*cropRow_=nullptr,*blurStyleRow_=nullptr,*stepRow_=nullptr;
 QToolButton *blurStyle_=nullptr,*pixelateStyle_=nullptr;
 QLabel* stepLabel_=nullptr;QSpinBox* stepNumber_=nullptr;QPointer<QThread> copyThread_;bool syncingStep_=false;int stepPixels_=editor::defaultStepPixels;quint64 copyFeedback_=0;
 QComboBox* width_=nullptr;
 QSlider* strength_=nullptr;
 Ui::ElidedLabel* saveTarget_=nullptr;
 QSpinBox* strengthValue_=nullptr;
 Ui::ElidedLabel* toolTitle_=nullptr;
 QLabel *hint_=nullptr,*message_=nullptr,*toolHelp_=nullptr,*documentInfo_=nullptr;
 Ui::ElidedLabel* destination_=nullptr;QLabel* sharingMode_=nullptr;QWidget* blurWarning_=nullptr;
 QLabel *geometryTitle_=nullptr,*geometryLabels_[4]={};Ui::ElidedLabel *savedLabel_=nullptr,*saveError_=nullptr,*folderError_=nullptr;
 QSpinBox* geometry_[4]={};
 QToolButton* geometryDisclosure_=nullptr;
 QWidget *geometryFields_=nullptr,*geometryRow_=nullptr,*placeRow_=nullptr,*sizeLabels_=nullptr,*optionsRule_=nullptr;
 bool syncingGeometry_=false;
 Ui::WindowHeader* header_=nullptr;
 QPushButton *copyImage_=nullptr;QJsonObject lastCopy_;
 QGridLayout* toolbarGrid_=nullptr;QBoxLayout *toolsLayout_=nullptr,*actionsLayout_=nullptr;QWidget* actionsSeparator_=nullptr;bool toolbarWrapped_=false;
 QPushButton* encrypt_=nullptr;QString encryptReason_;bool encryptAvailable_=false;bool encryptUnsupported_=false;
 void describeEncrypt();void showEncryptReason();
 struct UploadChoice {QString profileId,label,summary,sharingMode;bool links=false,encrypt=true;ProviderCapabilities rules;};
 QList<UploadChoice> uploadChoices_;QString chosenProfile_,ownDestination_,ownLabel_,ownMode_;bool ownLinks_=false,applyingChoice_=false,uploadNotice_=false;
 qint64 refusedBytes_=0;quint64 refusedGeneration_=0;
 QComboBox* destinationChoice_=nullptr;QPushButton* uploadInstead_=nullptr;
 const UploadChoice* activeUpload() const;
 qint64 knownBytes() const;
 QList<const UploadChoice*> eligibleUploads(qint64 bytes) const;
 destinationrules::EncryptedForms encryptedForms_;
 QString insteadProfile_;
 void refreshUploadRefusal();
 bool splitRefused(const UploadChoice&,qint64 bytes) const;
 Error ruleProblem(const UploadChoice&,qint64 bytes,const QString& subject=putgd::strings::editor::editor_window::file()) const;
 void refreshUploadChoice();
 QPushButton *upload_=nullptr,*save_=nullptr,*cancel_=nullptr,*place_=nullptr,*showFolder_=nullptr,*copyPath_=nullptr,*chooseAnother_=nullptr,*remove_=nullptr;
 QSplitter* splitter_=nullptr;int propertiesWidth_=240;
 QWidget *canvasViewport_=nullptr,*side_=nullptr,*document_=nullptr;QScrollArea* propertiesScroll_=nullptr;
 QVBoxLayout *properties_=nullptr;
 // Feedback overlays the canvas without changing its geometry or zoom.
 void announceFeedback(const QString& text);
 Ui::Banner* saveFeedback_=nullptr;QTimer* saveFeedbackTimer_=nullptr;bool saveFeedbackVisible_=false;
 QWidget* notice_=nullptr;QGridLayout* footerGrid_=nullptr;
 QLabel* noticeText_=nullptr;QPushButton *keepEditing_=nullptr,*saveInstead_=nullptr;
 bool destinationAbove_=false;
 QPointer<QDialog> discard_;
 FileDialog* chooser_=nullptr;
 // The last Save a copy outcome and Show in folder result, for editor.view,
 // and the document generation the saved copy holds.
 QJsonObject lastSave_,lastShowInFolder_;QString lastCopiedPath_;quint64 savedGeneration_=0,folderRequest_=0;
 QColor annotationColor_=QColor(220,38,38),highlightColor_=QColor(250,204,21);
 bool closing_=false,busy_=false,shown_=false,savingCopy_=false,copying_=false,localOnly_=false,outputEnabled_=true;
 // Copy text: state, Copy selection and Copy all text, the note, codes, the cut line.
 EditorTextRecognition* text_=nullptr;TextCopier textCopier_;
 QWidget *copyTextRow_=nullptr,*codeList_=nullptr;QVBoxLayout* codeLayout_=nullptr;quint64 codesShown_=~quint64(0);
 QLabel *textState_=nullptr,*textTruncated_=nullptr,*textFeedback_=nullptr,*codesTitle_=nullptr;QPushButton *copySelection_=nullptr,*copyAllText_=nullptr;
 void syncText();void rebuildCodes();void textOutcome(const QString& what,Error error,int characters,TextDone done);
 // #1893: the Style tool's panel: on or off for this image, the look and the padding.
 QWidget* styleRow_=nullptr;QCheckBox* styleEnabled_=nullptr;QComboBox* styleLook_=nullptr;QToolButton* stylePadding_[3]={};QLabel* styleSize_=nullptr;
 CaptureStyle savedStyle_;bool syncingStyle_=false;
 void syncCaptureStyle();void changeCaptureStyle(const std::function<void(CaptureStyle&)>& change);
 QWidget* quickRedactRow_=nullptr;QToolButton* quickRedact_=nullptr;QLabel* quickRedactResult_=nullptr;bool quickRedacting_=false;
 QuickRedactRun lastQuickRedact_;
 QPushButton* falseAlarm_=nullptr;QLabel* falseAlarmResult_=nullptr;bool falseAlarmOffered_=false;QString falseAlarmState_=QStringLiteral("none"),falseAlarmName_;QBoxLayout* quickRedactButtons_=nullptr;
 QStringList redactTerms_,redactPatterns_;int quickRedactGestureWaitMs_=textjob::maximumDeadlineMs,quickRedactBudgetMs_=2000;QAction *quickRedactList_=nullptr,*quickRedactRemove_=nullptr;QLabel* suggested_=nullptr;
};
}
