#include "SanitizedPng.h"
#include <QSet>
#include <array>
#include "putgd/strings/core.h"
namespace putgd {
namespace {
const std::array<quint32,256>& crcTable(){
 static const auto table=[]{std::array<quint32,256> values{};for(quint32 n=0;n<256;++n){quint32 c=n;for(int k=0;k<8;++k)c=(c&1)?0xedb88320U^(c>>1):c>>1;values[n]=c;}return values;}();
 return table;
}
quint32 crc(const char* data,qsizetype size){
 quint32 c=0xffffffffU;const auto& table=crcTable();
 for(qsizetype i=0;i<size;++i)c=table[(c^quint8(data[i]))&0xff]^(c>>8);
 return c^0xffffffffU;
}
quint32 be32(const char* p){return (quint32(quint8(p[0]))<<24)|(quint32(quint8(p[1]))<<16)|(quint32(quint8(p[2]))<<8)|quint32(quint8(p[3]));}
Error rejected(){return {"edit_output_invalid",putgd::strings::core::validation::unsanitized_image(),{}};}
}
Error inspectSanitizedPng(const QByteArray& png,QSize* size){
 static const QByteArray signature=QByteArray::fromHex("89504e470d0a1a0a");
 static const QSet<QByteArray> allowed{"IHDR","PLTE","tRNS","gAMA","cHRM","sRGB","pHYs","IDAT","IEND"};
 static const QSet<QByteArray> single{"IHDR","PLTE","tRNS","gAMA","cHRM","sRGB","pHYs"};
 if(!png.startsWith(signature))return rejected();
 qsizetype offset=signature.size();QSet<QByteArray> seen;bool ended=false,data=false,dataClosed=false;quint32 width=0,height=0;
 while(offset<png.size()){
  if(ended||png.size()-offset<12)return rejected();
  const auto length=be32(png.constData()+offset);
  if(length>0x7fffffffU||qint64(length)>qint64(png.size()-offset-12))return rejected();
  const auto type=png.mid(offset+4,4);
  for(const char c:type)if(!((c>='A'&&c<='Z')||(c>='a'&&c<='z')))return rejected();
  if(!allowed.contains(type))return rejected();
  if(crc(png.constData()+offset+4,qsizetype(length)+4)!=be32(png.constData()+offset+8+length))return rejected();
  if(seen.isEmpty()&&type!="IHDR")return rejected();
  if(single.contains(type)&&seen.contains(type))return rejected();
  if(type=="IHDR"){
   if(length!=13)return rejected();
   width=be32(png.constData()+offset+8);height=be32(png.constData()+offset+12);
   if(width<1||height<1||width>0x7fffffffU||height>0x7fffffffU)return rejected();
  }else if(type=="IDAT"){if(dataClosed)return rejected();data=true;}
  else{if(data)dataClosed=true;if(type=="IEND"){if(length!=0||!data)return rejected();ended=true;}}
  seen.insert(type);offset+=12+qsizetype(length);
 }
 if(!ended)return rejected();
 if(size)*size=QSize(int(width),int(height));
 return {};
}
QByteArray sanitizePngBytes(const QByteArray& png,const QImage& decoded){
 static const QByteArray signature=QByteArray::fromHex("89504e470d0a1a0a");
 if(!png.startsWith(signature)||decoded.isNull()||decoded.width()<1||decoded.height()<1)return {};
 QByteArray out;out.reserve(png.size());out.append(signature);
 qsizetype offset=signature.size();
 bool seenIhdr=false,data=false,dataClosed=false,ended=false;
 quint8 colorType=0;
 while(offset<png.size()){
  if(ended||png.size()-offset<12)return {};
  const auto length=be32(png.constData()+offset);
  if(length>0x7fffffffU||qint64(length)>qint64(png.size()-offset-12))return {};
  const auto type=png.mid(offset+4,4);
  for(const char c:type)if(!((c>='A'&&c<='Z')||(c>='a'&&c<='z')))return {};
  if(crc(png.constData()+offset+4,qsizetype(length)+4)!=be32(png.constData()+offset+8+length))return {};
  const qsizetype chunkBytes=12+qsizetype(length);
  if(!seenIhdr){
   if(type!="IHDR"||length!=13)return {};
   const auto* ihdr=reinterpret_cast<const quint8*>(png.constData()+offset+8);
   const quint32 width=be32(png.constData()+offset+8),height=be32(png.constData()+offset+12);
   const quint8 bitDepth=ihdr[8];colorType=ihdr[9];
   const quint8 compression=ihdr[10],filter=ihdr[11],interlace=ihdr[12];
   if(width!=quint32(decoded.width())||height!=quint32(decoded.height())||bitDepth!=8||(colorType!=2&&colorType!=6)||compression!=0||filter!=0||interlace!=0)return {};
   seenIhdr=true;out.append(png.constData()+offset,chunkBytes);
  }else if(type=="IHDR"){
   return {};
  }else if(type=="IDAT"){
   if(dataClosed)return {};
   data=true;out.append(png.constData()+offset,chunkBytes);
  }else if(type=="IEND"){
   if(length!=0||!data)return {};
   ended=true;out.append(png.constData()+offset,chunkBytes);
  }else{
   // Reject unexpected critical chunks (e.g. PLTE); drop all ancillary/metadata chunks.
   if((quint8(type[0])&0x20U)==0)return {};
   if(data)dataClosed=true;
  }
  offset+=chunkBytes;
 }
 if(!ended||offset!=png.size())return {};
 if(colorType==2){
  if(decoded.hasAlphaChannel())return {};
 }else if(colorType==6){
  // Inspect only straight-alpha buffers so premultiplication cannot mask non-zero RGB under alpha == 0.
  if(decoded.format()==QImage::Format_ARGB32){
   for(int y=0;y<decoded.height();++y){
    const auto* row=reinterpret_cast<const QRgb*>(decoded.constScanLine(y));
    for(int x=0;x<decoded.width();++x)if(qAlpha(row[x])==0&&(row[x]&0x00ffffffU)!=0)return {};
   }
  }else if(decoded.format()==QImage::Format_RGBA8888){
   for(int y=0;y<decoded.height();++y){
    const auto* row=decoded.constScanLine(y);
    for(int x=0;x<decoded.width();++x){
     const auto* px=row+x*4;
     if(px[3]==0&&(px[0]|px[1]|px[2])!=0)return {};
    }
   }
  }else return {};
 }
 QSize verified;
 if(inspectSanitizedPng(out,&verified)||verified!=decoded.size())return {};
 return out;
}
}
