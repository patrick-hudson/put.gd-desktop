#pragma once
#include <algorithm>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStringList>

namespace putgd::annotationDefaults {
// Both helpers accept the same drawing tools. Fonts and pixelation are photo-only.
inline const QStringList tools{"step","arrow","line","rectangle","ellipse","pen","highlighter","text","blur"};
inline int minimum(const QString& tool){return tool=="step"?16:tool=="text"?8:tool=="blur"?2:1;}
inline int maximum(const QString& tool){return tool=="step"?256:tool=="text"?200:tool=="blur"?64:32;}
inline int initialSize(const QString& tool,bool video){
 return tool=="step"?40:tool=="text"?28:tool=="blur"?(video?16:12):4;
}
inline QString initialColor(const QString& tool){
 return tool=="highlighter"?QStringLiteral("#facc15"):QStringLiteral("#dc2626");
}
inline bool validEditor(const QJsonValue& value,bool video){
 if(!value.isObject())return false;
 static const QRegularExpression rgb(QStringLiteral("^#[0-9a-fA-F]{6}\\z"));
 const auto editor=value.toObject();
 for(auto i=editor.begin();i!=editor.end();++i){
  const auto tool=i.key();
  if(!tools.contains(tool)||!i.value().isObject())return false;
  auto fields=i.value().toObject();
  if(tool!="blur"&&fields.contains("color")&&!rgb.match(fields.take("color").toString()).hasMatch())return false;
  if(tool!="highlighter"&&fields.contains("size")){
   const int size=fields.take("size").toInt(-1);
   if(size<minimum(tool)||size>maximum(tool))return false;
  }
  if(!video&&tool=="text"&&fields.contains("font")){
   const auto font=fields.take("font").toString();
   if(font.trimmed().isEmpty()||font.size()>100||!std::all_of(font.cbegin(),font.cend(),[](QChar c){return c.isPrint();}))return false;
  }
  if(!video&&tool=="blur"&&fields.contains("pixelate")&&!fields.take("pixelate").isBool())return false;
  if(!fields.isEmpty())return false;
 }
 return true;
}
inline bool valid(const QJsonValue& value){
 if(value.isUndefined())return true;
 if(!value.isObject())return false;
 auto settings=value.toObject();
 for(const auto& key:{QStringLiteral("photo"),QStringLiteral("video")})
  if(settings.contains(key)&&!validEditor(settings.take(key),key=="video"))return false;
 return settings.isEmpty();
}
// A step's rectangle already determines its diameter. Explicit fields, even
// invalid ones, must reach validation unchanged.
inline void supplyVideoFields(QJsonObject& mask,const QJsonObject& profile){
 const auto kind=mask.value("kind").toString("blur");
 const auto style=profile[kind].toObject();
 if(kind=="blur"){
  if(!mask.contains("strength")&&style.contains("size"))mask["strength"]=style["size"];
 }else if(kind!="solid"){
  if(!mask.contains("color")&&style.contains("color"))mask["color"]=style["color"];
  if(kind!="step"&&kind!="highlighter"&&!mask.contains("size")&&style.contains("size"))mask["size"]=style["size"];
 }
}
// Copy resolved values so different factory defaults (blur strength) also mirror.
// Keep destination-only choices, including photo font and pixelation.
inline void mirror(QJsonObject& settings,bool toVideo){
 const auto from=settings.value(toVideo?"photo":"video").toObject();
 const QString key=toVideo?"video":"photo";
 auto dest=settings[key].toObject();
 for(const auto& tool:tools){
  const auto src=from[tool].toObject();
  auto item=dest[tool].toObject();
  if(tool!="blur")item["color"]=src["color"].toString(initialColor(tool));
  if(tool!="highlighter")item["size"]=src["size"].toInt(initialSize(tool,!toVideo));
  dest[tool]=item;
 }
 settings[key]=dest;
}
}
