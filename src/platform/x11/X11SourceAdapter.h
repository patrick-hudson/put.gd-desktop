#pragma once
#include "core/SourceAdapter.h"
#include "X11Capture.h"
#include "X11Clipboard.h"
#include "X11Shortcuts.h"
#include "NativeRegionOverlay.h"
#include "ui/RegionSelector.h"
#include <QDeadlineTimer>
#include <QPointer>
#include <QSet>
namespace putgd {
class CinnamonRegionCapture;
class CountdownPill;
class X11CompositorSettle;
// Selection carries geometry only; desktop pixels require a separate acquisition.
struct RegionSelectionResult {
 QRectF rectangle;
 quint64 generation=0;
 Error error;
};
class X11SourceAdapter final:public QObject,public SourceAdapter {
 Q_OBJECT
public:
 explicit X11SourceAdapter(QObject* parent=nullptr,bool nativeRegionSelector=false);
 ~X11SourceAdapter() override;
 quint64 clipboardRevision()const override;
 std::optional<quint64> lastCopyRevision()const override{return clipboard_.lastCopyRevision();}
 QJsonObject capabilities()const override;
 PreparedAcquisition prepareAcquisition(const QString&) override;
 void acquire(const QString&,const ResourceLimits&,std::function<void(PayloadResult)>) override;
 // Private capture helper uses the resident's already frozen external target.
 void acquireFrozen(const X11Target&,const ResourceLimits&,std::function<void(PayloadResult)>);
 void selectRegionFrozen(const X11Target&,const ResourceLimits&,std::function<void(RegionSelectionResult)>);
 void acquireSelectedRegionFrozen(const X11Target&,const RegionSelectionResult&,const ResourceLimits&,std::function<void(PayloadResult)>);
 // Repeat last region (#1363): a region capture of target.logicalSelection, no selector.
 void acquireRepeatFrozen(const X11Target&,const ResourceLimits&,std::function<void(PayloadResult)>);
 // Delayed capture (#1363): an override-redirect pill on the pointer's monitor,
 // then a wait for the compositor to present its removal.
 void countdown(int seconds,std::function<void(Error)>) override;
 void sessionLocked(std::function<void(bool)>) override;
 bool windowCaptureOverlapsScreen()const override{return true;}
 void setResidentRegionCursor(quint32 cursor){residentRegionCursor_=cursor;}
 // See NativeRegionOverlay::setPointerHandoff. A selector without native
 // surfaces asks for the pointer at once.
 void setRegionPointerHandoff(quint32 cursor,std::function<void()> release){handoffCursor_=cursor;releasePointer_=std::move(release);}
 void regionPointerReleased(QList<NativeRegionOverlay::HeldButton> buttons);
 void setRegionCursorObserver(std::function<void(int,int,int,int,const uint32_t*)> observer){cursorObserver_=std::move(observer);}
 void cancelAcquisition() override;
 void copy(const CopyPayload&,std::function<void(Error)>) override;
 void setShortcutRecording(bool active,std::function<void(Error)> reply){shortcuts_.setRecording(active,std::move(reply));}
 void bindShortcuts(const QHash<QString,QString>&);
 void setUiProcess(qint64 pid) override {capture_.setUiProcess(pid);}
signals:
 void actionRequested(const QString&);
 void capabilitiesChanged();
 // The display's X server went away, as it does when its session ends.
 void displayLost();
private:
 void capture(const X11Target&,const ResourceLimits&,std::function<void(PayloadResult)>);
 // Calls back once Cinnamon has drawn the screen this many times from now, or at the
 // deadline. The only error is a cancelled capture.
 void afterCinnamonDraws(int drawings,QDeadlineTimer,const X11Target&,const ResourceLimits&,quint64 generation,std::function<void(Error)>);
 void captureSelected(const X11Target&,QRectF,const ResourceLimits&,std::function<void(PayloadResult)>,quint64);
 void compose(QList<CaptureFrame>,QRectF,const ResourceLimits&,std::function<void(PayloadResult)>);
 // Reads every monitor of the target now: Cinnamon's scene, else the root.
 void captureLayout(const X11Target&,const ResourceLimits&,quint64 generation,std::function<void(QList<CaptureFrame>,Error)>);
 void openSelector(const X11Target&,const ResourceLimits&,quint64 generation,QList<CaptureFrame>,std::function<void(RegionSelectionResult)>);
 X11Capture capture_;
 X11Clipboard clipboard_;
 X11Shortcuts shortcuts_;
 QPointer<RegionSelector> overlay_;
 bool nativeRegionSelector_=false;
 quint32 residentRegionCursor_=0,handoffCursor_=0;
 std::function<void()> releasePointer_;
 std::function<void(int,int,int,int,const uint32_t*)> cursorObserver_;
 QList<QThread*> workers_;
 QSet<CinnamonRegionCapture*> regionCaptures_;
 QSet<X11CompositorSettle*> settles_;
 quint64 generation_=0;
 quint64 selectedGeneration_=0;
 X11Target selectedTarget_;
 struct RegionMemory {QRectF rectangle;QList<CaptureFrame> layout;};
 std::optional<RegionMemory> lastRegion_;
 static bool sameLayout(const QList<CaptureFrame>&,const QList<CaptureFrame>&);
 QPointer<CountdownPill> countdown_;
 // Pixels a Screenshot first selection was drawn over; consumed once.
 QList<CaptureFrame> frozenFrames_;
};
}
