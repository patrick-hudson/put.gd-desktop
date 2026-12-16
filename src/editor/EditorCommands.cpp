#include "EditorCommands.h"
#include "core/StringsList.h"
#include "HighlightFilter.h"
#include <QFont>
#include <QFontMetrics>
#include <QRegularExpression>
#include <cmath>
#include "putgd/strings/editor.h"

namespace putgd::editor::Commands {
namespace {
const QHash<QString,Shape::Kind>& kinds(){
 static const QHash<QString,Shape::Kind> values{{"redact",Shape::Kind::Redact},{"blur",Shape::Kind::Blur},{"arrow",Shape::Kind::Arrow},
  {"rectangle",Shape::Kind::Rectangle},{"text",Shape::Kind::Text},{"highlight",Shape::Kind::Highlight},
  {"step",Shape::Kind::Step},{"pen",Shape::Kind::Pen},{"ellipse",Shape::Kind::Ellipse},{"line",Shape::Kind::Line}};
 return values;
}
bool integer(const QJsonValue& value,qint64 minimum,qint64 maximum,int& out){
 if(!value.isDouble())return false;
 const double number=value.toDouble();
 if(!std::isfinite(number)||std::floor(number)!=number||number<minimum||number>maximum)return false;
 out=int(number);return true;
}
QJsonArray rectJson(const QRect& r){return {r.x(),r.y(),r.width(),r.height()};}
QJsonArray pointJson(const QPoint& p){return {p.x(),p.y()};}
bool rectFrom(const QJsonValue& value,QRect& out){
 const auto a=value.toArray();int x=0,y=0,w=0,h=0;
 if(!value.isArray()||a.size()!=4||!integer(a[0],-1000000,1000000,x)||!integer(a[1],-1000000,1000000,y)||!integer(a[2],1,1000000,w)||!integer(a[3],1,1000000,h))return false;
 out=QRect(x,y,w,h);return true;
}
bool pointFrom(const QJsonValue& value,QPoint& out){
 const auto a=value.toArray();int x=0,y=0;
 if(!value.isArray()||a.size()!=2||!integer(a[0],-1000000,1000000,x)||!integer(a[1],-1000000,1000000,y))return false;
 out=QPoint(x,y);return true;
}
bool only(const QJsonObject& object,const QStringList& allowed){for(auto it=object.begin();it!=object.end();++it)if(!allowed.contains(it.key()))return false;return true;}
QRect textBox(const QPoint& at,const QString& text,const QString& family,int pixels){
 const QFontMetrics metrics(textFont(family,pixels));
 return QRect(at,QSize(metrics.horizontalAdvance(text)+1,metrics.height()));
}
struct Failure{QString code,message;};
// Fields absent from `object` keep the values already in `shape`.
bool shapeFrom(const QJsonObject& object,Shape& shape,const EditDocument& doc,bool creating,Failure& failure){
 const auto image=doc.imageRect();
 auto bad=[&](const QString& message){failure={"edit_command_invalid",message};return false;};
 if(!only(object,{"kind","rect","from","to","at","color","width","strength","style","fontPixels","font","text","snap","number","size","points"}))return bad(putgd::strings::editor::editor_commands::shape_has_unsupported_fields());
 if(creating){
  if(!kinds().contains(object["kind"].toString()))return bad(putgd::strings::editor::editor_commands::shape_kind_must_be_redact());
  shape.kind=kinds().value(object["kind"].toString());
  if(shape.kind==Shape::Kind::Redact)shape.color=Qt::black;
  if(shape.kind==Shape::Kind::Highlight)shape.color=QColor(250,204,21);
  if(shape.kind==Shape::Kind::Step){shape.number=doc.nextStepNumber();shape.rect=QRect(0,0,defaultStepPixels,defaultStepPixels);}
 }else if(object.contains("kind")&&kinds().value(object["kind"].toString(),Shape::Kind(-1))!=shape.kind)return bad(putgd::strings::editor::editor_commands::an_existing_shape_cannot_change());
 using Kind=Shape::Kind;
 const bool twoPoint=shape.twoPoint(),text=shape.kind==Kind::Text,step=shape.kind==Kind::Step,pen=shape.kind==Kind::Pen;
 if(object.contains("color")){
  static const QRegularExpression hex("^#[0-9A-Fa-f]{6}$");
  if(shape.kind==Kind::Redact||shape.kind==Kind::Blur)return bad(putgd::strings::editor::editor_commands::a_redaction_is_always_opaque());
  if(!hex.match(object["color"].toString()).hasMatch())return bad(putgd::strings::editor::editor_commands::color_must_be_rrggbb());
  shape.color=QColor(object["color"].toString());
 }
 if(object.contains("width")&&!integer(object["width"],1,64,shape.width))return bad(putgd::strings::editor::editor_commands::width_must_be_an_integer());
 if(object.contains("strength")&&!integer(object["strength"],EditDocument::minimumBlur,EditDocument::maximumBlur,shape.strength))return bad(putgd::strings::editor::editor_commands::blur_strength_must_be_an());
 if(object.contains("style")){
  if(shape.kind!=Kind::Blur||!object["style"].isString()||!QStringList{"blur","pixelate"}.contains(object["style"].toString()))return bad(putgd::strings::editor::editor_commands::style_applies_to_blurs_must());
  shape.pixelate=object["style"]=="pixelate";
 }
 if(object.contains("fontPixels")&&!integer(object["fontPixels"],minimumFontPixels,maximumFontPixels,shape.fontPixels))return bad(putgd::strings::editor::editor_commands::text_size_must_be_an());
 if(object.contains("font")){
  if(!text)return bad(putgd::strings::editor::editor_commands::only_text_shapes_have_a());
  const auto family=object["font"].toString();bool printable=object["font"].isString()&&family.size()<=maximumFontFamilyCharacters;
  for(const auto c:family)printable=printable&&c.isPrint();
  if(!printable)return bad(putgd::strings::editor::editor_commands::font_must_be_a_family());
  shape.fontFamily=family;
 }
 if(object.contains("text")){
  if(!text)return bad(putgd::strings::editor::editor_commands::only_text_shapes_have_text());
  const auto value=object["text"].toString();
  if(!object["text"].isString()||value.trimmed().isEmpty()||value.size()>EditDocument::maximumTextCharacters||value.contains('\n')||value.contains('\r'))return bad(putgd::strings::editor::editor_commands::text_must_be_one_nonempty());
  shape.text=value;
 }
 if((object.contains("number")||object.contains("size"))&&!step)return bad(putgd::strings::editor::editor_commands::only_steps_have_a_number());
 if(object.contains("number")&&!integer(object["number"],1,maximumStepNumber,shape.number))return bad(putgd::strings::editor::editor_commands::number_must_be_an_integer());
 if(object.contains("points")&&!pen)return bad(putgd::strings::editor::editor_commands::only_pen_strokes_have_points());
 const auto snap=object["snap"].toString();
 if(object.contains("snap")&&(shape.kind!=Kind::Highlight||!object["snap"].isString()||!QStringList{"none","text","word","line"}.contains(snap)))return bad(putgd::strings::editor::editor_commands::snap_applies_to_highlights_must());
 if(twoPoint){
  const bool arrow=shape.kind==Kind::Arrow;
  if(object.contains("rect")||object.contains("at"))return bad(arrow?putgd::strings::editor::editor_commands::arrows_use_from_and_to_points():putgd::strings::editor::editor_commands::lines_use_from_and_to_points());
  if(object.contains("from")&&!pointFrom(object["from"],shape.from))return bad(putgd::strings::editor::editor_commands::from_must_be_x_y());
  if(object.contains("to")&&!pointFrom(object["to"],shape.to))return bad(putgd::strings::editor::editor_commands::to_must_be_x_y());
  if(creating&&(!object.contains("from")||!object.contains("to")))return bad(arrow?putgd::strings::editor::editor_commands::arrows_need_from_and_to_points():putgd::strings::editor::editor_commands::lines_need_from_and_to_points());
  if(shape.from==shape.to)return bad(shape.kind==Kind::Arrow?putgd::strings::editor::editor_commands::arrow_points_must_differ():putgd::strings::editor::editor_commands::line_points_must_differ());
 }else if(text){
  if(object.contains("rect")||object.contains("from")||object.contains("to"))return bad(putgd::strings::editor::editor_commands::text_uses_an_at_point());
  QPoint at=shape.rect.topLeft();if(object.contains("at")&&!pointFrom(object["at"],at))return bad(putgd::strings::editor::editor_commands::at_must_be_x_y());
  if(creating&&(!object.contains("at")||!object.contains("text")))return bad(putgd::strings::editor::editor_commands::text_needs_at_text());
  shape.rect=textBox(at,shape.text,shape.fontFamily,shape.fontPixels);
 }else if(step){
  if(object.contains("rect")||object.contains("from")||object.contains("to"))return bad(putgd::strings::editor::editor_commands::a_step_uses_an_at());
  int size=shape.rect.width();if(object.contains("size")&&!integer(object["size"],minimumStepPixels,maximumStepPixels,size))return bad(putgd::strings::editor::editor_commands::size_must_be_an_integer());
  QPoint at=stepCentre(shape.rect);if(object.contains("at")&&!pointFrom(object["at"],at))return bad(putgd::strings::editor::editor_commands::at_must_be_x_y());
  if(creating&&!object.contains("at"))return bad(putgd::strings::editor::editor_commands::a_step_needs_at_x());
  // The centre stays put when only the size changes.
  shape.rect=QRect(at.x()-size/2,at.y()-size/2,size,size);
 }else if(pen){
  if(object.contains("rect")||object.contains("from")||object.contains("to")||object.contains("at"))return bad(putgd::strings::editor::editor_commands::a_pen_stroke_uses_points());
  if(object.contains("points")){
   const auto values=object["points"].toArray();
   if(!object["points"].isArray()||values.isEmpty()||values.size()>maximumPenPoints)return bad(putgd::strings::editor::editor_commands::points_must_be_1_to());
   QList<QPoint> points;points.reserve(values.size());
   for(const auto& value:values){QPoint p;if(!pointFrom(value,p))return bad(putgd::strings::editor::editor_commands::points_must_be_1_to());points.append(p);}
   shape.points=points;
  }else if(creating)return bad(putgd::strings::editor::editor_commands::a_pen_stroke_needs_points());
 }else{
  const bool pointSnap=snap=="word"||snap=="line";
  if(object.contains("from")||object.contains("to")||(object.contains("at")&&!pointSnap))return bad(putgd::strings::editor::editor_commands::box_shapes_use_rect());
  if(pointSnap&&object.contains("rect"))return bad(putgd::strings::editor::editor_commands::snap_word_line_takes_an());
  if(object.contains("rect")&&!rectFrom(object["rect"],shape.rect))return bad(putgd::strings::editor::editor_commands::rect_must_be_x_y());
  if(creating&&!object.contains("rect")&&!pointSnap)return bad(putgd::strings::editor::editor_commands::box_shapes_need_rect());
  if(pointSnap){
   QPoint at;if(!pointFrom(object["at"],at))return bad(putgd::strings::editor::editor_commands::snap_word_line_needs_at());
   if(!image.contains(at))return bad(putgd::strings::editor::editor_commands::at_lies_outside_the_image());
   const auto found=snap=="word"?highlight::wordAt(doc.base(),at,doc.redactionRects()):highlight::lineAt(doc.base(),at,doc.redactionRects());
   if(found.isNull())return bad(putgd::strings::editor::editor_commands::no_text_at_that_point());
   shape.rect=found;
  }else if(snap=="text")shape.rect=highlight::snapToText(doc.base(),shape.rect,doc.redactionRects());
 }
 const auto bounds=twoPoint||pen?shape.box().adjusted(0,0,1,1):shape.rect;
 if(!bounds.intersects(image))return bad(putgd::strings::editor::editor_commands::shape_lies_outside_the_image());
 // Redaction is clamped so its stored geometry equals the exported coverage.
 if(shape.kind==Kind::Redact||shape.kind==Kind::Blur)shape.rect=EditDocument::clampRect(shape.rect,image);
 return true;
}
// #1893: {op: style, enabled?, preset?, backdrop?, padding?, corners?, shadow?}. A preset sets
// its whole look (and turns the style on unless enabled says otherwise); the other fields then
// change single parts. Fields left out keep the document's current style.
bool styleFrom(const QJsonObject& command,CaptureStyle& style,Failure& failure){
 auto bad=[&](const QString& message){failure={"edit_command_invalid",message};return false;};
 if(!only(command,{"op","enabled","preset","backdrop","padding","corners","shadow"})||command.size()<2)return bad(putgd::strings::editor::editor_commands::style_needs_at_least_one());
 if(command.contains("preset")){
  QStringList ids;for(const auto& preset:CaptureStyle::presets())ids.append(preset.id);
  if(!ids.contains(command["preset"].toString()))return bad(putgd::strings::editor::editor_commands::preset_must_be(putgd::strings::list(ids,putgd::strings::Conjunction::None)));
  const bool enabled=style.enabled;style=CaptureStyle::preset(command["preset"].toString());
  if(!command.contains("enabled")&&!enabled)style.enabled=true;
 }
 auto merged=style.toJson();
 for(const auto* field:{"enabled","padding","corners","shadow"})if(command.contains(field))merged[field]=command[field];
 if(command.contains("backdrop")){
  // A partial backdrop keeps the colours already chosen.
  auto backdrop=merged["backdrop"].toObject();const auto given=command["backdrop"].toObject();
  if(!command["backdrop"].isObject())return bad(putgd::strings::editor::editor_commands::backdrop_must_be_an_object());
  for(auto it=given.begin();it!=given.end();++it)backdrop[it.key()]=it.value();
  if(given.contains("kind")&&given["kind"]!="picture"&&!given.contains("picture"))backdrop.remove("picture");
  merged["backdrop"]=backdrop;
 }
 if(const auto error=CaptureStyle::validate(merged,"style"))return bad(error.message);
 style=CaptureStyle::fromJson(merged);return true;
}
QJsonObject styleJson(const EditDocument& doc){
 auto result=doc.captureStyle().toJson();result["preset"]=doc.captureStyle().presetId();
 // A picture that can't be read is drawn as Graphite, as the capture path draws it.
 if(doc.captureStyle().enabled&&doc.captureStyle().backdrop=="picture"&&doc.stylePicture().isNull())result["pictureMissing"]=true;
 return result;
}
}

QString kindName(Shape::Kind kind){return kinds().key(kind);}

QJsonObject shapeJson(const Shape& shape){
 using Kind=Shape::Kind;
 QJsonObject result{{"id",double(shape.id)},{"kind",kindName(shape.kind)}};
 if(shape.twoPoint()){result["from"]=pointJson(shape.from);result["to"]=pointJson(shape.to);}
 else if(shape.kind==Kind::Pen){QJsonArray points;for(const auto& p:shape.points)points.append(pointJson(p));result["points"]=points;result["rect"]=rectJson(shape.box());}
 else result["rect"]=rectJson(shape.rect);
 if(shape.kind!=Kind::Redact&&shape.kind!=Kind::Blur)result["color"]=shape.color.name();
 if(shape.twoPoint()||shape.kind==Kind::Rectangle||shape.kind==Kind::Ellipse||shape.kind==Kind::Pen)result["width"]=shape.width;
 if(shape.kind==Kind::Blur){result["strength"]=shape.strength;result["style"]=shape.pixelate?"pixelate":"blur";}
 if(shape.kind==Kind::Step){result["number"]=shape.number;result["size"]=shape.rect.width();result["at"]=pointJson(stepCentre(shape.rect));}
 // Quick redact marks say which category suggested them; hand-drawn marks have no field (#1618).
 if(!shape.suggested.isEmpty())result["suggested"]=shape.suggested;
 if(shape.kind==Shape::Kind::Text){result["text"]=shape.text;result["fontPixels"]=shape.fontPixels;result["font"]=shape.fontFamily;result["at"]=pointJson(shape.rect.topLeft());}
 return result;
}

QJsonObject state(const EditDocument& doc){
 QJsonArray shapes;for(const auto& shape:doc.shapes())shapes.append(shapeJson(shape));
 return {{"width",doc.size().width()},{"height",doc.size().height()},{"crop",rectJson(doc.crop())},{"shapes",shapes},
  {"canUndo",doc.canUndo()},{"canRedo",doc.canRedo()},{"historyTruncated",doc.historyTruncated()},{"modified",doc.modified()},
  {"style",styleJson(doc)},{"exportSize",QJsonArray{doc.exportSize().width(),doc.exportSize().height()}}};
}

bool apply(EditDocument& doc,const QJsonArray& commands,QJsonArray& created,QString& code,QString& message,const QJsonObject& defaults){
 created={};
 if(commands.isEmpty()||commands.size()>maximumCommands){code="edit_command_invalid";message=putgd::strings::editor::editor_commands::supply_1_to_100_commands();return false;}
 // The base raster is implicitly shared; only geometry/history are copied.
 auto draft=doc;QJsonArray ids;Failure failure;
 for(qsizetype index=0;index<commands.size();++index){
  const auto command=commands[index].toObject();const auto op=command["op"].toString();
  auto stop=[&](const QString& c,const QString& m){code=c;message=putgd::strings::editor::editor_commands::command_index_value(index, m);return false;};
  if(!commands[index].isObject())return stop("edit_command_invalid",putgd::strings::editor::editor_commands::each_command_must_be_an());
  int shapeId=0;
  if(op=="add"){
   if(!only(command,{"op","shape"})||!command["shape"].isObject())return stop("edit_command_invalid",putgd::strings::editor::editor_commands::add_needs_only_a_shape());
   auto fields=command["shape"].toObject();
   const auto kind=fields["kind"].toString();
   const auto style=defaults[kind=="highlight"?QStringLiteral("highlighter"):kind].toObject();
   auto supply=[&](const QString& key,const QJsonValue& value){
    if(!value.isUndefined()&&!fields.contains(key))fields[key]=value;
   };
   supply("color",style["color"]);
   supply("font",style["font"]);
   if(style.contains("pixelate"))supply("style",style["pixelate"].toBool()?"pixelate":"blur");
   supply(kind=="blur"?"strength":kind=="text"?"fontPixels":kind=="step"?"size":"width",style["size"]);
   Shape shape;if(!shapeFrom(fields,shape,draft,true,failure))return stop(failure.code,failure.message);
   ids.append(double(draft.add(shape)));
  }else if(op=="update"){
   if(!only(command,{"op","shapeId","shape"})||!integer(command["shapeId"],1,INT_MAX,shapeId)||!command["shape"].isObject())return stop("edit_command_invalid",putgd::strings::editor::editor_commands::update_needs_shapeid_a_shape());
   const auto* current=draft.find(quint64(shapeId));if(!current)return stop("edit_shape_missing",putgd::strings::editor::editor_commands::no_shape_has_id());
   auto shape=*current;if(!shapeFrom(command["shape"].toObject(),shape,draft,false,failure))return stop(failure.code,failure.message);
   draft.replace(shape);
  }else if(op=="remove"){
   if(!only(command,{"op","shapeId"})||!integer(command["shapeId"],1,INT_MAX,shapeId))return stop("edit_command_invalid",putgd::strings::editor::editor_commands::remove_needs_shapeid());
   if(!draft.remove(quint64(shapeId)))return stop("edit_shape_missing",putgd::strings::editor::editor_commands::no_shape_has_id());
  }else if(op=="crop"){
   QRect rect;if(!only(command,{"op","rect"})||!rectFrom(command["rect"],rect))return stop("edit_command_invalid",putgd::strings::editor::editor_commands::crop_needs_rect_x_y());
   if(!rect.intersects(draft.imageRect()))return stop("edit_command_invalid",putgd::strings::editor::editor_commands::crop_lies_outside_the_image());
   draft.setCrop(rect);
  }else if(op=="resetCrop"){if(!only(command,{"op"}))return stop("edit_command_invalid",putgd::strings::editor::editor_commands::resetcrop_has_no_fields());draft.setCrop(draft.imageRect());}
  else if(op=="undo"||op=="redo"){
   const bool undo=op=="undo";
   if(!only(command,{"op"}))return stop("edit_command_invalid",undo?putgd::strings::editor::editor_commands::undo_has_no_fields():putgd::strings::editor::editor_commands::redo_has_no_fields());
   if(!(undo?draft.undo():draft.redo()))return stop("edit_history_empty",undo?putgd::strings::editor::editor_commands::nothing_to_undo():putgd::strings::editor::editor_commands::nothing_to_redo());
  }else if(op=="style"){
   auto style=draft.captureStyle();if(!styleFrom(command,style,failure))return stop(failure.code,failure.message);
   draft.setCaptureStyle(style);
  }else return stop("edit_command_invalid",putgd::strings::editor::editor_commands::op_must_be_add_update());
 }
 doc=std::move(draft);created=ids;return true;
}
}
