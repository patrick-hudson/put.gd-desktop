// Copy image from region (#2178): a selected region's pixels go to the clipboard
// as a PNG and nowhere else. No file, upload, journal row or History entry is
// made, so the output rule of the routed actions (output_required) and the
// sensitive text check (#1804) do not apply: nothing is shared.
#include "OperationService.h"
#include "core/ImageFormat.h"
#include "core/ImageJob.h"
#include "core/Log.h"
#include "core/SanitizedPng.h"
#include <QBuffer>
#include <QDateTime>
#include <QImageReader>
#include <QPointer>
#include <QThread>
#include <QUuid>
#include <cstring>
#include "putgd/strings/resident.h"

namespace putgd {
namespace {
constexpr int imageCopyRecords=32;
Error unreadableSelection(){return {"capture_failed",putgd::strings::resident::operation_image_copy::the_selected_region_delivered_no(),{}};}
// The pixels alone: a fresh image with no text chunks, colour profile or pixel
// ratio of its source, written as a PNG. When a capture already arrived as a
// verified metadata-stripped PNG of these exact pixels with clean alpha, reuse
// those bytes directly instead of re-encoding them.
QByteArray sanitizedPng(ClipboardPayload& payload,const ResourceLimits& limits,Error& error,QSize& size) {
 if(payload.kind=="image"&&!payload.encodedPng.isEmpty()&&!payload.image.isNull()){
  const auto sz=payload.image.size();
  if(sz.width()>0&&sz.height()>0&&qint64(sz.width())*sz.height()<=limits.imagePixels&&
     qint64(sz.width())*sz.height()<=limits.imageBytes/4&&payload.encodedPng.size()<=limits.imageBytes){
   const QByteArray cleanBytes=sanitizePngBytes(payload.encodedPng,payload.image);
   if(!cleanBytes.isEmpty()){
    size=sz;
    payload.image={};
    payload.encodedPng.clear();
    return cleanBytes;
   }
  }
  payload.encodedPng.clear();
 }
 QImage image;
 if(payload.kind=="image"&&!payload.image.isNull())image=std::exchange(payload.image,{});
 else if(!payload.bytes.isEmpty()&&imageFormatHint(payload.bytes)=="png") {
  auto bytes=std::exchange(payload.bytes,{});QBuffer buffer(&bytes);buffer.open(QIODevice::ReadOnly);
  // Detection off: Qt 6.4.2 and 6.8.2 load every image plugin otherwise.
  QImageReader reader(&buffer,"png");reader.setAutoDetectImageFormat(false);
  const auto declared=reader.size();
  if(declared.isValid()&&qint64(declared.width())*declared.height()>limits.imagePixels){error={"input_excessive",putgd::strings::resident::operation_image_copy::the_selected_region_exceeds_the(),{}};return {};}
  image=reader.read();
 }
 else if(!payload.bytes.isEmpty()&&payload.bytes.startsWith("\xff\xd8\xff"))image=ImageJob().decode(std::exchange(payload.bytes,{}),limits,error);
 if(error)return {};
 if(image.isNull()){error=unreadableSelection();return {};}
 if(qint64(image.width())*image.height()>limits.imagePixels||image.sizeInBytes()>limits.imageBytes){error={"input_excessive",putgd::strings::resident::operation_image_copy::the_selected_region_exceeds_the(),{}};return {};}
 const auto format=image.hasAlphaChannel()?QImage::Format_ARGB32:QImage::Format_RGB32;
 const QImage pixels=image.convertToFormat(format);image={};
 QImage clean(pixels.size(),format);
 if(pixels.isNull()||clean.isNull()){error={"input_excessive",putgd::strings::resident::operation_image_copy::there_isnt_enough_memory_to(),{}};return {};}
 for(int y=0;y<pixels.height();++y){
  if(format==QImage::Format_ARGB32){
   const auto* src=reinterpret_cast<const QRgb*>(pixels.constScanLine(y));
   auto* dst=reinterpret_cast<QRgb*>(clean.scanLine(y));
   for(int x=0;x<pixels.width();++x)dst[x]=qAlpha(src[x])==0?0:src[x];
  }else std::memcpy(clean.scanLine(y),pixels.constScanLine(y),size_t(pixels.width())*4);
 }
 QByteArray png;QBuffer out(&png);out.open(QIODevice::WriteOnly);
 if(!clean.save(&out,"PNG")){error={"encoding_failed",putgd::strings::resident::operation_image_copy::couldnt_encode_the_image(),{}};return {};}
 size=clean.size();return png;
}
}

Error OperationService::imageCopySourceError() const {
 const auto report=source_.capabilities();
 // An adapter that reports no capture table is asked at acquisition instead.
 if(!report["capture"].isObject())return {};
 const auto entry=report["capture"].toObject().value(Settings::imageCopyActionName());
 if(!entry.isObject())return {"source_unsupported",putgd::strings::resident::operation_image_copy::copy_image_from_region_isnt(),{}};
 const auto status=entry.toObject();if(status.value("available").toBool())return {};
 const auto reported=status.value("error");const auto object=reported.toObject();
 const auto message=reported.isString()?reported.toString():object.value("message").toString();
 return {status.value("code").toString(object.value("code").toString("source_unavailable")),message.isEmpty()?putgd::strings::resident::operation_image_copy::desktop_cant_select_a_region():message,{}};
}

void OperationService::copyRegionImage(const QJsonObject& options,JsonReply reply) {
 const auto delayValue=options.value("delaySeconds");
 if((!options.isEmpty()&&!(options.size()==1&&options.contains("delaySeconds")))||(!delayValue.isUndefined()&&(!delayValue.isDouble()||delayValue.toDouble()!=delayValue.toInt()||!Settings::captureDelayChoices().contains(delayValue.toInt())))){reply({"invalid_request",putgd::strings::resident::operation_image_copy::the_copyimage_action_takes_delayseconds(),{}},{});return;}
 if(!ready_){reply(notReadyError(),{});return;}
 if(imageCopy_){reply({"copy_image_busy",putgd::strings::resident::operation_image_copy::copy_image_is_already_selecting(),{{"operationId",imageCopy_->op.id}}},{});return;}
 // A desktop that cannot select a region says why; nothing else is read in its place.
 if(auto unavailable=imageCopySourceError()){reply(unavailable,{});return;}
 if(scroll_&&scroll_->active()){reply({"scroll_active",putgd::strings::resident::failure::scroll_active(),{{"operationId",scroll_->activeId()}}},{});return;}
 if(!selectingId_.isEmpty()){reply({"busy_selecting",putgd::strings::resident::failure::selection_active(),{}},{});return;}
 const auto snapshot=settings_.snapshot();
 if(active_.size()>=snapshot.limits.pendingOperations+snapshot.limits.concurrentUploads){reply({"queue_full",putgd::strings::resident::failure::action_limit(),{}},{});return;}
 Operation op;op.id=QUuid::createUuid().toString(QUuid::WithoutBraces);op.action=Settings::imageCopyActionName();op.settings=snapshot;op.settingsRevision=settings_.revision();
 op.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);op.destination={};
 // An explicit copy from the moment it is asked for: it takes the ticket and the
 // clipboard revision now, so a pending link copy never lands over it, and a
 // clipboard the user changes while selecting is left alone.
 op.invocation=invalidateCopyEligibility();op.clipboardRevision=source_.clipboardRevision();op.copyStatus="pending";
 const auto id=op.id;const int delay=delayValue.toInt();const auto limits=snapshot.limits;
 auto flag=std::make_shared<std::atomic_bool>(false);active_.insert(id,flag);selectingId_=id;imageCopy_=ImageCopy{op,flag,false};
#ifdef __GLIBC__
 heapReclamationPending_=true;
#endif
 logging::info(logOperation(),"Operation accepted",{{"operationId",id},{"action",op.action},{"output","clipboard"}});
 QPointer<OperationService> owner(this);
 const auto deliver=[owner,id](PayloadResult result){
  if(!owner)return;
  QMetaObject::invokeMethod(owner.data(),[owner,id,result=std::move(result)]() mutable {if(owner&&!owner->stopping_)owner->imageCopyAcquired(id,std::move(result));},Qt::QueuedConnection);
 };
 const std::function<void(Error)> early=[deliver](Error error){if(error)deliver({{},std::move(error)});};
 // The adapter reports when its prepared helper has drained; the selection slot is held until then.
 const std::function<void()> released=[owner,id] {
  if(!owner)return;
  auto release=[owner,id] {
   if(!owner||owner->stopping_||!owner->preparedOwners_.remove(id))return;
   if(owner->finishedPrepared_.remove(id)){if(owner->selectingId_==id)owner->selectingId_.clear();owner->active_.remove(id);owner->settled(id);}
  };
  if(QThread::currentThread()==owner->thread())release();else QMetaObject::invokeMethod(owner.data(),std::move(release),Qt::QueuedConnection);
 };
 // The adapter's own action: a region selected as Capture region selects it, never remembered for Repeat.
 const auto action=Settings::imageCopyActionName();const bool screenshotFirst=snapshot.regionSelectionMode=="screenshot_first";const QString outcome=putgd::strings::resident::operation_image_copy::copies_image();
 source_.setCaptureOutcome(outcome);source_.setRegionScreenshotFirst(screenshotFirst);
 SourceAdapter::PreparedAcquisition prepared;
 if(delay>0&&screenshotFirst) {
  // The countdown runs first and the screen is frozen when it ends, as for a capture.
  prepared=[owner,id,action,delay,screenshotFirst,outcome,early,released](const ResourceLimits& limits,std::function<void(PayloadResult)> done) {
   if(!owner){done({{},{"source_unavailable",putgd::strings::resident::failure::capture_shutdown(),{}}});return;}
   owner->source_.delayed(delay,[owner,id,action,screenshotFirst,outcome,early,released,limits,done=std::move(done)](Error error) mutable {
    if(!owner||owner->stopping_||!owner->imageCopy_||owner->imageCopy_->op.id!=id||owner->imageCopy_->cancel->load()){done({{},{"cancelled",putgd::strings::resident::failure::capture_cancelled(),{}}});return;}
    if(error){done({{},std::move(error)});return;}
    owner->afterOwnBanners(QStringLiteral("region"),[owner,id,action,screenshotFirst,outcome,early,released,limits,done=std::move(done)]() mutable {
     if(!owner||owner->stopping_||!owner->imageCopy_||owner->imageCopy_->op.id!=id||owner->imageCopy_->cancel->load()){done({{},{"cancelled",putgd::strings::resident::failure::capture_cancelled(),{}}});return;}
     owner->source_.setCaptureOutcome(outcome);owner->source_.setRegionScreenshotFirst(screenshotFirst);owner->source_.setCaptureDelay(0);
     owner->preparedOwners_.insert(id);
     owner->source_.prepareAcquisition(action,limits,early,released)(limits,std::move(done));
    });
   });
  };
 }else {
  // A live region is chosen first; its adapter then counts down before the pixels.
  preparedOwners_.insert(id);
  source_.setCaptureDelay(delay);
  prepared=source_.prepareAcquisition(action,limits,early,released);
  source_.setCaptureDelay(0);
 }
 op.advance(OperationState::Acquiring);op.phase=op.stateName();imageCopy_->op=op;
 observe(op.publicJson());emit changed(id);emit observationsChanged();
 reply({},{{"operationId",id},{"state","accepted"}});
 auto start=[owner,id,prepared,limits,deliver]() mutable {
  if(!owner||owner->stopping_||!owner->imageCopy_||owner->imageCopy_->op.id!=id||owner->imageCopy_->cancel->load()){deliver({{},{"cancelled",putgd::strings::resident::failure::capture_cancelled(),{}}});return;}
  prepared(limits,deliver);
 };
 if(delay>0&&screenshotFirst)start();
 else afterOwnBanners(QStringLiteral("region"),std::move(start));
}

