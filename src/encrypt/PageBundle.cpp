#include "PageBundle.h"
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>
#include <cmath>
#include "putgd/strings/encrypt.h"
namespace putgd::encrypt {
namespace {
Error damaged(const QString& rule) {return {"page_damaged",putgd::strings::encrypt::page_bundle::album_is_damaged(),{{"rule",rule}}};}
bool control(QChar c) {return c.unicode()<0x20||c.unicode()==0x7f;}
// A JSON string: quotes, backslashes and control characters escaped, everything else as UTF-8.
void appendString(QByteArray& out,const QString& text) {
 QString escaped;escaped.reserve(text.size()+2);escaped+='"';
 for(const QChar c:text) {
  switch(c.unicode()) {
   case '"':escaped+=QLatin1String("\\\"");break;
   case '\\':escaped+=QLatin1String("\\\\");break;
   case '\b':escaped+=QLatin1String("\\b");break;
   case '\f':escaped+=QLatin1String("\\f");break;
   case '\n':escaped+=QLatin1String("\\n");break;
   case '\r':escaped+=QLatin1String("\\r");break;
   case '\t':escaped+=QLatin1String("\\t");break;
   default:
    if(c.unicode()<0x20)escaped+=QLatin1String("\\u00")+QString::number(c.unicode(),16).rightJustified(2,'0');
    else escaped+=c;
  }
 }
 escaped+='"';
 // Converted as a whole, so surrogate pairs stay one character.
 out+=escaped.toUtf8();
}
bool wholeNumber(const QJsonValue& value,double low,double high) {
 if(!value.isDouble())return false;const double number=value.toDouble();
 return number>=low&&number<=high&&number==std::floor(number);
}
}
QString pageItemName(QString name) {
 for(auto& c:name)if(control(c)||c=='/'||c=='\\')c='_';
 if(name.size()>maximumPageItemName){name.truncate(maximumPageItemName);if(name.back().isHighSurrogate())name.chop(1);}
 return name;
}
QString pageTitle(QString title) {
 for(auto& c:title)if(control(c))c=' ';
 if(title.size()>maximumPageTitle){title.truncate(maximumPageTitle);if(title.back().isHighSurrogate())title.chop(1);}
 return title;
}
QString pageMetaName(const QString& title) {return title.isEmpty()?putgd::strings::encrypt::page_bundle::put_gd_album():title;}
Error checkPageManifest(const PageManifest& manifest) {
 // A lone surrogate has no UTF-8 form: the page would show a replacement character instead of the text.
 if(manifest.title.size()>maximumPageTitle||!manifest.title.isValidUtf16())return damaged("title");
 for(const QChar c:manifest.title)if(control(c))return damaged("title");
 if(manifest.items.isEmpty()||manifest.items.size()>maximumPageItems)return damaged("items");
 for(const auto& item:manifest.items) {
  if(item.name.isEmpty()||pageItemName(item.name)!=item.name||!item.name.isValidUtf16())return damaged("name");
  if(item.type.size()>maximumPageItemType||!item.type.isValidUtf16())return damaged("type");
  if(item.size<0||item.size>pageLimit)return damaged("size");
  if(item.caption.size()>maximumPageCaption||!item.caption.isValidUtf16())return damaged("caption");
 }
 return {};
}
QByteArray encodePageManifest(const PageManifest& manifest) {
 QByteArray out="{\"v\":1,\"title\":";appendString(out,manifest.title);out+=",\"items\":[";
 for(qsizetype i=0;i<manifest.items.size();++i) {
  const auto& item=manifest.items[i];
  if(i)out+=',';
  out+="{\"name\":";appendString(out,item.name);out+=",\"type\":";appendString(out,item.type);
  out+=",\"size\":"+QByteArray::number(item.size)+",\"caption\":";appendString(out,item.caption);out+='}';
 }
 out+="]}";
 return out;
}
Error decodePageManifest(const QByteArray& json,PageManifest& manifest) {
 if(json.size()>maximumManifestBytes)return damaged("manifest");
 QJsonParseError error;const auto document=QJsonDocument::fromJson(json,&error);
 if(error.error!=QJsonParseError::NoError||!document.isObject())return damaged("manifest");
 const auto object=document.object();
 if(object.size()!=3||!wholeNumber(object.value("v"),1,1)||!object.value("title").isString()||!object.value("items").isArray())return damaged("manifest");
 PageManifest read;read.title=object.value("title").toString();
 const auto items=object.value("items").toArray();
 for(const auto entry:items) {
  if(!entry.isObject())return damaged("items");
  const auto item=entry.toObject();
  if(item.size()!=4||!item.value("name").isString()||!item.value("type").isString()||!item.value("caption").isString()||!wholeNumber(item.value("size"),0,double(pageLimit)))return damaged("items");
  read.items.append({item.value("name").toString(),item.value("type").toString(),qint64(item.value("size").toDouble()),item.value("caption").toString()});
 }
 if(auto e=checkPageManifest(read))return e;
 // One manifest, one byte form: anything else (key order, spacing, escapes, duplicate keys) isn't put.gd's.
 if(encodePageManifest(read)!=json)return damaged("manifest");
 manifest=read;return {};
}
qint64 pageBundleBytes(qint64 manifestBytes,const QList<qint64>& itemSizes) {
 qint64 total=4+manifestBytes;for(const auto size:itemSizes)total+=size;return total;
}
QByteArray pageBundleHead(const QByteArray& manifest) {
 QByteArray out(4,'\0');qToBigEndian(quint32(manifest.size()),out.data());return out+manifest;
}
Error readPageBundleHead(QIODevice& input,qint64 bundleBytes,PageManifest& manifest) {
 if(bundleBytes<4||bundleBytes>pageLimit)return damaged("bundle");
 const auto word=input.read(4);if(word.size()!=4)return damaged("bundle");
 const qint64 length=qFromBigEndian<quint32>(word.constData());
 if(length>maximumManifestBytes||4+length>bundleBytes)return damaged("manifest");
 const auto json=input.read(length);if(json.size()!=length)return damaged("manifest");
 PageManifest read;if(auto e=decodePageManifest(json,read))return e;
 QList<qint64> sizes;for(const auto& item:read.items)sizes.append(item.size);
 if(pageBundleBytes(length,sizes)!=bundleBytes)return damaged("sizes");
 manifest=read;return {};
}
}
