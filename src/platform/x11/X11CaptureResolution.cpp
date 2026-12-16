#include "X11NativeSnapshot.h"
#include "X11Capture.h"
#include "core/SourceAdapter.h"
#include <QJsonArray>
#include <xcb/randr.h>
#include "putgd/strings/platform.h"
namespace putgd {
namespace {
QRect rectangle(const QJsonArray& a){return {a[0].toInt(),a[1].toInt(),a[2].toInt(),a[3].toInt()};}
Error targetError(){return {"capture_target",putgd::strings::platform::x11_capture_resolution::the_active_window_is_unavailable(),{}};}
Error changedError(){return {"display_changed",putgd::strings::platform::x11_capture_resolution::display_layout_scale_changed_during(),{}};}
}
X11Target X11NativeSnapshot::resolve(const QJsonObject& snapshot,X11Capture& capture,Error& error){
 X11Target target;if(!unchanged(snapshot,error))return target;
 // Resolve Qt logical transforms without rediscovering the invocation's active window.
 target=capture.freeze("desktop",error);if(error)return {};
 const auto outputs=snapshot["layout"].toObject()["outputs"].toArray();if(target.layout.size()!=outputs.size()){error=changedError();return {};}
 for(const auto& frame:std::as_const(target.layout)){bool matched=false;for(const auto& output:outputs){const auto f=output.toObject();const int bits=f["rotation"].toInt();const int rotation=bits&XCB_RANDR_ROTATION_ROTATE_90?90:bits&XCB_RANDR_ROTATION_ROTATE_180?180:bits&XCB_RANDR_ROTATION_ROTATE_270?270:0;if(f["identity"]==frame.identity&&rectangle(f["native"].toArray())==frame.nativeRect&&rotation==frame.rotation){matched=true;break;}}if(!matched){error=changedError();return {};}}
 target.action=snapshot["action"].toString();target.window=xcb_window_t(snapshot["window"].toString().toUInt());
 if(target.window){target.nativeWindowRect=rectangle(snapshot["windowRect"].toArray());target.logicalSelection={};for(const auto& f:std::as_const(target.layout)){const QRect part=f.nativeRect.intersected(target.nativeWindowRect);if(part.isEmpty())continue;target.logicalSelection=target.logicalSelection.united(QRectF(f.logicalRect.x()+(part.x()-f.nativeRect.x())/f.density,f.logicalRect.y()+(part.y()-f.nativeRect.y())/f.density,part.width()/f.density,part.height()/f.density));}if(target.logicalSelection.isEmpty()){error=targetError();return {};}}
 // A monitor capture is that output, whole; a repeat is the remembered selection.
 if(target.action=="monitor"){target.nativeArea=rectangle(snapshot["area"].toArray());target.logicalSelection={};for(const auto& f:std::as_const(target.layout))if(f.nativeRect==target.nativeArea)target.logicalSelection=f.logicalRect;if(target.logicalSelection.isEmpty()){error=changedError();return {};}}
 if(target.action=="repeat"){
  // The remembered rectangle means the same place only on the same monitors:
  // names, logical and native rectangles (so the scale factor too) and rotation.
  if(describeLayout(target.layout)!=snapshot["selectionLayout"].toArray()){error=SourceAdapter::lastRegionLayoutChanged();return {};}
  const auto s=snapshot["selection"].toArray();target.logicalSelection=QRectF(s[0].toDouble(),s[1].toDouble(),s[2].toDouble(),s[3].toDouble());
 }
 if(!unchanged(snapshot,error))return {};
 return target;
}
}