void OperationService::imageCopyAcquired(const QString& id,PayloadResult result) {
 if(!imageCopy_||imageCopy_->op.id!=id||imageCopy_->delivered)return;
 imageCopy_->delivered=true;
 // The selection is over: the next interactive capture may start while this one is encoded.
 if(selectingId_==id&&!preparedOwners_.contains(id))selectingId_.clear();
 if(imageCopy_->cancel->load()||result.error.code=="cancelled"||result.error.code=="source_cancelled"){endImageCopy(id,"cancelled",{},"not_copied");return;}
 if(result.error){endImageCopy(id,"failed",result.error,"not_copied");return;}
 auto payload=std::make_shared<ClipboardPayload>(std::move(result.payload));auto png=std::make_shared<QByteArray>();auto size=std::make_shared<QSize>();
 const auto limits=imageCopy_->op.settings.limits;
 background([payload,limits,png,size](Error& error){*png=sanitizedPng(*payload,limits,error,*size);*payload={};return QJsonObject{};},[this,id,png,size](Error error,QJsonObject) {
  if(!imageCopy_||imageCopy_->op.id!=id)return;
  if(imageCopy_->cancel->load()){endImageCopy(id,"cancelled",{},"not_copied");return;}
  if(error){endImageCopy(id,"failed",error,"not_copied");return;}
  const QJsonObject facts{{"width",size->width()},{"height",size->height()},{"bytes",double(png->size())}};
  const auto ticket=imageCopy_->op.invocation;const auto revision=imageCopy_->op.clipboardRevision;const auto cancelled=imageCopy_->cancel;
  // Suppressed when the user changed the clipboard after acceptance, a later explicit copy took the
  // ticket, or the operation was cancelled before the copy reached the clipboard.
  // The copy queue asks this right before the native copy starts, one copy at a time: a yes
  // marks that copy as this operation's, so a cancel during its transfer can stop it.
  const auto allowed=[this,ticket,revision,cancelled]{return !cancelled->load()&&ticket!=0&&ticket==invocation_&&revision==source_.clipboardRevision();};
  const auto eligible=[this,id,allowed]{
   const bool yes=allowed();
   if(yes&&imageCopy_&&imageCopy_->op.id==id)imageCopy_->nativeCopy=true;
   return yes;
  };
  if(!allowed()){endImageCopy(id,"completed",{},"suppressed",facts);return;}
  CopyPayload copy;copy.kind="image";copy.encodedImage=std::move(*png);*png=QByteArray();
  deliverCopy(copy,[this,id,facts,cancelled](Error copied) {
   // A copy that already reached the clipboard is reported as copied, even after a late cancel.
   if(!copied)endImageCopy(id,"completed",{},"copied",facts);
   else if(cancelled->load())endImageCopy(id,"cancelled",{},"not_copied");
   else if(copied.code=="copy_suppressed")endImageCopy(id,"completed",{},"suppressed",facts);
   else endImageCopy(id,"failed",copied,"failed",facts);
  },eligible);
 });
}

