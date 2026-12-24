#include "EditorWindow.h"
#include <QJsonArray>
#include <QCoreApplication>
#include <QDir>
#include <QLocale>
#include <QPainter>
#include <QThread>
#include <algorithm>
#include "putgd/strings/editor.h"

namespace putgd {
namespace {
QPolygon polygon(const QList<QPoint>& points,const QPoint& offset){QPolygon quad;for(const auto& point:points)quad<<point+offset;return quad;}
QString squeezed(QString text){text.removeIf([](QChar c){return c.isSpace();});return text;}
QList<editor::RecognizedWord> words(const QList<TextWord>& found,const QPoint& offset){
 QList<editor::RecognizedWord> out;out.reserve(found.size());
 for(const auto& word:found)out.append({word.text,word.rect.translated(offset),word.confidence,0,word.second});
 return out;
}
// Gives each word its line in the text. From a word the text does not go on with (it was cut), the line stays the same.
void giveLines(QList<editor::RecognizedWord>& words,const QString& text){
 qsizetype at=0;int line=0;bool follows=true;
 for(auto& word:words){
  for(const QChar c:std::as_const(word.text)){
   if(!follows||c.isSpace())continue;
   while(at<text.size()&&text.at(at).isSpace())if(text.at(at++)==QLatin1Char('\n'))++line;
   follows=at<text.size()&&text.at(at++)==c;
  }
  word.line=line;
 }
}
}
EditorTextRecognition::EditorTextRecognition(editor::EditDocument& doc,QObject* parent):QObject(parent),doc_(doc),signature_(editor::TextLayer::inputSignature(doc)) {
 runner_=[](QImage image,const textjob::Options& options,Error& error,TextJob::Cancel cancel){return TextJob().recognize(std::move(image),options,error,std::move(cancel));};
}
EditorTextRecognition::~EditorTextRecognition() {
 // The helper is the worker's child: cancel it and wait until it is reaped.
 if(cancel_)cancel_->store(true);
 if(worker_){worker_->wait();delete worker_.data();}
}
QUrl EditorTextRecognition::openableLink(const QString& content) {
 if(content.isEmpty()||content.size()>2048)return {};
 for(const auto c:content)if(c.unicode()<0x20||(c.unicode()>=0x7f&&c.unicode()<=0x9f))return {};
 const QUrl link(content,QUrl::StrictMode);
 if(!link.isValid()||(link.scheme()!="http"&&link.scheme()!="https")||link.host().isEmpty())return {};
 return link;
}
QString EditorTextRecognition::shown(const QString& content) {
 QString out;
 for(qsizetype i=0;i<content.size();++i){
  char32_t point=content.at(i).unicode();
  if(content.at(i).isHighSurrogate()&&i+1<content.size()&&content.at(i+1).isLowSurrogate()){point=QChar::surrogateToUcs4(content.at(i),content.at(i+1));++i;}
  const bool plain=point==' '||(QChar::isPrint(point)&&QChar::category(point)!=QChar::Other_Format);
  out+=plain?QString::fromUcs4(&point,1):QString("\\u{%1}").arg(uint(point),4,16,QChar('0')).toUpper().replace("\\U{","\\u{");
 }
 return out;
}
void EditorTextRecognition::setRunner(Runner runner) {runner_=std::move(runner);}
QImage EditorTextRecognition::input(const QImage& base,const QRect& crop,const QList<QRect>& redactions) {
 auto part=base.copy(crop);
 if(!redactions.isEmpty()){
  QPainter painter(&part);painter.setCompositionMode(QPainter::CompositionMode_Source);
  for(const auto& mark:redactions)if(const auto area=mark.intersected(crop);!area.isEmpty())painter.fillRect(area.translated(-crop.topLeft()),Qt::black);
 }
 return part;
}
void EditorTextRecognition::setActive(bool active) {
 if(active_==active)return;
 active_=active;if(active_)start();
}
void EditorTextRecognition::documentChanged() {
 const auto signature=editor::TextLayer::inputSignature(doc_);
 if(signature==signature_)return;
 // A new revision: the running job stops, its result is never accepted, and
 // nothing of the old result is shown, selected, copied or returned.
 signature_=signature;++revision_;
 if(cancel_)cancel_->store(true);
 layer_.clear();candidates_.clear();decodedCodes_.clear();text_.clear();lineTops_.clear();lineSides_.clear();truncated_=false;detection_=QJsonValue();state_="idle";error_={};
 for(auto& done:std::exchange(waiting_,{}))done({"edit_stale",putgd::strings::editor::editor_text::a_redact_mark_the_crop(),{}});
 if(active_)start();
 emit changed();
}
void EditorTextRecognition::start() {
 // A result stands for its revision; a failure can be tried again.
 if(state_=="completed")return;
 // One job at a time: a cancelled job is reaped before the next one starts.
 if(worker_){if(jobRevision_!=revision_)restart_=true;return;}
 run();
}
void EditorTextRecognition::whenRecognized(std::function<void(Error)> done) {
 if(state_=="completed"){done({});return;}
 waiting_.append(std::move(done));start();
}
void EditorTextRecognition::run() {
 restart_=false;jobRevision_=revision_;state_="recognizing";error_={};
 const auto base=doc_.base();const auto crop=doc_.crop();const auto redactions=doc_.redactionRects();
 textjob::Options options;options.words=true;options.candidates=true;options.allCores=allCores_;
 options.engine=engine_;options.modelDirectory=modelDirectory_;
 const QString locale=localeOverride_.isEmpty()?textjob::systemLocaleName():localeOverride_;
 if(engine_==QLatin1String("paddle")){
  // PaddleOCR PP-OCRv6 Tiny: pass configured languages verbatim; in
  // Automatic mode on an uncovered locale, request {localeLang, "eng"} so
  // PaddleEngine reports the uncovered locale language in languagesSkipped and
  // pre-upload sensitive checks never report a false-clean result (Sol S5).
  if(!languages_.isEmpty()){
   options.languages=languages_;
  }else{
   options.languages=textjob::paddleAutomaticLanguages(locale).languages;
  }
  options.detectScript=false;
 }else{
  // The saved preference, else the locale's language and English; installed ones only.
  options.languages=textjob::defaultLanguages(languages_,locale,textjob::installedLanguages(textjob::dataDirectories(QDir::homePath(),QCoreApplication::applicationDirPath())));
  // #1981: lines in another script may be read again in its language, unless a language was chosen.
  options.detectScript=languages_.isEmpty();
 }
 cancel_=std::make_shared<std::atomic_bool>(false);
 auto result=std::make_shared<TextResult>();auto error=std::make_shared<Error>();
 // #1941: each decoded code's secret kind (quickRedact::codeSecret), worked out here on the worker, by index.
 auto kinds=std::make_shared<QStringList>();
 const auto revision=revision_;const auto runner=runner_;const auto cancel=cancel_;
 // The worker starts and reaps the helper, so it outlives it.
 auto* thread=QThread::create([base,crop,redactions,options,runner,cancel,result,error,kinds]{
  auto pixels=input(base,crop,redactions);
  if(cancel->load()){*error=textjob::failure("cancelled");return;}
  // Taken by the job, which lets it go once its pixels are written.
  *result=runner(std::move(pixels),options,*error,cancel);
  for(const auto& code:result->codes)kinds->append(code.binary||cancel->load()?QString():editor::quickRedact::codeSecret(code.text));
 });
 worker_=thread;
 connect(thread,&QThread::finished,this,[this,thread,revision,result,error,kinds]{
  if(worker_==thread)worker_.clear();
  thread->deleteLater();
  finished(revision,*error,result,*kinds);
 });
 thread->start();
 emit changed();
}
void EditorTextRecognition::finished(quint64 revision,Error error,std::shared_ptr<TextResult> result,const QStringList& kinds) {
 // A result for an older revision is rejected, whatever it holds.
 if(revision!=revision_){if(restart_)run();return;}
 if(error){fail(error.code=="cancelled"?Error{"edit_stale",putgd::strings::editor::editor_text::recognition_was_cancelled(),{}}:error);return;}
 const auto offset=doc_.crop().topLeft();const auto redactions=doc_.redactionRects();
 auto found=words(result->words,offset);giveLines(found,result->text);auto every=words(result->candidates,offset);
 QList<editor::RecognizedCode> codes;
 for(const auto& code:result->codes)codes.append({code.format,code.binary,code.binary?QString():code.text,code.length,polygon(code.quad,offset)});
 decodedCodes_.clear();
 for(qsizetype i=0;i<codes.size();++i){
  if(i<kinds.size())codes[i].secret=kinds.at(i);
  if(!codes.at(i).binary&&!codes.at(i).text.isEmpty()&&!codes.at(i).quad.isEmpty())decodedCodes_.append({codes.at(i).text,codes.at(i).quad});
 }
 QList<editor::RecognizedCode> none;
 editor::TextLayer::exclude(found,codes,redactions);editor::TextLayer::exclude(every,none,redactions);
 // The result's own text only while the words left are exactly the ones it holds: never one a Redact mark dropped,
 // nor one the word list was cut before.
 QString left;for(const auto& word:std::as_const(found))left+=word.text;
 text_=squeezed(left)==squeezed(result->text)?result->text:QString();
 layer_.set(nextIdentity_++,std::move(found),std::move(codes));candidates_=std::move(every);truncated_=result->truncated;languagesSkipped_=result->languagesSkipped;detection_=textjob::detectionJson(*result);
 {QJsonArray used,skipped;for(const auto& language:result->languagesUsed)used.append(language);for(const auto& language:result->languagesSkipped)skipped.append(language);
  QJsonObject engine{{"name",engine_==QLatin1String("paddle")?QStringLiteral("paddle"):QStringLiteral("tesseract")},{"version",result->engineVersion},{"scale",result->engineScale},{"bands",result->engineBands},{"banded",result->banded}};
  details_={{"engine",engine},{"languagesUsed",used},{"languagesSkipped",skipped},{"detection",detection_},{"truncated",result->truncated},
   {"engineStartMs",double(result->engineStartMs)},{"recognizeMs",double(result->recognizeMs)},{"totalMs",double(result->totalMs)},
   {"cropOffset",QJsonArray{offset.x(),offset.y()}},{"candidates",double(candidates_.size())},{"codes",double(layer_.codes().size())}};}
 lineTops_.clear();lineSides_.clear();
 if(!text_.isEmpty()){for(const int top:std::as_const(result->lineTops))lineTops_.append(top+offset.y());for(const auto& side:std::as_const(result->lineSides))lineSides_.append({side.left+offset.x(),side.right+offset.x()});}
 else for(const auto& word:layer_.words()){
  if(word.line>=lineTops_.size()){lineTops_.append(word.rect.top());lineSides_.append({word.rect.left(),word.rect.right()});continue;}
  lineTops_[word.line]=qMin(lineTops_[word.line],word.rect.top());auto& side=lineSides_[word.line];side={qMin(side.left,word.rect.left()),qMax(side.right,word.rect.right())};
 }
 state_="completed";error_={};
 for(auto& done:std::exchange(waiting_,{}))done({});
 emit changed();
}
void EditorTextRecognition::fail(const Error& error) {
 state_="failed";error_=error;
 for(auto& done:std::exchange(waiting_,{}))done(error);
 emit changed();
}
QString EditorTextRecognition::allText(bool withhold) const {
 TextResult copy;const auto& found=layer_.words();
 copy.text=!text_.isEmpty()?text_:found.isEmpty()?QString():editor::TextLayer::join(found,0,int(found.size())-1);copy.lineTops=lineTops_;copy.lineSides=lineSides_;
 for(const auto& code:layer_.codes()){TextCode entry;entry.format=code.format;entry.binary=code.binary;entry.text=withhold&&!code.secret.isEmpty()?editor::quickRedact::withheldText(code.secret):code.text;entry.length=code.length;for(const auto& point:code.quad)entry.quad.append(point);copy.codes.append(entry);}
 return textjob::copyText(copy);
}
QJsonObject EditorTextRecognition::inspect() const {
 QList<TextWord> found;for(const auto& word:layer_.words())found.append({word.text,word.rect,word.confidence});
 QList<TextCode> codes;for(const auto& code:layer_.codes()){TextCode entry;entry.format=code.format;entry.binary=code.binary;entry.text=code.text;entry.length=code.length;for(const auto& point:code.quad)entry.quad.append(point);codes.append(entry);}
 // #1941: a code that holds a secret is listed by kind and corners only; the panel and Copy text the person uses
 // still show it.
 auto codesJson=textjob::codesJson(codes);
 for(qsizetype i=0;i<codesJson.size()&&i<layer_.codes().size();++i)if(const auto& kind=layer_.codes().at(i).secret;!kind.isEmpty()){auto code=codesJson.at(i).toObject();code.remove(QLatin1String("text"));code[QLatin1String("kind")]=QStringLiteral("withheld");code[QLatin1String("withheld")]=kind;codesJson[i]=code;}
 QJsonObject text{{"state",state_},{"result",layer_.identity()?QJsonValue(double(layer_.identity())):QJsonValue()},{"words",textjob::wordsJson(found)},{"codes",codesJson},{"truncated",truncated_},
  {"selection",layer_.hasSelection()?QJsonValue(QJsonObject{{"from",layer_.first()},{"to",layer_.last()}}):QJsonValue()}};
 if(error_)text["error"]=error_.toJson();
 if(detection_.isObject())text["detection"]=detection_;
 return text;
}
}
