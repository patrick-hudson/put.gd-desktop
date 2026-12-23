#pragma once
#include "core/SourceAdapter.h"
#include "platform/Geometry.h"
#include <QPointer>
#include <QVariantMap>
#include <functional>
#include <memory>
#include <utility>
#include "putgd/strings/platform.h"
namespace putgd {
// Steps of a capture shared by the Wayland adapters that read outputs in the
// resident (Plasma, Budgie, Hyprland). Each adapter befriends this struct; the
// steps use its generation_, unchanged(), lockGate(), captureScreens() and
// remembering().
struct CaptureSequence {
 // After a live selection: the delay's lock check (#1363), then the frozen
 // layout, then the pixels of the outputs the selection touches. The helper
 // reports geometry only after compositor unmap confirmation and its exit
 // (a normal exit with status zero, or the resident's deadline SIGKILL after
 // accept),
 // and the selection may have finished before this continuation runs. Pixel
 // transfer remains in the resident's own connection.
 template<class Adapter>
 static std::function<void(QRectF,Error)> afterSelection(QPointer<Adapter> guard,QList<CaptureFrame> frozen,quint64 revision,ResourceLimits limits,quint64 generation,int delay,bool remember,std::function<void(PayloadResult)> cb){
  return [guard,frozen,revision,limits,generation,delay,remember,cb=std::move(cb)](QRectF selection,Error error)mutable{
   if(!guard||guard->generation_!=generation){cb({{},{"cancelled",putgd::strings::platform::failure::desktop_cancelled(),{}}});return;}
   if(error){cb({{},std::move(error)});return;}
   guard->lockGate(delay,[guard,frozen,revision,limits,generation,selection,remember,cb=std::move(cb)](Error locked)mutable{
    if(!guard||guard->generation_!=generation){cb({{},{"cancelled",putgd::strings::platform::failure::desktop_cancelled(),{}}});return;}
    if(locked){cb({{},std::move(locked)});return;}
    if(!guard->unchanged(frozen,revision)){cb({{},{"display_changed",putgd::strings::platform::failure::selection_layout_changed(),{}}});return;}
    guard->captureScreens(frozen,revision,selection,limits,guard->remembering(selection,frozen,std::move(cb),remember));
   });
  };
 }
 // One output's image and, from KWin, its metadata.
 using FrameReply=std::function<void(QImage,QVariantMap,Error)>;
 // Asks for every output at once, so that all of them show the same moment: a
 // second monitor read only after the first one's picture arrived showed what
 // came on the screen in between (#3349). All pictures together have to fit the
 // image budget (#1444). frames: the outputs to read; frozen: the whole layout,
 // which must not change. read(frame,limits,reply) fetches one output;
 // accept(frame,image,metadata,remaining) checks the image against the frozen
 // output and the budget left and stores it in frame, or says why not.
 template<class Adapter,class Read,class Accept>
 static void readFrames(QPointer<Adapter> guard,QList<CaptureFrame> frames,QList<CaptureFrame> frozen,quint64 revision,ResourceLimits limits,Read read,Accept accept,std::function<void(QList<CaptureFrame>,Error)> cb){
  struct Batch {QList<CaptureFrame> frames,frozenLayout;ResourceLimits remaining;qsizetype waiting=0;std::function<void(QList<CaptureFrame>,Error)> reply;};
  auto batch=std::make_shared<Batch>();batch->frames=std::move(frames);batch->frozenLayout=std::move(frozen);batch->remaining=limits;batch->waiting=batch->frames.size();batch->reply=std::move(cb);const auto generation=guard->generation_;
  // The first refusal answers for all; what still arrives after it is dropped.
  const auto refuse=[batch](Error error){if(auto reply=std::exchange(batch->reply,{}))reply({},std::move(error));};
  const auto refusal=[guard,batch,revision,generation]()->Error{
   if(!guard||generation!=guard->generation_)return {"cancelled",putgd::strings::platform::failure::desktop_cancelled(),{}};
   if(!guard->unchanged(batch->frozenLayout,revision))return {"display_changed",putgd::strings::platform::capture_sequence::display_layout_changed_during_acquisition(),{}};
   return {};
  };
  if(auto error=refusal()){refuse(std::move(error));return;}
  const auto asked=batch->frames;
  if(asked.isEmpty()){std::exchange(batch->reply,{})({},{});return;}
  for(qsizetype index=0;index<asked.size();++index){
   // An answer can come before read() returns, and end the capture.
   if(!batch->reply)return;
   if(!guard){refuse(refusal());return;}
   read(asked[index],limits,FrameReply([batch,index,refuse,refusal,accept](QImage image,QVariantMap metadata,Error error){
    if(!batch->reply)return;
    if(auto changed=refusal();changed&&(!error||changed.code=="cancelled")){refuse(std::move(changed));return;}
    if(error){refuse(std::move(error));return;}
    const auto pixels=qint64(image.width())*image.height();const auto bytes=image.sizeInBytes();
    if(auto refused=accept(batch->frames[index],std::move(image),metadata,batch->remaining)){refuse(std::move(refused));return;}
    batch->remaining.imagePixels-=pixels;batch->remaining.imageBytes-=bytes;
    if(--batch->waiting==0)std::exchange(batch->reply,{})(std::move(batch->frames),{});
   }));
  }
 }
};
}
