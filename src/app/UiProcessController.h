#pragma once
#include "ipc/UiControl.h"
#include "core/Log.h"
#include <QHash>
#include <QProcess>
#include <QSet>
#include <QTimer>
#include <functional>
namespace putgd {
class UiProcessController final:public QObject {
 Q_OBJECT
public:
 using Reply=std::function<void(Error)>;
 using Validator=std::function<Error(const QJsonObject&)>;
 UiProcessController(QString socketPath,QString residentEpoch,QString helperPath,Validator,QObject* parent=nullptr);
 ~UiProcessController() override;
 // #1962: the resident's secret for the person's own Copy text, sent to putgd-ui on its private pipe only.
 void setPersonToken(QString token){personToken_=std::move(token);}
 using ShortcutRecordingHandler=std::function<void(bool,Reply)>;
 void setShortcutRecordingHandler(ShortcutRecordingHandler handler){shortcutRecordingHandler_=std::move(handler);}
 // activationToken: an xdg-activation token for the click that asked for the
 // view (#657); the helper hands it to the compositor when it shows the window.
 void activate(const QString& view,Reply reply={},const QString& activationToken={});
 // Forwards one command to an open view; the helper validates and answers it.
 using CommandReply=std::function<void(Error,QJsonObject)>;
 void command(const QString& name,const QJsonObject& params,CommandReply reply);
 // Tests: the command deadline (10 s).
 void setCommandDeadlineForTesting(int ms){commandDeadline_.setInterval(ms);}
 void invalidate();
 void shutdown(std::function<void()> finished={});
 QJsonObject status()const;
 QJsonObject viewState()const;
 // Handover busy probes (#2976).
 bool shortcutRecording()const{return shortcutRecording_||recordingRequestActive_||!recordingRequests_.isEmpty();}
 bool busyTransitionOrCommand()const{return phase_==Phase::Starting||phase_==Phase::Closing||phase_==Phase::Stopping||!commands_.isEmpty()||!pending_.isEmpty()||!activations_.isEmpty();}
 bool hasUnsavedCheckpoint()const;
 bool helperReady()const{return !stopping_&&phase_==Phase::Ready&&control_!=nullptr;}
 // Asks the live UI helper whether Settings/Album have unsaved edits or a modal/file dialog is open.
 // Calls reply({}) when idle, or reply(part) when busy or unreachable (fail-closed).
 void checkHandoverBusy(std::function<void(QString part)> reply,int timeoutMs=2500);
signals:
 void failure(putgd::Error error);
 void helperPidChanged(qint64 pid);
 void mainWindowClosed();
private:
 enum class Phase {Stopped,Starting,Ready,Closing,Stopping,Failed};
 struct Activation {QString view;QList<Reply> replies;};
 void launch();void flushActivations();void sendInvalidation();
 void receive(const QString& type,const QString& sequence,const QJsonObject& payload);
 // `deadline` names the timer that expired, if one did; it goes in the log
 // record written before the kill, not in the error callers see.
 void fail(Error,const QString& deadline={});void failActivations(Error);
 void killHelper(const QString& reason,QJsonObject context={});const char* phaseName()const;
 void failCommands(const Error&);void finished(QProcess*,quint64,int,QProcess::ExitStatus);
 void updateShortcutRecording();void restoreShortcuts();
 Error storeState(const QJsonObject&);void completeShutdown();
 struct RecordingRequest {QString sequence;bool active;};
 QList<RecordingRequest> recordingRequests_;
 ShortcutRecordingHandler shortcutRecordingHandler_;
 bool shortcutRecording_=false,recordingRequestActive_=false;
 quint64 recordingGeneration_=0;
 QString socketPath_,epoch_,helperPath_,personToken_;Validator validate_;
 QProcess* process_=nullptr;UiControl* control_=nullptr;
 QTimer startup_,stopDeadline_,activationDeadline_,closeDeadline_;
 Phase phase_=Phase::Stopped;
 QHash<QString,QList<Reply>> pending_;
 QHash<QString,QString> pendingTokens_;
 QHash<QString,Activation> activations_;
 QHash<QString,CommandReply> commands_;QTimer commandDeadline_;
 // Commands the deadline already answered (ui_command_timeout): a result the window sends for one later is dropped,
 // not taken as a protocol error that stops the window (a Share waiting on page.share, say).
 QSet<QString> expiredCommands_;
 QJsonObject state_,lastExit_;
 HelperOutput output_{"putgd-ui",logUi()};
 qsizetype stateBytes_=0;
 quint64 processGeneration_=0,invalidationGeneration_=0,sentInvalidation_=0;
 QString invalidationSequence_,closeSequence_;
 bool closeConfirmed_=false,closeMainWindow_=false;
 std::function<void()> stopped_;
 bool stopping_=false,finishing_=false;
};
}
