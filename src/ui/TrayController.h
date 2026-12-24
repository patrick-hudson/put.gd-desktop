#pragma once
#include "app/OperationService.h"
#include "app/ErrorLog.h"
#include "PanelTone.h"
#include "TrayCalendar.h"
#include "TrayMenuSettle.h"
#include <QObject>
#include <QPointer>
#include <QElapsedTimer>
#include <QColor>
#include <QTimer>
#include <QSet>
#include <QHash>
#include <QUrl>
#include <QJsonArray>
#include <functional>
#include <memory>
#include "putgd/strings/tray.h"

class QAction;
class QMenu;
class QSystemTrayIcon;

namespace putgd {
#ifdef Q_OS_LINUX
class NativeTray;
struct NotificationAction;
#endif
class TrayController final : public QObject {
 Q_OBJECT
public:
 // openView(view, activationToken): the token is the tray host's xdg-activation
 // token for the click that asked for the view, or empty (#657).
 using ViewOpener = std::function<void(const QString& view, const QString& activationToken)>;
 TrayController(OperationService&, ViewOpener openView,
                std::function<void()> quit, QObject* parent = nullptr);
 TrayController(OperationService& operations, std::function<void(const QString&)> openView,
                std::function<void()> quit, QObject* parent = nullptr)
  : TrayController(operations, ViewOpener([open = std::move(openView)](const QString& view, const QString&) { open(view); }), std::move(quit), parent) {}
 ~TrayController() override;
 bool available() const;
 bool availabilityKnown() const;
 void activate();
 void showSettings();
 void showHistory();
 // Kept in the error log too, unless the caller has `logged` it already.
 void notifyFailure(const Error&, bool logged = false);
 // A destination rule's refusal (isRuleRefusal): "Upload didn't start", normal urgency, no diagnostics
 // and no failure badge; "Choose what happens" when Other uploads can fix it (image-only council 2026-12-08).
 void notifyRefusal(const Error&);
 static QString refusalTitle() { return putgd::strings::tray::tray_controller::upload_didnt_start(); }
 static QString chooseOtherUploadsLabel() { return putgd::strings::tray::tray_controller::choose_what_happens(); }
 static constexpr const char* refusalCode = "upload_refused";
 static constexpr const char* chooseOtherUploadsKey = "choose-other-uploads";
 // The Show button of a recording waiting for review (#3156).
 static constexpr const char* showRecordingKey = "show-recording";
 // Opens Destinations → that destination with its Other uploads "Go to" box focused, or Destinations
 // when it is gone. Never uploads or replays anything.
 void chooseOtherUploads(const QString& profileId);
 // Completion toast text: the operation's own error when it failed before any
 // item; for a failed or partial upload, the failure in plain words, whether a
 // local copy was kept and what was copied (#152).
 static QString completionTitle(const QJsonObject& operation);
 static QString diagnosticsActionText(const QJsonObject& operation);
 static QString completionMessage(const QJsonObject& operation,bool hasLink);
 // The copy sentence of a finished upload ("4 links copied to clipboard.", its suppressed, partial, Markdown/HTML
 // and encrypted variants), empty when nothing is said about the clipboard.
 static QString copySentence(const QJsonObject& operation);
 // A request that split in parts (image-only council 2026-12-08): its one notice, from every part's record, in the
 // request's order. {title, message, warning, diagnosticsOperation}.
 struct RequestNotice { QString title, message; bool warning = false; QString diagnosticsOperation; Error refusal; };
 static RequestNotice requestNotice(const QList<QJsonObject>& parts, const std::function<QString(const QString& profileId)>& label);
 // What the tray icon and tooltip are showing, as one value. The tooltip's title
 // and text, the icon's colour, its fill and its badge each switch on it.
 // Capturing, Processing and Uploading are working stages, in pipeline order:
 // a hotkey or tray action is taking its picture; the capture is being edited,
 // encoded, saved or read; bytes are going to the destination. Complete and
 // Failed show briefly after the work ends, then the icon returns to Idle.
 enum class Activity {Idle,Capturing,Processing,Uploading,Complete,Failed};
 // The working stage one active operation observation has reached; Idle when it
 // shows none (a recording before Upload is clicked has its own badge).
 static Activity stageOf(const QJsonObject& observation);
 struct ActivityInputs {
  // The furthest working stage across active operations and a press not yet answered.
  Activity working=Activity::Idle;
  // A failure or a completion still within its time on the icon.
  bool failure=false,complete=false;
 };
 // New work always shows: it hides a failure or completion still on the icon.
 static Activity activityFor(const ActivityInputs&);
 // Each working stage stays at least this long, so a short pipeline reads as
 // Capturing, Processing, Uploading, Complete instead of skipping a stage.
 static constexpr int stageDwellMs=250,completeMs=1500,failureMs=8000;
 void invokeShortcut(const QString&, const QString& activationToken = {});
 // Where the desktop hands no permission with a press (X11): makes one for the window the person asks for (#3536).
 void setActivationTokens(std::function<QString()> make, bool forViews = false) {makeActivationToken_=std::move(make);makeActivationTokenForViews_=forViews;}
 // Builds a diagnostics package for one operation (#122); main wires it to
 // DiagnosticsBundles. Failure notifications offer it when it is set.
 void setDiagnosticsSaver(std::function<void(const QString& operationId,JsonReply)> saver) {saveDiagnostics_=std::move(saver);}
 // The error log (#1753): failure notifications that no operation or session method
 // already recorded (a refused action, a scrolling capture's warning) are kept there too.
 void setErrorLog(ErrorLog* log) {errorLog_=log;}
 void saveDiagnostics(const QString& operationId);
 // "Diagnostics package saved" with a Show in folder button.
 void notifyDiagnosticsSaved(const QJsonObject& bundleResult);
 // "Upload with put.gd" in file managers (#1105): the AppImage's notice once per install,
 // naming the session's file manager if it may need a restart, with a button that
 // restarts it (closing its windows, which the notice says first).
 void notifyFileManagerMenu(const QStringList& restartable);
 // A desktop setup step the user has to take (GNOME: log out once, or the reason).
 void notifyDesktopSetup(const QString& code, const QString& message);
 // First close of the main window on a desktop with no tray (#3921).
 void notifyNoTrayRunning();
 // A problem setting the menu up, e.g. COSMIC's action list could not be read.
 void notifyFileManagerProblem(const QString& message);
 // AppImage handover deferred because work is in progress (#2976). Returns true when
 // a desktop notification path is active to deliver the message.
 bool notifyHandoverDeferred(const QString& title, const QString& message);
 // Quits a file manager FileManagerIntegration::restartScript knows; a PCManFM
 // drawing the desktop starts again in the background. False for other names.
 static bool restartFileManager(const QString& name);
 // The update check's state (#293): a stable update shows a menu entry that
 // opens Settings; nightly updates show only in Settings.
 void setUpdateStatus(const QJsonObject& status);
 // The album draft as PageService::snapshot() gives it ({revision, rows, typed}): the Make an album row reads
 // "Continue album (N)" while it has rows or typed text.
 void setPageDraft(const QJsonObject& snapshot);
 // "put.gd X is available", once per version; main wires UpdateService to it.
 void notifyUpdate(const QJsonObject& result);
 QString updateLabel() const {return updateLabel_;}
 // The panel tone the tray tint follows, and which input decided it (#60).
 QJsonObject trayTint()const;
 // The glyph the calendar picked, its local date, and whether a lab override set it.
 QJsonObject trayIconState()const;
 // The StatusNotifier menu's host activity and rows (NativeTray::menuActivity()); {"native": false} for the Qt fallback tray.
 // Both carry "settle": the last wait of a capture chosen from the menu (TrayMenuSettle::state()).
 QJsonObject trayMenuState()const;
 // Live notification IDs sent by this tray and not yet closed (for GNOME extension banner dismissal, #3763).
 QList<uint> openNotificationIds() const;
 // Fallback before a screen capture when the adapter does not hide banners itself (#3763):
 // closes recent routine own notifications and invokes `ready` once they have faded out.
 // Returns false immediately (zero overhead) when no recent routine banner is open or not applicable.
 bool dismissOwnBannersForCapture(const QString& source, std::function<void()> ready);
 // Starts closing recent routine own banners as soon as a hotkey or tray menu capture is
 // triggered so the desktop's fade overlaps with monitor/selector setup (#3856, #3857).
 void beginOwnBannerDismissal(const QString& source);
 // Opens the file manager with a saved package selected (FileManager1.ShowItems),
 // or its folder when no file manager answers. Only put.gd's own package names,
 // unless savedHere: diagnostics.bundle wrote that path in this resident (#223).
 static Error revealPackage(const QString& path,bool savedHere=false);
 // An http(s) link in the default browser by host::openLink, logged as target (#326).
 static void openLink(const QUrl& link,const QString& target,std::function<void(const QJsonObject&)> done={},const QString& activationToken={});

signals:
 void availabilityChanged(bool available);
 void availabilityResolved();

private:
 // True (after saying why) when no destination can show an album and none is unfinished.
 bool albumRefused();
 void invokeAction(const QString&, bool fromShortcut = false, const QJsonObject& options = {});
#ifdef Q_OS_LINUX
 void openNotificationLink(const QUrl&,const QString& activationToken);
 // The graphical resident's toast, sent without waiting for the server (#597).
 void showTrayMessage(const QString& title, const QString& message, bool warning, const QList<NotificationAction>& actions);
 void askCapabilities(const QString& title, const QString& message, bool warning, const QList<NotificationAction>& actions);
 void sendTrayMessage(const QString& title, const QString& message, bool warning, const QList<NotificationAction>& actions);
 struct HeldTrayMessage { QString title,message; bool warning; QList<NotificationAction> actions; };
 QList<HeldTrayMessage> heldTrayMessages_;
 void closeTrayNotification(uint id,int attempt=0);
 int trayMessagesInFlight_ = 0, trayClosesInFlight_ = 0;
 // Its buttons, by notification id: the server shows them and reports the click.
 QHash<uint,QHash<QString,QString>> trayActions_;
 bool trayBalloon_ = false;
 quint64 trayNoticeGeneration_ = 0;
 QList<uint> trayOpen_; // the newest few it sent, for closeOwnNotifications()
 bool trayActionsConnected_ = false, trayClosedConnected_ = false;
 QList<uint> trayKnownClosed_,trayClosingIds_;
 Q_SLOT void trayNotificationClosed(uint id,uint reason);
 QMetaObject::Connection trayRestartClick_; // Qt's balloon has one click signal, whichever balloon is showing
 Q_SLOT void trayNotificationAction(uint id, const QString& key);
#endif
 QString lastShortcutError_;
 QElapsedTimer shortcutFeedbackClock_;
#ifdef Q_OS_LINUX
 bool bannerClosing_ = false;
 quint64 bannerDismissGeneration_ = 0;
 QElapsedTimer bannerClosedAt_;
 closingfade::Fade bannerFade_;
 QList<std::function<void()>> bannerWaiters_;
#endif
 // The Show in folder button: a refusal is logged and said, never silent.
 void showSavedPackage(const QString& path);
 // `code` names the notification in the log, which records each one (#250).
 // chooseProfile: a "Choose what happens" button (and click) that opens that destination's Other uploads.
 void notifyMessage(const QString& code, const QString& title, const QString& message, bool warning, const QUrl& link = {}, const QString& diagnosticsOperation = {}, const QString& revealPath = {}, const QString& diagnosticsLabel = {}, const QString& chooseProfile = {});
 quint64 notifications_ = 0;
 // A scroll capture reads the screen for seconds, and a notice of put.gd's own
 // on it ends up in the picture (#1376; seen on Plasma and GNOME). When one is
 // prepared, the notices put.gd has open are closed and the capture is held a
 // moment while they go; notices that come up while it runs are kept back
 // and shown when it has ended. Other applications' notices are not put.gd's to close.
 struct HeldNotice { QString code, title, message; bool warning = false; QUrl link; QString diagnosticsOperation, revealPath, diagnosticsLabel, chooseProfile; };
 QList<HeldNotice> heldNotices_;
 QList<QStringList> heldFileManagerNotices_;
 QStringList heldSensitivePrompts_; // #1829: prompts announced while a scrolling capture holds notices
 void announceSensitivePrompt(const QString& id);
 // #3156: the recording waiting for review was asked for and its window stayed behind another one (or came
 // forward since). One notice at a time, gone once that recording is no longer waiting.
 void announceRecordingReview(const QString& id, bool behind);
 void closeRecordingReviewNotice();
 bool recordingReviewNotice_ = false;
 void showWaitingRecording(const QString& id, const QString& activationToken);
 QHash<QString,int> announcedSensitive_; // the last prompt number announced for each capture
 // Build note 1: the finished parts of a split request, by request id, until its last part ends.
 QHash<QString,QHash<QString,QJsonObject>> requestParts_;
 // The split parts whose outcome the request's notice took (resultReady says nothing more for them), and the requests
 // already said, so a late repeat of an outcome starts no new wait.
 QSet<QString> splitOutcomes_,requestsDone_;
 // Refusal dialogs (no notification server) held while a scrolling capture runs, opened when it ends.
 QStringList heldRefusalViews_;
 // A finished split part (its outcome, or its hand copy's copyFinished): kept until every part has ended, then the
 // request's one notice.
 void collectSplitPart(const QJsonObject& operation);
 bool holdNotices_ = false;
 // `gone`: see NativeTray::closeNotifications.
 int closeOwnNotifications(std::function<void()> gone={});
 std::function<void(const QString&,JsonReply)> saveDiagnostics_;
 QPointer<ErrorLog> errorLog_;
 void logError(const QString& kind,const Error& error,const QString& subject={},const QString& action={});
 void refreshActivity();void refreshMenu();void cancelUploads();
 void flashError();void acknowledgeFailures();
 void latchFailure(const Error&,const QJsonObject& operation = {});
 // Sets shown_ and records the change for diagnostics.
 void showStage(Activity stage);
 // What waits to be looked at, as code reads it; attentionLabel() gives its words.
 enum class Attention { Action, FailedUploads, LocalSave, Destination, Capture };
 Attention attention_=Attention::Action;QString attentionLabel()const;
 // The tooltip's sentence for the same failure ("Action failed. Open the tray menu to review.").
 QString attentionStatus()const;
 QString attentionView_="history",attentionOperation_;
 // errorPending_ keeps the menu's attention row until it is reviewed; the icon's
 // failure badge is failureShown_, which clears after failureMs or with new work.
 bool errorPending_=false,failureShown_=false,completeShown_=false,completeUploaded_=false;
 // Hotkey or tray presses whose operations the service has not yet answered.
 int startPending_=0;
 QTimer startTimer_,dwellTimer_,completeTimer_,failureTimer_,finishingTimer_;
 Activity shown_=Activity::Idle;
 // The furthest working stage the current run has reached, so a stage that
 // passed between two refreshes still shows for its dwell.
 Activity reached_=Activity::Idle;
 QElapsedTimer shownClock_;
 // The last few stage changes, for diagnostics.trayIcon (lab checks the sequence).
 QJsonArray stageHistory_;
 // Each active operation's furthest stage (an operation never shows a stage it
 // has passed, so a copy after the upload stays green), and finished ones still
 // being inspected for Complete.
 QHash<QString,Activity> opStages_;
 // Operations whose live attempt is a Retry local save.
 QSet<QString> localRetries_;
 int pendingFinishes_=0;
 // Unset until the first refresh, which tints for the panel.
 QColor iconColor_;
 PanelTone panel_;
 void retintMenu();
 int iconPercent_=-1;
 int iconRecording_=0;
 bool iconDone_=false;
 TrayCalendar calendar_;
 IconArt::TrayGlyph iconGlyph_=IconArt::TrayGlyph::Mark;
 QString activityText_,activityTitle_="put.gd";
 QSet<QString> failedItems_;
 // The fallback QMenu's rows by native menu ID (TrayMenu), for refreshMenu.
 QHash<int,QAction*> menuRows_;
 // A tray row's command, from either tray: an action ID or a TrayMenu command.
 void runCommand(const QString& action);
 // A row chosen in either tray's menu, with the host's activation token: work
 // that reads the screen waits for menuSettle_ first (#2081).
 void runMenuCommand(const QString& action,const QString& token);
 TrayMenuSettle menuSettle_;
 void showView(const QString&);
 QString effectiveActivationToken(const QString& token = {}, bool forView = false) const;
 OperationService& operations_;
 ViewOpener openView_;
 // The host's token while a native tray click is dispatched; empty otherwise.
 QString activationToken_;
 // True only while dispatching a person's tray click, notification button or hotkey.
 bool userInitiated_ = false;
 bool makeActivationTokenForViews_ = false;
 std::function<QString()> makeActivationToken_;
 std::function<void()> quit_;
 QSystemTrayIcon* tray_ = nullptr;
#ifdef Q_OS_LINUX
 std::unique_ptr<NativeTray> native_;
#endif
 std::unique_ptr<QMenu> menu_;
 QString updateLabel_;
 QJsonObject pageDraft_; // setPageDraft
};
}
