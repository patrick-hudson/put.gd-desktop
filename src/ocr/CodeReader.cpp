#include "CodeReader.h"
#include "core/TextJobProtocol.h"
#include <QStringDecoder>
#include <ZXing/ReadBarcode.h>
#include <algorithm>
#include <string>
#include <vector>

namespace putgd::ocr {
namespace {
// ZXing 2.x names the formats QRCode, MicroQRCode, DataMatrix and Aztec; 3.x
// returns a variant ("QR Code Model 2", "Aztec Code") with a spaced name. Only
// ReadBarcodes(ImageView, ReaderOptions) and the inferred result type are used,
// the same in 2.2.1, 2.3.0 and 3.1.1. rMQR, which 3.x reads as a QR variant,
// is not one of the four formats and is left out.
QString formatName(const std::string& name){
 if(name=="QRCode"||name=="QR Code"||name=="QR Code Model 1"||name=="QR Code Model 2")return QStringLiteral("QRCode");
 if(name=="MicroQRCode"||name=="Micro QR Code")return QStringLiteral("MicroQRCode");
 if(name=="DataMatrix"||name=="Data Matrix")return QStringLiteral("DataMatrix");
 if(name=="Aztec"||name=="Aztec Code"||name=="Aztec Rune")return QStringLiteral("Aztec");
 return {};
}
// Strict UTF-8: false for any malformed sequence, overlong form or surrogate.
bool decodeUtf8(const QByteArray& bytes,QString& text){
 QStringDecoder decoder(QStringDecoder::Utf8,QStringDecoder::Flag::Stateless);
 QString decoded=decoder.decode(bytes);
 if(decoder.hasError())return false;
 text=std::move(decoded);return true;
}
// ZXing looks at every three finder-like marks of a picture together, so its time grows with the cube of how many a page of
// small print happens to hold: a 4K page took 5 s and a 24 megapixel one over a minute (#2876). Above this many pixels
// it gets the page in tiles.
constexpr qint64 wholePixels=2500000;
constexpr int tileSide=1280,tileOverlap=320;
struct Found { Code code;std::string bytes; };
QRect bounds(const Quad& q){
 const auto [left,right]=std::minmax({q[0].x(),q[1].x(),q[2].x(),q[3].x()});const auto [top,bottom]=std::minmax({q[0].y(),q[1].y(),q[2].y(),q[3].y()});
 return {QPoint(left,top),QPoint(right,bottom)};
}
// Tiles overlap, and a code can be read at two sizes.
bool sameCode(const Found& a,const Found& b){
 if(a.code.format!=b.code.format||a.bytes!=b.bytes)return false;
 const auto area=[](const QRect& r){return qint64(r.width())*r.height();};const auto x=bounds(a.code.quad),y=bounds(b.code.quad),both=x&y;
 return !both.isEmpty()&&area(both)*2>=std::min(area(x),area(y));
}
// The codes in one piece of a page, whose top left corner is at ORIGIN and whose pixels are SCALE pixels of the page wide.
void search(const ZXing::ImageView& view,QSize page,QPoint origin,int scale,QList<Found>& found){
 ZXing::ReaderOptions options;
 options.setFormats(ZXing::BarcodeFormat::QRCode|ZXing::BarcodeFormat::MicroQRCode|ZXing::BarcodeFormat::DataMatrix|ZXing::BarcodeFormat::Aztec);
 options.setTryHarder(true);options.setTryRotate(true);options.setTryInvert(true);options.setTryDownscale(true);
 options.setMaxNumberOfSymbols(255);
 const auto results=ZXing::ReadBarcodes(view,options);
 for(const auto& result:results){
  if(!result.isValid())continue;
  Code code;code.format=formatName(ZXing::ToString(result.format()));
  if(code.format.isEmpty())continue;
  const auto& bytes=result.bytes();code.length=qsizetype(bytes.size());
  const auto position=result.position();
  // ZXing works the corners out, so one can lie past the edge. The contract refuses a corner outside the page.
  const auto onPage=[&](const auto& p){
   const auto at=origin+QPoint(p.x,p.y)*scale;
   return QPoint(std::clamp(at.x(),0,page.width()),std::clamp(at.y(),0,page.height()));
  };
  code.quad={onPage(position.topLeft()),onPage(position.topRight()),onPage(position.bottomRight()),onPage(position.bottomLeft())};
  std::string raw(reinterpret_cast<const char*>(bytes.data()),bytes.size());
  Found now{std::move(code),std::move(raw)};
  if(std::any_of(found.begin(),found.end(),[&](const Found& f){return sameCode(f,now);}))continue;
  // Text only when ZXing found text and its rendering is valid UTF-8;
  // anything else is binary and reported by length alone.
  const auto type=result.contentType();
  if(type==ZXing::ContentType::Text||type==ZXing::ContentType::GS1||type==ZXing::ContentType::ISO15434){
   const auto text=result.text();QString decoded;
   if(decodeUtf8(QByteArray(text.data(),qsizetype(text.size())),decoded)){
    now.code.content=textjob::sanitizeCodeContent(decoded);now.code.text=!now.code.content.isEmpty();
   }
  }
  found.append(std::move(now));
 }
}
// False when END came first.
bool searchTiles(const uint8_t* data,int width,int height,int stride,QSize page,int scale,std::chrono::steady_clock::time_point end,QList<Found>& found){
 for(int top=0;;top+=tileSide-tileOverlap){
  const int rows=std::min(tileSide,height-top);
  for(int left=0;;left+=tileSide-tileOverlap){
   if(std::chrono::steady_clock::now()>=end)return false;
   const int columns=std::min(tileSide,width-left);
   search({data+qsizetype(top)*stride+left,columns,rows,ZXing::ImageFormat::Lum,stride},page,QPoint(left,top)*scale,scale,found);
   if(left+tileSide>=width)break;
  }
  if(top+tileSide>=height)return true;
 }
}
}
QList<Code> readCodes(const GreyView& image,std::chrono::steady_clock::time_point end,bool& cut){
 QList<Code> codes;QList<Found> found;const QSize size(image.width,image.height);cut=false;
 if(!image.valid())return codes;
 if(qint64(image.width)*image.height<wholePixels)search({image.data,image.width,image.height,ZXing::ImageFormat::Lum,image.stride},size,{},1,found);
 else{
  // A code larger than the overlap can lie across tiles. It is whole in a tile of the page at half the size, or at half
  // of that, down to the size where the page is one tile.
  cut=!searchTiles(image.data,image.width,image.height,image.stride,size,1,end,found);
  std::vector<uint8_t> page;const uint8_t* from=image.data;int width=image.width,height=image.height,stride=image.stride;
  for(int scale=2;!cut&&(width>tileSide||height>tileSide)&&width>1&&height>1;scale*=2){
   const int w=width/2,h=height/2;std::vector<uint8_t> half(size_t(w)*size_t(h));
   for(int y=0;y<h;++y){
    const uint8_t* a=from+qsizetype(2*y)*stride;const uint8_t* b=a+stride;auto* out=half.data()+size_t(y)*size_t(w);
    for(int x=0;x<w;++x)out[x]=uint8_t((a[2*x]+a[2*x+1]+b[2*x]+b[2*x+1]+2)/4);
   }
   page=std::move(half);from=page.data();width=stride=w;height=h;
   cut=!searchTiles(from,width,height,stride,size,scale,end,found);
  }
 }
 for(auto& f:found)codes.append(std::move(f.code));
 std::stable_sort(codes.begin(),codes.end(),[](const Code& a,const Code& b){
  const auto ca=a.centre(),cb=b.centre();return ca.y()!=cb.y()?ca.y()<cb.y():ca.x()<cb.x();
 });
 return codes;
}
}
