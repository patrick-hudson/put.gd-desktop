#include "TextJobProtocol.h"
#include "PaddleModelManifest.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLocale>
#include <QRegularExpression>
#include <QTextBoundaryFinder>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>
#include "core/StringsList.h"
#include "putgd/strings/core.h"

namespace putgd {
QPoint TextCode::centre() const {
 if(quad.isEmpty())return {};
 qint64 x=0,y=0;for(const auto& point:quad){x+=point.x();y+=point.y();}
 return {int(x/quad.size()),int(y/quad.size())};
}
int TextResult::textCodes() const {return int(std::count_if(codes.begin(),codes.end(),[](const TextCode& code){return !code.binary&&!code.text.isEmpty();}));}
namespace textjob {
namespace {
QString decimal(qint64 value){return QString::number(value);}
// A canonical nonnegative decimal string, as the image worker's descriptors are.
bool number(const QJsonValue& value,qint64& out){bool ok=false;if(!value.isString())return false;out=value.toString().toLongLong(&ok);return ok&&out>=0&&QString::number(out)==value.toString();}
bool integer(const QJsonValue& value,qint64 minimum,qint64 maximum,qint64& out){if(!value.isDouble())return false;const double number=value.toDouble();out=value.toInteger();return number==double(out)&&out>=minimum&&out<=maximum;}
bool keys(const QJsonObject& object,const QStringList& names){if(object.size()!=names.size())return false;for(const auto& name:names)if(!object.contains(name))return false;return true;}
QJsonObject limits(){return {{"outputBytes",decimal(maximumOutputBytes)},{"textBytes",decimal(maximumTextBytes)},{"words",decimal(maximumWords)},{"wordBytes",decimal(maximumWordBytes)},{"codes",decimal(maximumCodes)},{"codeBytes",decimal(maximumCodeBytes)}};}
QJsonArray strings(const QStringList& values){QJsonArray array;for(const auto& value:values)array.append(value);return array;}
bool languageList(const QJsonValue& value,int minimum,QStringList& out){
 out.clear();if(!value.isArray()||value.toArray().size()<minimum||value.toArray().size()>maximumLanguages)return false;
 for(const auto& entry:value.toArray()){if(!entry.isString()||!validLanguage(entry.toString())||out.contains(entry.toString()))return false;out.append(entry.toString());}
 return true;
}
// The longest prefix of at most `bytes` UTF-8 bytes that ends on a code point.
QString cutUtf8(const QString& text,qint64 bytes,bool& cut){
 if(text.toUtf8().size()<=bytes)return text;
 cut=true;qsizetype low=0,high=text.size();
 while(low<high){const auto middle=(low+high+1)/2;if(text.left(middle).toUtf8().size()<=bytes)low=middle;else high=middle-1;}
 if(low>0&&text.at(low-1).isHighSurrogate())--low;
 return text.left(low);
}
QJsonObject wordJson(const TextWord& word){
 QJsonObject out{{"text",word.text},{"rect",QJsonArray{word.rect.x(),word.rect.y(),word.rect.width(),word.rect.height()}},{"confidence",word.confidence}};
 if(word.second)out["second"]=true;
 return out;
}
QJsonObject codeJson(const TextCode& code){
 QJsonArray quad;for(const auto& point:code.quad)quad.append(QJsonArray{point.x(),point.y()});
 QJsonObject object{{"format",code.format},{"kind",code.binary?"binary":"text"},{"length",double(code.length)},{"quad",quad}};
 if(!code.binary)object["text"]=code.text;
 return object;
}
QByteArray serialize(const TextResult& result){
 QJsonArray tops;for(const int top:result.lineTops)tops.append(top);
 QJsonObject object{{"text",result.text},{"lineTops",tops},{"words",wordsJson(result.words)},{"candidates",wordsJson(result.candidates)},{"codes",codesJson(result.codes)},
  {"truncated",result.truncated},{"banded",result.banded},{"languagesUsed",strings(result.languagesUsed)},{"languagesSkipped",strings(result.languagesSkipped)},
  {"timings",QJsonObject{{"engineStartMs",double(result.engineStartMs)},{"recognizeMs",double(result.recognizeMs)}}}};
 // #3026: only with codes to place.
 if(!result.lineSides.isEmpty()){QJsonArray sides;for(const auto& side:result.lineSides)sides.append(QJsonArray{side.left,side.right});object["lineSides"]=sides;}
 // #1981: only when the script check ran.
 if(!result.detectionOutcome.isEmpty())object["detection"]=detectionJson(result);
 // #2134: only from an engine that says.
 if(!result.engineVersion.isEmpty())object["engine"]=QJsonObject{{"version",result.engineVersion.left(64)},{"scale",result.engineScale},{"bands",result.engineBands}};
 return QJsonDocument(object).toJson(QJsonDocument::Compact);
}
void boundWords(QList<TextWord>& words,bool& cut){
 if(words.size()>maximumWords){words.resize(maximumWords);cut=true;}
 for(auto& word:words)word.text=cutUtf8(word.text,maximumWordBytes,cut);
}
void trimLines(TextResult& result){const auto lines=result.text.isEmpty()?0:result.text.count('\n')+1;if(result.lineTops.size()>lines)result.lineTops.resize(lines);while(result.lineTops.size()<lines)result.lineTops.append(result.lineTops.isEmpty()?0:result.lineTops.last());if(result.lineSides.size()>lines)result.lineSides.resize(lines);if(result.lineSides.size()<lines)result.lineSides.clear();}
// `second` (#1911) belongs to candidates only.
bool decodeWords(const QJsonValue& value,bool wanted,const InputHeader& input,QList<TextWord>& out,bool candidates=false){
 if(!value.isArray()||value.toArray().size()>maximumWords||(!wanted&&!value.toArray().isEmpty()))return false;
 for(const auto& entry:value.toArray()){
  const auto object=entry.toObject();const auto rect=object["rect"].toArray();qint64 x=0,y=0,w=0,h=0,confidence=0;
  const bool second=candidates&&object.contains("second");
  if(!entry.isObject()||!keys(object,second?QStringList{"text","rect","confidence","second"}:QStringList{"text","rect","confidence"})||(second&&object["second"]!=QJsonValue(true))||!object["text"].isString()||object["text"].toString().isEmpty()||object["text"].toString().toUtf8().size()>maximumWordBytes
     ||rect.size()!=4||!integer(rect[0],0,input.width-1,x)||!integer(rect[1],0,input.height-1,y)||!integer(rect[2],1,input.width-x,w)||!integer(rect[3],1,input.height-y,h)||!integer(object["confidence"],0,100,confidence))return false;
  const auto text=sanitizeText(object["text"].toString()).remove('\n');
  if(!text.isEmpty())out.append({text,QRect(int(x),int(y),int(w),int(h)),int(confidence),second});
 }
 return true;
}
bool format(char32_t c){return QChar::category(c)==QChar::Other_Format;}
// The three recommended flags that are tag sequences (#1748): U+1F3F4, the tag
// letters of England, Scotland or Wales, then U+E007F. `at` is just after the
// U+1F3F4; the answer is how many UTF-16 units the tags take, or 0. Any other
// tag character is removed as before: tags can carry hidden text.
qsizetype subdivisionFlag(const QString& text,qsizetype at){
 QString letters;
 for(qsizetype i=at;i+1<text.size()&&text.at(i).isHighSurrogate()&&text.at(i+1).isLowSurrogate();i+=2){
  const char32_t c=QChar::surrogateToUcs4(text.at(i),text.at(i+1));
  if(c==0xE007F)return letters==QLatin1String("gbeng")||letters==QLatin1String("gbsct")||letters==QLatin1String("gbwls")?i+2-at:0;
  if(c<0xE0061||c>0xE007A||letters.size()>=5)return 0;
  letters.append(QChar(char16_t(c-0xE0000)));
 }
 return 0;
}
QString sanitize(const QString& input,bool joiners){
 QString out;out.reserve(input.size());
 const auto text=input.normalized(QString::NormalizationForm_C);
 for(qsizetype i=0;i<text.size();++i){
  char32_t c=text.at(i).unicode();
  if(text.at(i).isHighSurrogate()&&i+1<text.size()&&text.at(i+1).isLowSurrogate()){c=QChar::surrogateToUcs4(text.at(i),text.at(i+1));++i;}
  else if(text.at(i).isSurrogate())continue; // a lone surrogate is not text
  if(c==0x2028||c==0x2029){out.append('\n');continue;}
  if(c=='\t'||c=='\n'){out.append(QChar(char16_t(c)));continue;}
  // Other_Control is C0, DEL and C1; Other_Format holds the bidirectional
  // controls and the zero-width, invisible and tag characters.
  if(QChar::category(c)==QChar::Other_Control||c==0xFFFE||c==0xFFFF)continue;
  if(format(c)&&!(joiners&&(c==0x200C||c==0x200D)))continue;
  out.append(QChar::fromUcs4(c));
  if(joiners&&c==0x1F3F4)if(const auto tags=subdivisionFlag(text,i+1)){out.append(text.mid(i+1,tags));i+=tags;}
 }
 return out;
}
struct Tongue {const char* locale;const char* language;};
// ISO 639-1 to the Tesseract data file of that language.
constexpr Tongue tongues[]={{"af","afr"},{"ar","ara"},{"az","aze"},{"be","bel"},{"bg","bul"},{"bn","ben"},{"ca","cat"},{"cs","ces"},{"cy","cym"},{"da","dan"},{"de","deu"},{"el","ell"},{"en","eng"},{"es","spa"},{"et","est"},{"eu","eus"},{"fa","fas"},{"fi","fin"},{"fr","fra"},{"ga","gle"},{"gl","glg"},{"he","heb"},{"hi","hin"},{"hr","hrv"},{"hu","hun"},{"hy","hye"},{"id","ind"},{"is","isl"},{"it","ita"},{"ja","jpn"},{"ka","kat"},{"kk","kaz"},{"ko","kor"},{"lt","lit"},{"lv","lav"},{"mk","mkd"},{"ms","msa"},{"mt","mlt"},{"nb","nor"},{"nl","nld"},{"nn","nor"},{"no","nor"},{"pl","pol"},{"pt","por"},{"ro","ron"},{"ru","rus"},{"sk","slk"},{"sl","slv"},{"sq","sqi"},{"sr","srp"},{"sv","swe"},{"sw","swa"},{"ta","tam"},{"te","tel"},{"th","tha"},{"tr","tur"},{"uk","ukr"},{"ur","urd"},{"uz","uzb"},{"vi","vie"}};
}
QStringList detectionOutcomes(){return {"kept","discarded","language_missing","detector_missing","unknown_script","no_time","no_memory"};}
bool validScriptName(const QString& name){
 static const QRegularExpression pattern(QStringLiteral("^[A-Za-z_]{1,32}$"));
 return pattern.match(name).hasMatch();
}
QJsonValue detectionJson(const TextResult& result){
 if(result.detectionOutcome.isEmpty())return QJsonValue::Null;
 return QJsonObject{{"script",result.detectedScript},{"language",result.detectedLanguage},{"outcome",result.detectionOutcome}};
}
QStringList redactCategories(){return {"email","phone","ip","card","key","name","list"};}
// #1618: Quick redact terms and patterns. A message never repeats the value,
// since a configuration error may be logged and these are the user's own words.
// The rules, in order, are the same in the editor and the MCP server (the
// shared table: tests/fixtures/text/redact-validation.json). Lengths count
// code points, the line breaks are \n, \r, U+2028 and U+2029, and trimming is
// QString::trimmed (QChar::isSpace). A pattern's shape is not judged: the
// editor matches patterns in a child process it kills at the deadline
// (src/ui/QuickRedactRunner.h), so any pattern PCRE2 compiles is allowed.
namespace {
bool lineBreak(QChar c) {return c=='\n'||c=='\r'||c==QChar(0x2028)||c==QChar(0x2029);}
qsizetype codePoints(const QString& text) {return QStringView(text).toUcs4().size();}
}
QString redactTermError(const QString& term){
 if(std::any_of(term.cbegin(),term.cend(),lineBreak))return putgd::strings::core::text_job_protocol::an_entry_has_a_line();
 const auto t=term.trimmed();
 if(t.isEmpty())return putgd::strings::core::text_job_protocol::an_entry_is_empty();
 if(codePoints(t)>maxRedactTermLength)return putgd::strings::core::text_job_protocol::an_entry_is_longer_than(maxRedactTermLength);
 // Matching splits an entry at its letters and digits; punctuation alone
 // would match nothing reliably and everything nearby.
 const auto points=QStringView(t).toUcs4();
 if(std::none_of(points.cbegin(),points.cend(),[](uint c){return QChar::isLetterOrNumber(char32_t(c));}))return putgd::strings::core::text_job_protocol::an_entry_needs_a_letter();
 return {};
}
QString redactPatternError(const QString& pattern){
 if(std::any_of(pattern.cbegin(),pattern.cend(),lineBreak))return putgd::strings::core::text_job_protocol::a_pattern_has_a_line();
 const auto t=pattern.trimmed();
 if(t.isEmpty())return putgd::strings::core::text_job_protocol::a_pattern_is_empty();
 if(codePoints(t)>maxRedactPatternLength)return putgd::strings::core::validation::pattern_too_long(maxRedactPatternLength);
 // Compiled as Quick redact runs it (src/editor/QuickRedact.cpp). PCRE2's
 // messages describe the syntax, not the text, and the offset counts from the
 // start of the pattern.
 const QRegularExpression compiled(pattern,QRegularExpression::UseUnicodePropertiesOption);
 if(!compiled.isValid())return putgd::strings::core::text_job_protocol::pattern_does_not_compile_error(compiled.errorString(), compiled.patternErrorOffset());
 if(compiled.match(QString()).hasMatch())return putgd::strings::core::text_job_protocol::pattern_matches_empty_text();
 return {};
}
QStringList childErrorCodes(){return {"input_excessive","text_job_io","language_unavailable","engine_unavailable","helper_sandbox_unavailable"};}
QStringList parentErrorCodes(){return {"text_job_timeout","text_job_failed","text_incompatible","text_busy","text_helper_missing"};}
Error failure(const QString& code,const QString& language){
 if(code=="cancelled")return {code,putgd::strings::core::text_job_protocol::text_recognition_cancelled(),{}};
 if(code=="input_excessive")return {code,putgd::strings::core::text_job_protocol::the_image_is_too_large(),{}};
 if(code=="text_job_io")return {code,putgd::strings::core::text_job_protocol::text_recognition_could_not_read(),{}};
 if(code=="language_unavailable")return {code,putgd::strings::core::text_job_protocol::text_recognition_data_language_is_not(),validLanguage(language)?QJsonObject{{"language",language}}:QJsonObject{}};
 if(code=="engine_unavailable")return {code,putgd::strings::core::text_job_protocol::text_recognition_needs_the_tesseract(),{}};
 if(code=="helper_sandbox_unavailable")return {code,putgd::strings::core::text_job_protocol::text_recognition_isnt_available_because(),{}};
 if(code=="text_job_timeout")return {code,putgd::strings::core::text_job_protocol::text_recognition_timed_out(),{}};
 if(code=="text_incompatible")return {code,putgd::strings::core::text_job_protocol::the_text_recognition_helper_does_not(),{}};
 if(code=="text_busy")return {code,strings::core::text_job_protocol::still_running(),{}};
 if(code=="text_helper_missing")return {code,putgd::strings::core::text_job_protocol::text_recognition_needs_the_putgd(),{}};
 return {"text_job_failed",putgd::strings::core::text_job_protocol::text_recognition_failed(),{}};
}
QByteArray encodeInputHeader(const InputHeader& header){
 QByteArray bytes(inputHeaderBytes,'\0');std::memcpy(bytes.data(),inputMagic,4);
 const quint32 words[]={inputVersion,quint32(header.width),quint32(header.height),quint32(header.stride),quint32(header.colourStride)};
 for(int i=0;i<5;++i)qToLittleEndian<quint32>(words[i],bytes.data()+4+4*i);
 return bytes;
}
bool admitted(int width,int height,int stride,int colourStride){
 // Packed rows only, as the parent writes them: no stride can make the memfd
 // larger than the pixels it carries.
 return width>=1&&height>=1&&width<=maximumEdge&&height<=maximumEdge&&stride==width
  &&qint64(colourStride)==3*qint64(width)&&qint64(width)*height<=maximumInputPixels;
}
qint64 inputBytes(const InputHeader& header){return colourOffset(header)+qint64(header.colourStride)*header.height;}
qint64 colourOffset(const InputHeader& header){return inputHeaderBytes+qint64(header.stride)*header.height;}
bool decodeInputHeader(const QByteArray& bytes,qint64 total,InputHeader& header){
 if(bytes.size()!=inputHeaderBytes||std::memcmp(bytes.constData(),inputMagic,4)!=0||qFromLittleEndian<quint32>(bytes.constData()+4)!=inputVersion)return false;
 for(qsizetype i=24;i<inputHeaderBytes;++i)if(bytes.at(i)!='\0')return false;
 const auto width=qFromLittleEndian<quint32>(bytes.constData()+8),height=qFromLittleEndian<quint32>(bytes.constData()+12),stride=qFromLittleEndian<quint32>(bytes.constData()+16),colour=qFromLittleEndian<quint32>(bytes.constData()+20);
 if(width>quint32(maximumEdge)||height>quint32(maximumEdge)||stride>quint32(maximumEdge+3)||colour>quint32(3*maximumEdge+3)||!admitted(int(width),int(height),int(stride),int(colour)))return false;
 header={int(width),int(height),int(stride),int(colour)};return inputBytes(header)==total;
}
QJsonObject envelope(const QString& nonce){return {{"role",role},{"nonce",nonce},{"generation",generation}};}
bool validEnvelope(const QJsonObject& payload,const QString& nonce){return !nonce.isEmpty()&&payload["role"]==QLatin1String(role)&&payload["nonce"]==nonce&&payload["generation"]==QLatin1String(generation);}
QJsonObject bootstrap(const QString& nonce,const QJsonObject& build,const InputHeader& input,const Options& options){
 auto payload=envelope(nonce);payload["build"]=build;payload["task"]="recognize";
 payload["input"]=QJsonObject{{"bytes",decimal(inputBytes(input))},{"width",decimal(input.width)},{"height",decimal(input.height)},{"stride",decimal(input.stride)},{"colourStride",decimal(input.colourStride)}};
 payload["options"]=QJsonObject{{"words",options.words},{"candidates",options.candidates},{"languages",strings(options.languages)},{"languagesRequired",options.languagesRequired}};
 // #1981: only when asked, so a bootstrap without it reads as before.
 if(options.detectScript){auto wanted=payload["options"].toObject();wanted["detectScript"]=true;payload["options"]=wanted;}
 payload["limits"]=limits();return payload;
}
bool decodeBootstrap(const QJsonObject& payload,const QJsonObject& build,QString& nonce,InputHeader& input,Options& options){
 const auto described=payload["input"].toObject(),wanted=payload["options"].toObject();qint64 bytes=0,width=0,height=0,stride=0,colour=0;
 if(!keys(payload,{"role","nonce","generation","build","task","input","options","limits"})||!payload["nonce"].isString()||!validEnvelope(payload,payload["nonce"].toString())
    ||!payload["build"].isObject()||payload["build"].toObject()!=build||payload["task"]!=QLatin1String("recognize")||payload["limits"].toObject()!=limits()
    ||!keys(described,{"bytes","width","height","stride","colourStride"})||!number(described["bytes"],bytes)||!number(described["width"],width)||!number(described["height"],height)||!number(described["stride"],stride)
    ||!number(described["colourStride"],colour)||width>maximumEdge||height>maximumEdge||stride>maximumEdge+3||colour>3*maximumEdge+3||!admitted(int(width),int(height),int(stride),int(colour))
    ||!keys(wanted,wanted.contains("detectScript")?QStringList{"words","candidates","languages","languagesRequired","detectScript"}:QStringList{"words","candidates","languages","languagesRequired"})
    ||(wanted.contains("detectScript")&&(wanted["detectScript"]!=QJsonValue(true)||wanted["languagesRequired"].toBool()))||!wanted["words"].isBool()||!wanted["candidates"].isBool()||!wanted["languagesRequired"].isBool()||!languageList(wanted["languages"],1,options.languages))return false;
 input={int(width),int(height),int(stride),int(colour)};if(inputBytes(input)!=bytes)return false;
 options.words=wanted["words"].toBool();options.candidates=wanted["candidates"].toBool();options.languagesRequired=wanted["languagesRequired"].toBool();options.detectScript=wanted.contains("detectScript");nonce=payload["nonce"].toString();return true;
}
QJsonObject ready(const QString& nonce,const QJsonObject& build){auto payload=envelope(nonce);payload["build"]=build;return payload;}
bool validReady(const QJsonObject& payload,const QString& nonce,const QJsonObject& build){return payload.size()==4&&validEnvelope(payload,nonce)&&payload["build"].isObject()&&payload["build"].toObject()==build;}
QJsonObject checkpoint(const QString& nonce,const QByteArray& output){
 auto payload=envelope(nonce);payload["ok"]=true;payload["bytes"]=decimal(output.size());
 payload["sha256"]=QString::fromLatin1(QCryptographicHash::hash(output,QCryptographicHash::Sha256).toHex());return payload;
}
QJsonObject checkpointFailure(const QString& nonce,const QString& code,const QString& language){
 auto payload=envelope(nonce);payload["ok"]=false;payload["code"]=code;
 if(code=="language_unavailable"&&validLanguage(language))payload["language"]=language;
 return payload;
}
bool decodeCheckpoint(const QJsonObject& payload,const QString& nonce,Error& error,qint64& bytes,QString& sha256){
 error={};bytes=0;sha256.clear();
 if(!validEnvelope(payload,nonce)||!payload["ok"].isBool())return false;
 if(!payload["ok"].toBool()){
  const auto code=payload["code"].toString();const bool named=payload.contains("language");
  if(payload.size()!=(named?6:5)||!childErrorCodes().contains(code)||(named&&(code!="language_unavailable"||!payload["language"].isString()||!validLanguage(payload["language"].toString()))))return false;
  error=failure(code,payload["language"].toString());return true;
 }
 const auto hash=payload["sha256"].toString();
 if(payload.size()!=6||!number(payload["bytes"],bytes)||bytes<2||bytes>maximumOutputBytes||hash.size()!=64||QByteArray::fromHex(hash.toLatin1()).toHex()!=hash.toLatin1())return false;
 sha256=hash;return true;
}
QJsonArray wordsJson(const QList<TextWord>& words){QJsonArray array;for(const auto& word:words)array.append(wordJson(word));return array;}
QJsonArray codesJson(const QList<TextCode>& codes){QJsonArray array;for(const auto& code:codes)array.append(codeJson(code));return array;}
QStringList codeFormats(){return {"QRCode","MicroQRCode","DataMatrix","Aztec"};}
QByteArray encodeResult(TextResult result,const Options& options){
 bool cut=result.truncated;
 if(!options.words)result.words.clear();
 if(!options.candidates)result.candidates.clear();
 result.text=cutUtf8(result.text,maximumTextBytes,cut);trimLines(result);
 boundWords(result.words,cut);boundWords(result.candidates,cut);
 if(result.codes.size()>maximumCodes){result.codes.resize(maximumCodes);cut=true;}
 for(auto& code:result.codes)if(!code.binary)code.text=cutUtf8(code.text,maximumCodeBytes,cut);
 result.truncated=cut;auto bytes=serialize(result);
 // The output cap governs: candidates go first, then words, then codes, then text.
 while(bytes.size()>maximumOutputBytes){
  result.truncated=true;
  if(!result.candidates.isEmpty())result.candidates.resize(result.candidates.size()/2);
  else if(!result.words.isEmpty())result.words.resize(result.words.size()/2);
  else if(!result.codes.isEmpty())result.codes.resize(result.codes.size()/2);
  else{bool unused=false;result.text=cutUtf8(result.text,result.text.toUtf8().size()/2,unused);trimLines(result);}
  bytes=serialize(result);
 }
 return bytes;
}
bool decodeResult(const QByteArray& json,const InputHeader& input,const Options& options,TextResult& result){
 result={};if(json.size()>maximumOutputBytes)return false;
 QJsonParseError parse;const auto document=QJsonDocument::fromJson(json,&parse);const auto object=document.object();
 QStringList expected{"text","lineTops","words","candidates","codes","truncated","banded","languagesUsed","languagesSkipped","timings"};
 if(object.contains("detection"))expected<<"detection";
 if(object.contains("engine"))expected<<"engine";
 if(object.contains("lineSides"))expected<<"lineSides";
 if(parse.error!=QJsonParseError::NoError||!document.isObject()||!keys(object,expected)
    ||!object["text"].isString()||object["text"].toString().toUtf8().size()>maximumTextBytes||!object["lineTops"].isArray()||!object["truncated"].isBool()||!object["banded"].isBool()
    ||!languageList(object["languagesUsed"],0,result.languagesUsed)||!languageList(object["languagesSkipped"],0,result.languagesSkipped)||(options.languagesRequired&&!result.languagesSkipped.isEmpty()))return false;
 // #1981: the script check, only for a job that asked for it.
 if(object.contains("detection")){
  const auto detection=object["detection"].toObject();const auto script=detection["script"].toString(),language=detection["language"].toString(),outcome=detection["outcome"].toString();
  if(!options.detectScript||!object["detection"].isObject()||!keys(detection,{"script","language","outcome"})||!detection["script"].isString()||!detection["language"].isString()
     ||!detectionOutcomes().contains(outcome)||(!script.isEmpty()&&!validScriptName(script))||(!language.isEmpty()&&!validLanguage(language))
     ||((outcome=="kept"||outcome=="discarded"||outcome=="language_missing")&&(script.isEmpty()||language.isEmpty()))
     ||(outcome=="kept"&&!result.languagesUsed.contains(language)))return false;
  result.detectedScript=script;result.detectedLanguage=language;result.detectionOutcome=outcome;
 }
 // #2134: the engine's version and scale, for a false-alarm report.
 if(object.contains("engine")){
  const auto engine=object["engine"].toObject();qint64 bands=0;
  const auto version=engine["version"].toString();const double scale=engine["scale"].toDouble();
  if(!object["engine"].isObject()||!keys(engine,{"version","scale","bands"})||!engine["version"].isString()||version.isEmpty()||version.size()>64
     ||std::any_of(version.cbegin(),version.cend(),[](QChar c){return c.unicode()<0x20||c.unicode()>0x7e;})
     ||!engine["scale"].isDouble()||!std::isfinite(scale)||scale<0||scale>64||!integer(engine["bands"],0,100000,bands))return false;
  result.engineVersion=version;result.engineScale=scale;result.engineBands=int(bands);
 }
 const auto timings=object["timings"].toObject();
 if(!keys(timings,{"engineStartMs","recognizeMs"})||!integer(timings["engineStartMs"],0,3600000,result.engineStartMs)||!integer(timings["recognizeMs"],0,3600000,result.recognizeMs))return false;
 const auto raw=object["text"].toString();const auto lines=raw.isEmpty()?QStringList{}:raw.split('\n');const auto tops=object["lineTops"].toArray();
 const auto sides=object["lineSides"].toArray();const bool sided=object.contains("lineSides");
 if(tops.size()!=lines.size()||(sided&&(!object["lineSides"].isArray()||sides.size()!=lines.size())))return false;
 QStringList kept;
 for(qsizetype i=0;i<lines.size();++i){
  qint64 top=0;if(!integer(tops[i],0,input.height,top))return false;
  qint64 left=0,right=0;
  if(sided){const auto side=sides[i].toArray();if(side.size()!=2||!integer(side[0],0,input.width,left)||!integer(side[1],left,input.width,right))return false;}
  // A line separator inside a line becomes lines of its own, at the same height.
  for(const auto& line:sanitizeText(lines[i]).split('\n')){kept.append(line);result.lineTops.append(int(top));if(sided)result.lineSides.append({int(left),int(right)});}
 }
 result.text=kept.join('\n');
 if(!decodeWords(object["words"],options.words,input,result.words)||!decodeWords(object["candidates"],options.candidates,input,result.candidates,true))return false;
 if(!object["codes"].isArray()||object["codes"].toArray().size()>maximumCodes)return false;
 for(const auto& entry:object["codes"].toArray()){
  const auto code=entry.toObject();const bool binary=code["kind"]==QLatin1String("binary");const auto quad=code["quad"].toArray();TextCode decoded;
  if(!entry.isObject()||!keys(code,binary?QStringList{"format","kind","length","quad"}:QStringList{"format","kind","length","quad","text"})||!codeFormats().contains(code["format"].toString())
     ||(!binary&&(code["kind"]!=QLatin1String("text")||!code["text"].isString()||code["text"].toString().toUtf8().size()>maximumCodeBytes))||!integer(code["length"],0,65536,decoded.length)||quad.size()!=4)return false;
  for(const auto& corner:quad){qint64 x=0,y=0;const auto point=corner.toArray();if(point.size()!=2||!integer(point[0],0,input.width,x)||!integer(point[1],0,input.height,y))return false;decoded.quad.append({int(x),int(y)});}
  decoded.format=code["format"].toString();decoded.binary=binary;if(!binary)decoded.text=sanitizeCodeContent(code["text"].toString());
  result.codes.append(decoded);
 }
 result.truncated=object["truncated"].toBool();result.banded=object["banded"].toBool();return true;
}
qsizetype characters(const QString& text){
 // Grapheme clusters: a flag, a skin tone or a family is one character.
 QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme,text);qsizetype count=0;
 while(finder.toNextBoundary()>0)++count;
 return count;
}
QString sanitizeText(const QString& text){return sanitize(text,true);}
QString sanitizeCodeContent(const QString& text){return sanitize(text,false);}
namespace {
// #3026: whether the text gives one column after the other: somewhere it goes back up the page to an earlier line of the
// column it was in, or above that. The uneven tops of a row read across don't reach half that far.
bool inColumns(const TextResult& result,const QStringList& lines){
 if(result.lineSides.size()!=lines.size()||result.lineTops.size()!=lines.size())return false;
 qsizetype last=-1;
 for(qsizetype i=0;i<lines.size();++i){
  if(lines[i].isEmpty())continue;
  if(last>=0&&result.lineTops[i]<result.lineTops[last]){
   const auto side=result.lineSides[last];
   // The line before it in its column is close by, also in a table's cells.
   for(qsizetype j=last-1;j>=0&&j>=last-32;--j){
    if(lines[j].isEmpty()||result.lineTops[j]>=result.lineTops[last]||result.lineSides[j].right<side.left||result.lineSides[j].left>side.right)continue;
    if(2*qint64(result.lineTops[i])<qint64(result.lineTops[j])+result.lineTops[last])return true;
    break;
   }
  }
  last=i;
 }
 return false;
}
// The line of the text a code's content goes before.
qsizetype codeLine(const TextResult& result,const TextCode& code,const QStringList& text,bool columns){
 const int middle=code.centre().y();const auto lines=text.size();
 qsizetype line=0;while(line<lines&&result.lineTops.value(line)<=middle)++line;
 if(!columns||code.quad.isEmpty())return line;
 int left=code.quad.first().x(),right=left;
 for(const auto& corner:code.quad){left=qMin(left,corner.x());right=qMax(right,corner.x());}
 // The nearest lines above and below the code that share some of its width: its own column's, or a line across the page.
 qsizetype above=-1,below=-1;
 for(qsizetype i=0;i<lines;++i){
  if(text[i].isEmpty()||result.lineSides[i].right<left||result.lineSides[i].left>right)continue;
  if(result.lineTops[i]<=middle){if(above<0||result.lineTops[i]>=result.lineTops[above])above=i;}
  else if(below<0||result.lineTops[i]<result.lineTops[below])below=i;
 }
 if(above<0)return below<0?line:below;
 const auto meet=[&](qsizetype a,qsizetype b){return result.lineSides[a].left<=result.lineSides[b].right&&result.lineSides[b].left<=result.lineSides[a].right;};
 // Lines of the same column that end before the code's left edge, such as the last one of a paragraph, stay above it.
 qsizetype at=above+1,next=at;
 for(;next<lines;++next){
  if(text[next].isEmpty())continue;
  if(result.lineTops[next]<result.lineTops[above]||result.lineTops[next]>middle||!meet(next,above))break;
  at=next+1;
 }
 if(next>=lines||below<0||next==below)return next==below?below:at;
 // The column ends here, and the line below is one across the foot of the page. Or the line above is a heading across
 // the page, and the column of the line below comes later.
 return result.lineTops[next]<result.lineTops[above]||meet(next,below)?at:below;
}
}
QString copyText(const TextResult& result){
 const auto lines=result.text.isEmpty()?QStringList{}:result.text.split('\n');QList<QStringList> before(lines.size()+1);
 const bool columns=!result.codes.isEmpty()&&inColumns(result,lines);
 for(const auto& code:result.codes){
  if(code.binary||code.text.isEmpty())continue;
  before[codeLine(result,code,lines,columns)].append(code.text);
 }
 QStringList out;for(qsizetype i=0;i<=lines.size();++i){out.append(before[i]);if(i<lines.size())out.append(lines[i]);}
 return out.join('\n');
}
QString notification(const TextResult& result,const QString& copyStatus,const QStringList& missing){
 const auto characters=textjob::characters(result.text);const int codes=result.textCodes();QString message;
 if(!characters&&!codes&&result.truncated)return strings::core::text_job_protocol::out_of_time();
 if(!characters&&!codes)message=strings::core::text_job_protocol::no_text_found();
 else if(copyStatus=="suppressed")return strings::core::text_job_protocol::not_copied_clipboard_changed();
 else if(copyStatus!="copied")return strings::core::text_job_protocol::copy_failed();
 else if(characters&&codes)message=strings::core::text_job_protocol::copied_both(strings::core::text_job_protocol::characters(characters),strings::core::text_job_protocol::codes(codes));
 else message=characters?strings::core::text_job_protocol::copied_characters(characters):strings::core::text_job_protocol::copied_codes(codes);
 if(missing.size()==1)message=strings::core::text_job_protocol::with_missing_language(message,missing.first());
 else if(!missing.isEmpty())message=strings::core::text_job_protocol::with_missing_languages(message,strings::list(missing,strings::Conjunction::And));
 if(result.truncated)message=strings::core::text_job_protocol::with_truncation(message);
 return message;
}
bool validLanguage(const QString& identifier){
 // \z, not $: a trailing newline is not part of an identifier.
 static const QRegularExpression pattern(QStringLiteral("\\A[a-z]{3,4}(_[a-z0-9]+){0,2}\\z"));
 return identifier.size()<=32&&identifier!="osd"&&identifier!="equ"&&pattern.match(identifier).hasMatch();
}
bool validLanguages(const QStringList& identifiers){
 if(identifiers.isEmpty()||identifiers.size()>maximumLanguages)return false;
 for(qsizetype i=0;i<identifiers.size();++i)if(!validLanguage(identifiers[i])||identifiers.indexOf(identifiers[i])!=i)return false;
 return true;
}
QList<DataDirectory> dataDirectories(const QString& home,const QString& applicationDirectory){
 QList<DataDirectory> directories;
 if(QDir::isAbsolutePath(home))directories.append({QDir::cleanPath(home+"/.local/share/putgd/tessdata"),"user"});
 // Beside the executables, where the AppImage carries its English data.
 if(QDir::isAbsolutePath(applicationDirectory))directories.append({QDir::cleanPath(applicationDirectory+"/../share/putgd/tessdata"),"packaged"});
 // Debian, Ubuntu and Mint; Fedora; Arch.
 for(const auto* path:{"/usr/share/tesseract-ocr/5/tessdata","/usr/share/tesseract/tessdata","/usr/share/tessdata"})directories.append({QString::fromLatin1(path),"system"});
 return directories;
}
QList<Language> installedLanguages(const QList<DataDirectory>& directories){
 QList<Language> languages;QStringList seen;
 for(const auto& directory:directories){
  const auto files=QDir(directory.path).entryInfoList({"*.traineddata"},QDir::Files|QDir::Readable,QDir::Name);
  for(const auto& file:files){
   const auto id=file.completeBaseName();
   if(languages.size()>=1024||!validLanguage(id)||seen.contains(id)||file.size()<1)continue;
   seen.append(id);languages.append({id,directory.kind,file.absoluteFilePath(),file.size()});
  }
 }
 std::sort(languages.begin(),languages.end(),[](const Language& a,const Language& b){return a.id<b.id;});
 return languages;
}
QString languageForLocale(const QString& locale){
 auto name=locale.section('.',0,0).section('@',0,0);name.replace(QLatin1Char('-'),QLatin1Char('_'));
 const auto parts=name.split(QLatin1Char('_'),Qt::SkipEmptyParts);
 const auto language=parts.value(0).toLower(),second=parts.value(1).toUpper(),third=parts.value(2).toUpper();
 if(language=="zh"){
  if(second=="HANT")return QStringLiteral("chi_tra");
  if(second=="HANS")return QStringLiteral("chi_sim");
  const auto& territory=second.size()==2?second:third;
  return territory=="TW"||territory=="HK"||territory=="MO"?QStringLiteral("chi_tra"):QStringLiteral("chi_sim");
 }
 for(const auto& tongue:tongues)if(language==QLatin1String(tongue.locale))return QString::fromLatin1(tongue.language);
 return {};
}
QString systemLocaleName(){
 // Resolve a single effective POSIX locale using one consistent precedence
 // order (LC_ALL > LC_CTYPE > LC_MESSAGES > LANG) so base language, script,
 // territory, and @modifier always come from the same category instead of
 // mixing Qt's system locale with a different environment variable (Sol Round 3 #1).
 for(const char* var:{"LC_ALL","LC_CTYPE","LC_MESSAGES","LANG"}){
  const QString envVal=qEnvironmentVariable(var).trimmed();
  if(!envVal.isEmpty())return envVal;
 }
 const auto sys=QLocale::system();
 QString base=sys.bcp47Name().trimmed();
 if(base.isEmpty())base=sys.name().trimmed();
 return base;
}
PaddleAutomaticLanguages paddleAutomaticLanguages(const QString& locale){
 PaddleAutomaticLanguages out;
 const auto trimmed=locale.trimmed();
 const auto modifier=trimmed.contains('@')?trimmed.section('@',1).section('.',0,0).trimmed().toLower():QString{};
 auto cleaned=trimmed.section('@',0,0).section('.',0,0).trimmed();
 cleaned.replace(QLatin1Char('-'),QLatin1Char('_'));
 const auto parts=cleaned.split(QLatin1Char('_'),Qt::SkipEmptyParts);
 const auto base=parts.isEmpty()?QString{}:parts.first().toLower();
 if(base.isEmpty()||base==QLatin1String("c")||base==QLatin1String("posix")){
  out.languages={QStringLiteral("eng")};
  return out;
 }
 // Preserve script-bearing subtags (ISO 15924, 4 letters like Cyrl/Arab/Hant)
 // and POSIX @modifiers (e.g. @cyrillic, @arabic) so a non-Latin or
 // Traditional-Chinese variant of a language is never misclassified as covered
 // by PP-OCRv6 Tiny (Sol Round 1 #5).
 QString explicitScript;
 for(qsizetype i=1;i<parts.size();++i){
  if(parts[i].size()==4&&std::all_of(parts[i].begin(),parts[i].end(),[](QChar c){return c.isLetter();})){
   explicitScript=parts[i].toLower();
   break;
  }
 }
 const bool uncoveredModifier=modifier==QLatin1String("cyrillic")||modifier==QLatin1String("arabic")||
                              modifier==QLatin1String("hebrew")||modifier==QLatin1String("greek")||
                              modifier==QLatin1String("devanagari")||modifier==QLatin1String("hangul")||
                              modifier==QLatin1String("kana")||modifier==QLatin1String("traditional")||
                              modifier==QLatin1String("hant");
 const bool uncoveredScript=!explicitScript.isEmpty()&&explicitScript!=QLatin1String("latn")&&
                            !(base==QLatin1String("zh")&&explicitScript==QLatin1String("hans"));
 // For Chinese with an explicit script subtag (e.g. zh_Hant_TW or zh_Hans_HK),
 // let the explicit script decide between chi_tra and chi_sim.
 QString mapped;
 if(base==QLatin1String("zh")&&explicitScript==QLatin1String("hant")){
  mapped=QStringLiteral("chi_tra");
 }else if(base==QLatin1String("zh")&&explicitScript==QLatin1String("hans")){
  mapped=QStringLiteral("chi_sim");
 }else{
  mapped=languageForLocale(cleaned);
 }
 if(!uncoveredModifier&&!uncoveredScript){
  if(base==QLatin1String("en")||base==QLatin1String("eng")||mapped==QLatin1String("eng")){
   out.languages={QStringLiteral("eng")};
   return out;
  }
  if(!mapped.isEmpty()&&paddleManifest::supportsLanguage(mapped.toLatin1().constData())){
   out.languages={mapped,QStringLiteral("eng")};
   return out;
  }
 }
 out.uncoveredLocale=true;
 if(!mapped.isEmpty()&&!uncoveredModifier&&!uncoveredScript){
  out.uncoveredId=mapped;
  const auto lang=QLocale::codeToLanguage(mapped.section('_',0,0));
  out.uncoveredLabel=(lang==QLocale::AnyLanguage||lang==QLocale::C)?mapped:(QLocale::languageToString(lang)+QStringLiteral(" (")+mapped+QLatin1Char(')'));
 }else if(!uncoveredModifier&&!uncoveredScript){
  out.uncoveredId=validLanguage(base)?base:QStringLiteral("und");
  const auto lang=QLocale::codeToLanguage(base);
  out.uncoveredLabel=(lang==QLocale::AnyLanguage||lang==QLocale::C)?cleaned:QLocale::languageToString(lang);
 }else{
  // When an uncovered script/modifier overrides a normally-covered base
  // language (e.g. uz_Cyrl_UZ, sr_Cyrl, az_AZ@cyrillic), use a non-covered
  // identifier so PaddleEngine always reports it in languagesSkipped.
  if(!mapped.isEmpty()&&!paddleManifest::supportsLanguage(mapped.toLatin1().constData())){
   out.uncoveredId=mapped;
  }else{
   out.uncoveredId=QStringLiteral("und");
  }
  out.uncoveredLabel=trimmed.isEmpty()?QStringLiteral("und"):trimmed;
 }
 out.languages={out.uncoveredId,QStringLiteral("eng")};
 return out;
}
QStringList defaultLanguages(const QStringList& preference,const QString& locale,const QList<Language>& installed){
 if(validLanguages(preference))return preference;
 QStringList languages;const auto local=languageForLocale(locale);
 if(!local.isEmpty()&&std::any_of(installed.begin(),installed.end(),[&](const Language& language){return language.id==local;}))languages.append(local);
 if(!languages.contains("eng"))languages.append("eng");
 return languages;
}
}
}
