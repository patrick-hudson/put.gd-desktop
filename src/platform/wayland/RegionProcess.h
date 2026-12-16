#pragma once
#include "RegionProtocol.h"
#include "ipc/CaptureControl.h"
#include <QPair>
#include <QPointF>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include "core/Log.h"
#include "putgd/strings/platform.h"

namespace putgd {
// Owns one geometry-only helper. No callback can authorize capture before its
// fenced unmap/result handshake has completed and the helper has exited:
// normally with zero, or by the resident's own deadline SIGKILL after accept.
class WaylandRegionProcess final: public QObject {
 Q_OBJECT
public:
 explicit WaylandRegionProcess(QObject* parent=nullptr);
 explicit WaylandRegionProcess(QString helperPath,QObject* parent=nullptr);
 ~WaylandRegionProcess() override;
 // pixels (Screenshot first, #629): the frozen frames, in layout order, that the
 // helper shows as its backdrop. Empty keeps the transparent live selector.
 void start(const QList<CaptureFrame>&,std::function<void(QRectF,Error)>,QString outcome={},const QList<CaptureFrame>& pixels={},QJsonObject appearance={});
 // Live selection before durable acceptance: the selector shows now, and its
 // geometry waits for begin(). No pixels are involved until the caller acts on
 // that result. terminal reports a failure or cancellation before begin();
 // released reports that the helper has drained. A ticket dropped unconsumed
 // cancels its selection.
 struct Prepared;
 class Preparation final {
 public:
  ~Preparation();
 private:
  friend class WaylandRegionProcess;
  QPointer<WaylandRegionProcess> owner_;
  std::shared_ptr<Prepared> state_;
  std::atomic_bool consumed_=false;
 };
 using Ticket=std::shared_ptr<Preparation>;
 Ticket prepare(const QList<CaptureFrame>&,QString outcome,QJsonObject appearance,std::function<void(Error)> terminal,std::function<void()> released);
 void begin(const Ticket&,std::function<void(QRectF,Error)>);
 void discard(const Ticket&);
 // At the hotkey, ahead of the operation that will ask for a live selector: the
 // helper loads Qt and connects to the compositor while the resident accepts
 // the work. It is told nothing until the next live start() or prepare() (no
 // frozen pixels) takes it over and sends its bootstrap, nonce and generation
 // included. Unclaimed after prestartMs, it is stopped.
 void prestart();
 static constexpr int prestartMs=3000;
 bool prestarted() const { return prestarted_!=nullptr; }
 qint64 prestartedProcessId() const { return prestarted_?prestarted_->processId():0; }
 // The press that started one opened no selector after all.
 void dropPrestart() { dropPrestarted(); }
 void cancel(Error={"cancelled",putgd::strings::platform::region_process::region_selection_cancelled(),{}});
 // Permanently stop this request owner without calling into its dying caller.
 void shutdown();
 bool busy() const { return process_!=nullptr; }
 bool cleanupRequired() const { return cleanupRequired_; }
 qint64 processId() const { return process_?process_->processId():0; }
 QJsonObject diagnostics() const;
 // A drag that began before the selector could take input (kind: press, move
 // or release; logical layout coordinates). Held until the helper has begun,
 // keeping only the latest of consecutive moves. armPointerRelay() holds it from
 // before the helper is even started; disarm drops what no helper will take.
 void relayPointer(const QString& kind,QPointF logical);
 void armPointerRelay() { pointerArmed_=true; pendingPointer_.clear(); }
 void disarmPointerRelay() { if(!busy()) { pointerArmed_=false; pendingPointer_.clear(); } }
 // Hyprland ends a held button whenever a surface takes the keyboard. With this
 // set the selector maps without it and then accepts it on demand, which ends
 // nothing. grantKeyboard hands it the keyboard outright, with the key that asked
 // for it; false until the helper has begun.
 void setDeferKeyboard(bool defer) { deferKeyboard_=defer; }
 // Delayed capture (#1363): the next live selection (start or prepare) shows the
 // countdown after the area is chosen and answers once its pill is gone.
 void setDelaySeconds(int seconds) { delaySeconds_=seconds>0?seconds:0; }
 bool grantKeyboard(int qtKey,int qtModifiers);
signals:
 // The helper is gone, however the selection ended.
 void ended();
private:
 void sendPointer(const QString& kind,QPointF logical);
 void receive(const QString&,const QJsonObject&);
 void fail(Error);
 void finish(int,QProcess::ExitStatus);
 void closeFrozen();
 void abandon(const std::shared_ptr<Prepared>&);
 int frozenFd_=-1,delaySeconds_=0,delayMs_=0;
 QString helperPath_,nonce_,launchStartTicks_; quint64 generation_=0; qint64 launchPid_=0;
 QList<CaptureFrame> frames_; QRectF result_; QList<QPair<QString,QPointF>> pendingPointer_;
 // The control channel allows 64 frames a second: moves go out at most every
 // 33 ms, the latest one winning; a press or release flushes it first.
 QTimer moveFlush_; std::optional<QPointF> pendingMove_; bool deferKeyboard_=false,pointerArmed_=false;
 void flushMove();
 QProcess* process_=nullptr; CaptureControl* control_=nullptr;
 QTimer deadline_,stopDeadline_;
 // A helper started at the hotkey that no selection has taken yet.
 QProcess* prestarted_=nullptr; bool prestartedRunning_=false; QTimer prestartExpiry_;
 void dropPrestarted(bool wait=false);
 std::function<void(QRectF,Error)> reply_;
 Error failure_; QJsonObject lastExit_;
 HelperOutput output_{"putgd-region",logCapture()};
 bool ready_=false,begun_=false,resultReceived_=false,accepted_=false,cancelling_=false,terminal_=false,teardownCertified_=false,cleanupRequired_=false,closing_=false;
 // The resident stopped a helper whose validated result it had accepted (#398).
 bool stoppedAfterAccept_=false;
};
}