void OperationService::endImageCopy(const QString& id,const QString& state,Error error,const QString& copyStatus,QJsonObject facts) {
 if(!imageCopy_||imageCopy_->op.id!=id)return;
 const auto op=std::move(imageCopy_->op);imageCopy_.reset();
 auto record=std::move(facts);
 record["operationId"]=id;record["action"]=op.action;record["state"]=state;record["copyStatus"]=copyStatus;record["created"]=op.created;
 if(error)record["error"]=error.toJson();
 imageCopyRecords_.insert(id,record);imageCopyOrder_.append(id);
 while(imageCopyOrder_.size()>imageCopyRecords)imageCopyRecords_.remove(imageCopyOrder_.takeFirst());
 if(selectingId_==id&&!preparedOwners_.contains(id))selectingId_.clear();
 clearObservation(id);emit changed(id);emit observationsChanged();
 QJsonObject fields{{"operationId",id},{"action",op.action},{"state",state},{"copyStatus",copyStatus}};
 if(error)fields["error"]=logging::errorFields(error);
 logging::write(logOperation(),state=="failed"?QtWarningMsg:QtInfoMsg,"Operation finished",fields);
 releaseActive(id);
 emit imageCopyFinished(id,record);
}

bool OperationService::inspectImageCopy(const QString& id,QJsonObject& record) const {
 if(imageCopy_&&imageCopy_->op.id==id){record={{"operationId",id},{"action",imageCopy_->op.action},{"state",imageCopy_->op.stateName()},{"copyStatus","pending"},{"created",imageCopy_->op.created}};return true;}
 const auto found=imageCopyRecords_.constFind(id);if(found==imageCopyRecords_.cend())return false;
 record=*found;return true;
}
}
