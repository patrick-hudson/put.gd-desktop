#include "GnomeProtocol.h"
#include "platform/Geometry.h"
#include "core/ImageFormat.h"
#include "core/ImageJob.h"
#include "core/SanitizedPng.h"
#include <QBuffer>
#include <QImageReader>
#include <QJsonArray>
#include <QUrl>
#include <QSet>
#include <cmath>
#include <limits>
#include "putgd/strings/platform.h"
namespace putgd::gnome {
namespace {
PayloadResult fail(const QString& code,const QString& message){return {{},{code,message,{}}};}
QRectF rect(const QJsonValue& value,bool& valid){
 const auto a=value.toArray();if(a.size()!=4){valid=false;return {};}
 for(const auto& v:a)if(!v.isDouble()||!std::isfinite(v.toDouble()))valid=false;
 QRectF r(a[0].toDouble(),a[1].toDouble(),a[2].toDouble(),a[3].toDouble());
 if(r.width()<=0||r.height()<=0||std::abs(r.x())>INT_MAX/4||std::abs(r.y())>INT_MAX/4||r.width()>INT_MAX/4||r.height()>INT_MAX/4)valid=false;
 return r;
}
PayloadResult image(const QByteArray& bytes,const ResourceLimits& limits){
 if(bytes.size()>limits.imageBytes)return fail("input_excessive",putgd::strings::platform::gnome_protocol::image_exceeds_the_size_limit());
 PayloadResult result;result.payload.kind="image";result.payload.mime="image/png";
 if(imageFormatHint(bytes)=="png"){
  // Qt 6.4.2 and 6.8.2 instantiate every installed image plugin for a named
  // format unless detection is off; the PNG signature was checked above.
  QBuffer buffer;buffer.setData(bytes);buffer.open(QIODevice::ReadOnly);QImageReader reader(&buffer,"png");reader.setAutoDetectImageFormat(false);const auto size=reader.size();
  if(!size.isValid())return fail("source_unsupported",putgd::strings::platform::gnome_protocol::couldnt_decode_the_image_from());
  const qint64 pixels=qint64(size.width())*size.height();
  if(pixels>limits.imagePixels||pixels>limits.imageBytes/4)return fail("input_excessive",putgd::strings::platform::gnome_protocol::image_dimensions_exceed_the_size());
  result.payload.image=reader.read();
 }else{
  // Other formats need Qt's image plugins; the transient image job decodes
  // them so the Core resident never instantiates those codecs.
  Error error;result.payload.image=ImageJob().decode(bytes,limits,error);if(error)return {{},error};
 }
 if(result.payload.image.isNull())return fail("source_unsupported",putgd::strings::platform::gnome_protocol::couldnt_decode_the_image_from());
 return result;
}
}
PayloadResult decodeTransfer(const QJsonObject& metadata,const QByteArray& bytes,const QString& requestId,const ResourceLimits& limits) {
 const auto length=metadata["bytes"];
 if(metadata["version"].toInt()!=protocolVersion||requestId.isEmpty()||metadata["requestId"].toString()!=requestId||!length.isDouble()||length.toDouble()!=bytes.size())return fail("bridge_protocol",putgd::strings::platform::gnome_protocol::gnome_transfer_identity_version_length());
 const auto mime=metadata["mime"].toString();
 if(mime=="application/x-putgd-capture"){
  if(bytes.size()>limits.imageBytes)return fail("input_excessive",putgd::strings::platform::gnome_protocol::captured_image_exceeds_the_size());
  const auto entries=metadata["frames"].toArray();if(entries.isEmpty()||entries.size()>64)return fail("bridge_protocol",putgd::strings::platform::gnome_protocol::gnome_capture_frame_count_is());
  QList<CaptureFrame> frames;QSet<QString> identities;qint64 offset=0,pixels=0;bool valid=true;
  QByteArray singleFrameBytes;
  for(const auto& value:entries){
   const auto entry=value.toObject();const auto lengthValue=entry["length"].toDouble(-1);const auto start=entry["offset"].toDouble(-1);
   if(!entry["length"].isDouble()||!entry["offset"].isDouble()||start!=offset||lengthValue<=0||std::floor(lengthValue)!=lengthValue||lengthValue>bytes.size()-offset)return fail("bridge_protocol",putgd::strings::platform::gnome_protocol::gnome_capture_byte_segments_are());
   CaptureFrame frame;frame.identity=entry["identity"].toString();frame.logicalRect=rect(entry["logical"],valid);const auto native=rect(entry["native"],valid);
   if(!valid||native.x()!=std::floor(native.x())||native.y()!=std::floor(native.y())||native.width()!=std::floor(native.width())||native.height()!=std::floor(native.height()))return fail("bridge_protocol",putgd::strings::platform::gnome_protocol::gnome_capture_rectangles_are_invalid());
   frame.nativeRect=native.toRect();frame.density=entry["density"].toDouble(0);frame.rotation=entry["rotation"].toInt(-1);
   if(frame.identity.isEmpty()||identities.contains(frame.identity)||!std::isfinite(frame.density)||frame.density<=0||frame.density>16||!(frame.rotation==0||frame.rotation==90||frame.rotation==180||frame.rotation==270))return fail("bridge_protocol",putgd::strings::platform::gnome_protocol::gnome_capture_identity_density_orientation());
   const qint64 count=qint64(frame.nativeRect.width())*frame.nativeRect.height();
   if(count>limits.imagePixels-pixels||count>limits.imageBytes/4-pixels)return fail("input_excessive",putgd::strings::platform::gnome_protocol::captured_display_frames_exceed_the());
   pixels+=count;
   const auto segment=bytes.mid(offset,qint64(lengthValue));
   auto decoded=image(segment,limits);if(decoded.error)return decoded;
   if(entries.size()==1)singleFrameBytes=segment;
   frame.pixels=std::move(decoded.payload.image);if(frame.pixels.size()!=frame.nativeRect.size())return fail("bridge_protocol",putgd::strings::platform::gnome_protocol::gnome_decoded_dimensions_not_match());
   identities.insert(frame.identity);frames.append(std::move(frame));offset+=qint64(lengthValue);
  }
  const auto selection=rect(metadata["selection"],valid);if(!valid||offset!=bytes.size())return fail("bridge_protocol",putgd::strings::platform::gnome_protocol::gnome_selection_transfer_coverage_is());
  PayloadResult result;result.payload.kind="image";result.payload.mime="image/png";result.payload.image=composeFrames(frames,selection,std::min(limits.imagePixels,limits.imageBytes/4),result.error);
  if(!result.error&&frames.size()==1&&frames[0].logicalRect==selection&&result.payload.image.size()==frames[0].pixels.size()){
   result.payload.encodedPng=sanitizePngBytes(singleFrameBytes,result.payload.image);
  }
  return result;
 }
 if(mime.startsWith("image/"))return image(bytes,limits);
 if(mime=="text/uri-list"){
  // URI-list bytes contain only references; the shared artifact service validates
  // every referenced local file before publishing the acquired batch.
  if(bytes.size()>limits.clipboardTextBytes)return fail("input_excessive",putgd::strings::platform::failure::clipboard_file_count());
  QMimeData data;QList<QUrl> urls;for(auto line:bytes.split('\n')){line=line.trimmed();if(!line.isEmpty()&&!line.startsWith('#'))urls.append(QUrl::fromEncoded(line,QUrl::StrictMode));}
  data.setUrls(urls);return ClipboardPayload::fromMime(data,limits);
 }
 if(mime=="text/plain"||mime=="text/plain;charset=utf-8"||mime=="UTF8_STRING"){
  if(bytes.isEmpty())return fail("source_unsupported",putgd::strings::platform::gnome_protocol::gnome_clipboard_is_empty());
  if(bytes.size()>limits.clipboardTextBytes)return fail("input_excessive",putgd::strings::platform::failure::clipboard_text_limit());
  PayloadResult result;result.payload.kind="text";result.payload.mime="text/plain";result.payload.bytes=bytes;return result;
 }
 return fail("source_unsupported",putgd::strings::platform::gnome_protocol::gnome_clipboard_mime_type_is());
}
}
