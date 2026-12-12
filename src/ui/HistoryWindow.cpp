#include "HistoryWindow.h"
#include "HistoryFilmstrip.h"
#include <QCryptographicHash>
#include <QBuffer>
#include <QShortcut>
#include "core/StringsList.h"
#include "HistoryDrag.h"
#include "FileDialog.h"
#include "QrCodeWindow.h"
#include "ViewerDialog.h"
#include "core/QrImage.h"
#include "ViewState.h"
#include "Ui.h"
#include "PreviewSize.h"
#include "core/ByteSize.h"
#include "putgd/strings/core.h"
#include "putgd/strings/history.h"
#include <QListWidget>
#include <QDrag>
#include <QAccessibleWidget>
#include <QCursor>
#include <QApplication>
#include <QAction>
#include <QKeySequence>
#include <QKeyEvent>
#include <QClipboard>
#include <QComboBox>
#include "platform/HostOpen.h"
#include <QFile>
#include <QFileInfo>
#include <QDateTime>
#include <QFontMetricsF>
#include <QDateEdit>
#include <QCalendarWidget>
#include <QTextOption>
#include <QCheckBox>
#include <QScreen>
#include <QDialog>
#include <QScrollBar>
#include <QDir>
#include <QGridLayout>
#include <QHideEvent>
#include <QHelpEvent>
#include <QToolTip>
#include <QImageReader>
#include "core/PreviewSize.h"
#include "PreviewReader.h"
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QLocale>
#include <QMenu>
#include <QMap>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPersistentModelIndex>
#include <QUuid>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScopedValueRollback>
#include <QSaveFile>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QStyleOptionButton>
#include <QStyleOptionToolButton>
#include <QTextDocument>
#include <memory>
#include <QTextCursor>
#include <QTextBlock>
#include <QTextLayout>
#include <QAbstractTextDocumentLayout>
#include <cmath>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <algorithm>
#include <utility>
namespace putgd {
namespace {
using Ui::Space;
using Ui::space;
using Fact=HistoryModel::Fact;
using FactRole=HistoryModel::FactRole;

// A row's detail line as the model's facts (HistoryModel::FactsRole).
QList<Fact> rowFactsOf(const QModelIndex& index){return index.data(HistoryModel::FactsRole).value<QList<Fact>>();}
// A failed row's status without its failure label: the facts after it, or all of them when it doesn't lead.
QList<Fact> failureDetailFacts(const QJsonObject& record){auto facts=HistoryModel::statusFacts(record);if(!facts.isEmpty()&&facts.first().role==FactRole::Label)facts.removeFirst();return facts;}
QStringList factWords(const QList<Fact>& facts){QStringList words;for(const auto& fact:facts)if(!fact.text.isEmpty())words.append(fact.text);return words;}
// A filter's name mid-sentence, by its key ("Remove upload state filter").
QString filterName(const QString& key){
 if(key=="from")return strings::history::window::filter_name_from();if(key=="to")return strings::history::window::filter_name_to();if(key=="profileId")return strings::history::window::filter_name_profile_id();
 if(key=="uploadStatus")return strings::history::window::filter_name_upload_status();if(key=="localStatus")return strings::history::window::filter_name_local_status();
 if(key=="remoteStatus")return strings::history::window::filter_name_remote_status();if(key=="exactRemoteStatus")return strings::history::window::filter_name_exact_remote_status();
 if(key=="mime")return strings::history::window::filter_name_mime();return strings::history::window::filter_name_include_cancelled();
}
// How many selected files are in an upload state, by its code ("3 uploaded").
QString uploadTally(const QString& state,int count){
 if(state=="uploaded")return strings::history::window::tally_uploaded(count);if(state=="local_only")return strings::history::window::tally_local_only(count);if(state=="pending")return strings::history::window::tally_pending(count);
 if(state=="uploading")return strings::history::window::tally_uploading(count);if(state=="failed")return strings::history::window::tally_failed(count);if(state=="unknown")return strings::history::window::tally_unknown(count);
 if(state=="cancelled")return strings::history::window::tally_cancelled(count);if(state=="not_requested")return strings::history::window::tally_not_requested(count);if(state=="skipped")return strings::history::window::tally_skipped(count);
 if(state=="conflict")return strings::history::window::tally_conflict(count);if(state.isEmpty())return strings::history::window::tally_not_recorded(count);return strings::history::window::tally_other(count,state);
}
// A filter's code value (the hidden line edit holds codes such as "failed", never words).
QString filterValue(const QObject* window,const QString& key){const auto* edit=window->findChild<QLineEdit*>("historyFilter"+key);return edit?edit->text():QString();}
// Whether a label still shows the text this window put there: identity of that note, not a reading of its words.
bool statusShows(const QLabel* label,const QString& shown){const auto current=label->text();return current==shown;}
QColor toneColor(const Fact& fact,const QColor& neutral){const auto& t=Theme::current();return fact.tone==HistoryModel::Tone::Danger?t.danger:fact.tone==HistoryModel::Tone::Success?t.success:neutral;}
QString originalDestination(const QJsonObject& receipt,const QJsonArray& profiles);
Qt::TextElideMode titleElision(const QString& name){return QFileInfo(name).suffix().isEmpty()?Qt::ElideRight:Qt::ElideMiddle;}
// The recorded link's confirmed expiry (#253): upcoming while the link works,
// or passed once the service or the clock says it has.
QString linkExpiry(const QJsonObject& detail){
 const auto expires=QDateTime::fromString(detail["linkExpiresAt"].toString(detail["shareExpiresAt"].toString()),Qt::ISODateWithMs);
 if(!expires.isValid())return {};
 const auto when=QLocale().toString(expires.toLocalTime(),QLocale::LongFormat);
 if(expires<=QDateTime::currentDateTimeUtc())return strings::history::window::link_expired_on(when);
 return detail["linkAvailable"].toBool()?strings::history::window::link_expires_on(when):QString{};
}
bool canRevokeHistoryLink(const QJsonObject& detail){
 if(detail["linkAvailable"].toBool())return true;
 if(detail["uploadStatus"]!=QLatin1String("uploaded"))return false;
 if(QStringList{"pending","deleting","unknown","removed","already_missing","changed"}.contains(detail["remoteStatus"].toString()))return false;
 return detail["shareStatus"]==QLatin1String("unknown")&&
        detail["receipt"].toObject()["destination"].toObject()["providerId"]==QLatin1String("dropbox")&&
        !detail["shareProgress"].toObject()["shareUrl"].toString().trimmed().isEmpty();
}
// Keep a status label together; diagnostic prose retains its natural wrapping.
QString keptTogether(const QString& fact){return fact.size()<=48?QString(fact).replace(' ',QChar(0x00a0)):fact;}
// A failure's facts joined with " · ", each kept together but the second token (the stored error message after the
// label), unless that is "Saved locally". leadingSeparator: the facts follow a label shown apart, so they start
// with " · " and their first fact is that second token.
QString failurePhrases(const QList<Fact>& facts,bool leadingSeparator){
 QStringList tokens;if(leadingSeparator)tokens.append(QString());
 for(const auto& fact:facts)tokens.append(fact.text);
 for(int i=0;i<tokens.size();++i){const auto& fact=facts.value(i-(leadingSeparator?1:0));if(i!=1||fact.key==QLatin1String("saved_locally"))tokens[i]=keptTogether(tokens[i]);}
 return tokens.join(QStringLiteral(" · "));
}
QFont outcomeFont(){auto font=Ui::font(Ui::scaled(100)>=125?Ui::Type::metadata:Ui::Type::technical);if(Ui::scaled(100)>=125)font.setWeight(QFont::Medium);return font;}
// keep: false for text already laid out (a rendered line, the separator), which is kept as it is.
QString metadataSpan(const QString& text,const QColor& color,bool fact=false,bool keep=true){const auto font=fact?outcomeFont():Ui::font(Ui::Type::technical);return "<span style=\"color:"+color.name()+";font-size:"+QString::number(font.pixelSize())+"px;font-weight:"+QString::number(font.weight())+"\">"+(keep?keptTogether(text):text).toHtmlEscaped()+"</span>";}
QString separatorSpan(const QColor& color){return metadataSpan(QStringLiteral(" · "),color,false,false);}
QString factSpan(const Fact& fact,const QColor& neutral,bool outcome){return metadataSpan(fact.text,toneColor(fact,neutral),outcome);}
// Council 2026-12-02: Edit album and Edit as new album say they start an unfinished album.
QString editAlbumTip(){return strings::history::window::opens_album_as_an_unfinished();}
QString editAsNewTip(){return strings::history::window::opens_a_copy_of_album();}
// #2179: a failed page's row shows only the cause: its Edit page or Retry upload button sits beside the row, or,
// with the row selected, under the inspector's full message, which keeps "Select Edit page…". The text never
// follows the selection, so the row keeps its height.
QString withoutNextStep(const QJsonObject& record,const QString& text){
 const auto action=HistoryModel::isPage(record)?HistoryModel::pageRecovery(record):QString();if(action.isEmpty())return text;
 // An album that failed before albums were called that says "Select Edit page" (council 2026-12-02).
 // Legacy: the stored page error (OperationService's English) names its next step; until it carries the step
 // apart, the row cuts it off by finding the action's words in it.
 auto at=text.lastIndexOf(" Select "+action+" ");if(at<0&&HistoryModel::pageRecoveryAction(record)==HistoryModel::RowAction::EditAlbum)at=text.lastIndexOf(QStringLiteral(" Select Edit page "));
 return at<0||text.indexOf(" · ",at)>=0?text:text.left(at);
}
// #2179: a failed page's cause in a few words, for a gallery tile too narrow for its whole first clause:
// "Item 3 changed". Empty when the failure has no short form; the tooltip and accessible text keep the message.
QString pageShortCause(const QJsonObject& record){
 const auto error=record.value("error").toObject();const auto code=error.value("code").toString();const int index=error.value("details").toObject().value("index").toInt(-1);
 if(code==QLatin1String("page_item_changed")&&index>=0)return strings::history::window::item_index_changed(index+1);
 if(code==QLatin1String("page_item_unavailable")&&index>=0)return strings::history::window::item_index_has_no_copy(index+1);
 if(code==QLatin1String("page_too_large"))return strings::history::window::over_the_album_limit();
 return {};
}
// A finished link change's status line: "Link: shared". Each state the resident records has its words; a state
// this build doesn't know shows its code.
QString linkStateFeedback(const QString& state){
 if(state==QLatin1String("shared"))return strings::history::window::link_state_shared();
 if(state==QLatin1String("private"))return strings::history::window::link_state_private();
 if(state==QLatin1String("revoked"))return strings::history::window::link_state_revoked();
 if(state==QLatin1String("failed"))return strings::history::window::link_state_failed();
 if(state==QLatin1String("unknown"))return strings::history::window::link_state_unknown();
 if(state==QLatin1String("changed"))return strings::history::window::link_state_changed();
 if(state==QLatin1String("pending"))return strings::history::window::link_state_pending();
 return strings::history::window::link_state_code(state);
}
QString failureDescription(const QModelIndex& index){const auto record=index.data(HistoryModel::RecordRole).toJsonObject();QStringList parts{record["name"].toString(index.data().toString()),HistoryModel::encryptedLabel(record),HistoryModel::failureLabel(record),index.data(HistoryModel::CreatedRole).toString(),factWords(failureDetailFacts(record)).join(QStringLiteral(" · ")),HistoryModel::retryScope(record)};parts.removeAll({});QString out=parts.value(0);for(int i=1;i<parts.size();++i)out=strings::history::window::spoken_next(out,parts[i]);return out;}
// Beside the actions the detail keeps one line; on a line of its own its facts wrap
// whole, and only a fact wider than the row elides.
void compactFailureDetail(QTextDocument& document,const QModelIndex& index,int width,int skip=0,bool wrap=false){
 const auto font=Ui::font(Ui::Type::technical);QStringList spans;for(const auto& part:factWords(failureDetailFacts(index.data(HistoryModel::RecordRole).toJsonObject())).mid(skip))spans.append(metadataSpan(part,Theme::current().textSecondary,true));
 document.setDocumentMargin(0);document.setDefaultFont(font);document.setHtml(Ui::separatedLines(spans,font,width));auto lines=document.toPlainText().split('\n');auto shown=lines.value(0);if(lines.size()>1&&!wrap)shown+=QChar(0x2026);shown=QFontMetrics(font).elidedText(shown,Qt::ElideRight,qMax(0,width));
 QStringList shownLines{metadataSpan(shown,Theme::current().textSecondary,true,false)};if(wrap)for(int line=1;line<lines.size();++line)shownLines.append(metadataSpan(QFontMetrics(font).elidedText(lines[line],Qt::ElideRight,qMax(0,width)),Theme::current().textSecondary,true,false));
 QTextOption option;option.setWrapMode(QTextOption::NoWrap);document.setDefaultTextOption(option);document.setHtml(shownLines.join("<br/>"));document.setTextWidth(qMax(20,width));
}
class HistoryHeader final:public QWidget {
public:using QWidget::QWidget;
protected:void paintEvent(QPaintEvent*)override{QPainter painter(this);const auto& t=Theme::current();painter.fillRect(rect(),property("inspector").toBool()?t.surface:t.bg);}
};
class HistoryOutcome final:public QLabel {
public:
 explicit HistoryOutcome(QWidget* parent):QLabel(parent){setTextFormat(Qt::RichText);setWordWrap(true);QSizePolicy policy(QSizePolicy::Ignored,QSizePolicy::Preferred);policy.setHeightForWidth(true);setSizePolicy(policy);}
 void setSegments(const QStringList& segments,const QString& plain){segments_=segments;setToolTip(plain);setAccessibleName(plain);setAccessibleDescription(plain);refresh();}
 bool hasHeightForWidth()const override{return true;}
 int heightForWidth(int width)const override{QTextDocument document;document.setDocumentMargin(0);document.setDefaultFont(font());document.setHtml(Ui::separatedLines(segments_,font(),width));document.setTextWidth(qMax(1,width));return int(std::ceil(document.size().height()));}
 QSize sizeHint()const override{return {0,heightForWidth(width())};}
 QSize minimumSizeHint()const override{return {0,fontMetrics().height()};}
protected:void resizeEvent(QResizeEvent* event)override{QLabel::resizeEvent(event);refresh();}
private:
 void refresh(){const auto html=Ui::separatedLines(segments_,font(),contentsRect().width());if(text()!=html){setText(html);updateGeometry();}}
 QStringList segments_;
};
// Returns the facts it shows.
QList<Fact> setHistoryOutcome(QLabel* label,const QJsonObject& group){
 const auto remote=HistoryModel::remoteState(group);const bool failed=HistoryModel::failed(group);auto facts=HistoryModel::statusFacts(group);const auto& t=Theme::current();
 // #2179: a failed page's inspector names its failure code after the headline (page_item_changed and the like).
 if(failed&&HistoryModel::isPage(group)&&!HistoryModel::page(group).value("sharedAgain").toBool()){const auto code=group.value("error").toObject().value("code").toString();if(!code.isEmpty()&&!facts.isEmpty()&&facts.first().role==FactRole::Label)facts.insert(1,Fact{code,FactRole::State,HistoryModel::Tone::Neutral,QStringLiteral("code")});}
 const bool remoteFailed=remote==QLatin1String("deletion_failed")||remote==QLatin1String("sharing_failed");
 Ui::role(label,failed||remoteFailed?"danger":!remote.isEmpty()?"muted":group["uploadStatus"]=="uploaded"?"success":"muted");
 QStringList segments;for(const auto& fact:std::as_const(facts))segments.append(metadataSpan(fact.text,failed?(fact.role==FactRole::Label?t.danger:t.textSecondary):remoteFailed?t.danger:remote.isEmpty()&&group["uploadStatus"]=="uploaded"?t.success:t.textSecondary,true));
 static_cast<HistoryOutcome*>(label)->setSegments(segments,HistoryModel::joined(facts));
 return facts;
}
// A video's poster carries a play glyph and its length, so a still is never
// mistaken for a screenshot (#112).
bool video(const QJsonObject& record){return record["category"]=="videos"||record["mime"].toString().startsWith("video/");}
// forPage leaves out the download sentence: the page reason that follows it says what was lost and why.
// says, when given, gets what the note says as HistoryModel::saidKeys reads it, plus "note:uploaded" when it talks
// about the uploaded file; the inspector's rows leave that out (HistoryModel::inspectorRowSaid).
QString missingLocalCopyHint(const QJsonObject& data,bool forPage=false,QSet<QString>* says=nullptr){
 const auto remote=data["remoteStatus"].toString();enum class Kind{Recording,Image,File};
 const auto kind=video(data)?Kind::Recording:data["mime"].toString().startsWith("image/")?Kind::Image:Kind::File;
 using Words=QString(*)();const auto byKind=[kind](Words recording,Words image,Words file){return kind==Kind::Recording?recording():kind==Kind::Image?image():file();};
 QStringList text{strings::history::copy_hint::none()};bool aboutUpload=QStringList{"removed","already_missing","hidden_version_retained","version_retained"}.contains(remote);
 if(remote=="removed")text<<byKind([](){return strings::history::copy_hint::deleted_recording();},[](){return strings::history::copy_hint::deleted_image();},[](){return strings::history::copy_hint::deleted_file();});
 else if(remote=="already_missing")text<<byKind([](){return strings::history::copy_hint::missing_recording();},[](){return strings::history::copy_hint::missing_image();},[](){return strings::history::copy_hint::missing_file();});
 else if(remote=="hidden_version_retained"||remote=="version_retained")text<<strings::history::copy_hint::version_kept();
 else if(remote=="changed"||remote=="superseded"||data["superseded"].toBool())text<<byKind([](){return strings::history::copy_hint::changed_recording();},[](){return strings::history::copy_hint::changed_image();},[](){return strings::history::copy_hint::changed_file();});
 else if(remote=="pending"||remote=="deleting")text<<(remote=="pending"?strings::history::copy_hint::deletion_pending():strings::history::copy_hint::deletion_running());
 else if(remote=="unknown")text<<strings::history::copy_hint::remote_unknown();
 else if(data["uploadStatus"]=="uploaded"){aboutUpload=!forPage;if(!forPage)text<<byKind([](){return strings::history::copy_hint::download_recording();},[](){return strings::history::copy_hint::download_image();},[](){return strings::history::copy_hint::download_file();});}
 else if(data["uploadStatus"]=="unknown")text<<strings::history::copy_hint::upload_unknown();
 else text<<strings::history::copy_hint::no_upload();
 // The deleted, missing, version and download sentences talk about the uploaded file.
 if(says&&aboutUpload)says->insert(QStringLiteral("note:uploaded"));
 // The row's status leads when it says more than the note: decided by its state keys, never its words.
 const auto remoteState=HistoryModel::remoteState(data),shareState=HistoryModel::remoteState(QJsonObject{{"shareStatus",data["shareStatus"]},{"linkFinishable",data["linkFinishable"]}});
 auto outcome=HistoryModel::statusFacts(data);const bool onlyUploaded=outcome.size()==1&&outcome.first().key==QLatin1String("uploaded");
 if(HistoryModel::failed(data)||(!remoteState.isEmpty()&&remoteState==shareState)||(remoteState.isEmpty()&&data["uploadStatus"]=="uploaded"&&!onlyUploaded)){
  // The local copy's own facts are what the note says next, so they go.
  for(qsizetype k=outcome.size()-1;k>0;--k)if(QStringList{"saved_locally","saved_previously","file_unavailable"}.contains(outcome[k].key))outcome.removeAt(k);
  const auto status=HistoryModel::joined(outcome);
  // A note or a stored message is a sentence already: "Destination changed to Files because … files." takes no
  // second period. Only that stored text is looked at; catalog facts never end a sentence.
  const auto last=outcome.isEmpty()?QString():outcome.last().text;
  const bool sentence=!outcome.isEmpty()&&QStringList{"note","error","cause"}.contains(outcome.last().key)&&!last.isEmpty()&&QStringLiteral(".!?…").contains(last.back());
  if(!status.isEmpty())text.prepend(sentence?status:strings::history::copy_hint::status_sentence(status));
  if(says)*says+=HistoryModel::saidKeys(outcome,data);
 }
 return text.join(' ');
}
void paintVideoBadge(QPainter& p,const QRect& picture,const QString& length){
 p.save();p.setRenderHint(QPainter::Antialiasing);p.setPen(Qt::NoPen);p.setBrush(Theme::mediaScrim());
 const int size=qBound(18,qMin(picture.width(),picture.height())*2/5,48);const QRect circle(picture.center()-QPoint(size/2,size/2),QSize(size,size));
 p.drawEllipse(circle);Ui::icon("play",Theme::onMedia()).paint(&p,circle.adjusted(size/4+size/16,size/4,-size/4+size/16,-size/4));
 if(!length.isEmpty()&&picture.height()>=40){
  auto font=p.font();font.setPixelSize(qBound(10,size/3,13));font.setBold(true);p.setFont(font);const QFontMetrics metrics(font);
  const QSize pill(metrics.horizontalAdvance(length)+10,metrics.height()+2);const QRect box(picture.bottomRight()-QPoint(pill.width()+3,pill.height()+3),pill);
  Ui::paintRoundedBox(&p,box,Theme::mediaScrim(),{},4);p.setPen(Theme::onMedia());p.drawText(box,Qt::AlignCenter,length);
 }
 p.restore();
}
// #2179: a page's thumbnail badge, the page-stack glyph on the media scrim, fixed in its corner.
void paintPageBadge(QPainter& p,const QRect& picture,bool large){
 const int side=qMin(Ui::scaled(large?26:20),qMin(picture.width(),picture.height())),inset=large?space(Space::s):space(Space::xs);if(side<12)return;
 const QRect box(picture.right()-inset-side+1,picture.bottom()-inset-side+1,side,side);
 p.save();p.setRenderHint(QPainter::Antialiasing);Ui::paintRoundedBox(&p,box,Theme::mediaScrim(),{},4);
 const int glyph=side*3/4;Ui::icon("page-stack",Theme::onMedia()).paint(&p,QRect(box.center()-QPoint(glyph/2,glyph/2),QSize(glyph,glyph)));p.restore();
}
// Keep source pixels so resizing an inspector or its dialog refits the image.
class HistoryPreview final:public QLabel {
public:
 explicit HistoryPreview(QWidget* parent):QLabel(parent){}
 QImage image;bool recording=false,thumbnail=false;std::function<void()> activate;QPushButton* expandButton=nullptr;
 void setThumbnail(bool compact){if(thumbnail==compact)return;thumbnail=compact;setAlignment(thumbnail?Qt::AlignLeft|Qt::AlignVCenter:Qt::AlignCenter);refit();updateExpand();}
 void updateExpand(){if(!expandButton)return;const int extent=qMin(width(),height()),side=qMin(Ui::scaled(28),qMax(1,extent-2*space(Space::xs))),inset=qMin(space(Space::s),qMax(0,(extent-side)/2)),glyph=qMax(1,qMin(Ui::scaled(Ui::Metric::icon),side-space(Space::xs)));expandButton->setText(thumbnail?strings::history::window::view_image():QString());expandButton->setIconSize(QSize(glyph,glyph));if(thumbnail){const int left=margin()+qMax(1,height()-2*margin())+space(Space::s);expandButton->setGeometry(left,(height()-side)/2,qMin(expandButton->sizeHint().width(),qMax(1,width()-left-inset)),side);}else expandButton->setGeometry(width()-inset-side,inset,side,side);expandButton->setVisible(expandable());}
 bool expandable()const{return activate&&!image.isNull();}
 // The main window orders Tab once over the controls focusable then, which leaves this preview (unfocusable
 // until an image arrives) after the window's own controls. Each image puts it back after tabAfter (#2240).
 QWidget* tabAfter=nullptr;
 void setImage(const QImage& source,bool isVideo){image=source;recording=isVideo;setFocusPolicy(expandable()?Qt::StrongFocus:Qt::NoFocus);if(expandable()&&tabAfter)QWidget::setTabOrder(tabAfter,this);if(expandable()){QPixmap cursor(28,28);cursor.fill(Qt::transparent);QPainter p(&cursor);p.setRenderHint(QPainter::Antialiasing);QPainterPath zoom;zoom.addEllipse(QRectF(3,3,15,15));zoom.moveTo(16,16);zoom.lineTo(24,24);zoom.moveTo(7,10.5);zoom.lineTo(14,10.5);zoom.moveTo(10.5,7);zoom.lineTo(10.5,14);p.setPen(QPen(Qt::white,4,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));p.drawPath(zoom);p.setPen(QPen(Qt::black,1.8,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));p.drawPath(zoom);p.end();setCursor(QCursor(cursor,10,10));}else unsetCursor();refit();updateExpand();}
 void clearImage(){image={};pressed_=false;setFocusPolicy(Qt::NoFocus);unsetCursor();clear();updateExpand();}
protected:
 bool event(QEvent* event)override{const bool result=QLabel::event(event);if(event->type()==QEvent::Enter||event->type()==QEvent::Leave||event->type()==QEvent::FocusIn||event->type()==QEvent::FocusOut)updateExpand();return result;}
 void resizeEvent(QResizeEvent* event)override{QLabel::resizeEvent(event);refit();updateExpand();}
 void mousePressEvent(QMouseEvent* event)override{pressed_=expandable()&&event->button()==Qt::LeftButton;if(pressed_){pressPosition_=event->position().toPoint();setFocus(Qt::MouseFocusReason);event->accept();}else QLabel::mousePressEvent(event);}
 void mouseReleaseEvent(QMouseEvent* event)override{const bool pressed=std::exchange(pressed_,false);if(pressed&&expandable()&&event->button()==Qt::LeftButton&&rect().contains(event->position().toPoint())&&(event->position().toPoint()-pressPosition_).manhattanLength()<=QApplication::startDragDistance()){activate();event->accept();}else QLabel::mouseReleaseEvent(event);}
 void keyPressEvent(QKeyEvent* event)override{if(expandable()&&(event->key()==Qt::Key_Space||event->key()==Qt::Key_Return||event->key()==Qt::Key_Enter)){if(!event->isAutoRepeat())activate();event->accept();}else QLabel::keyPressEvent(event);}
 void paintEvent(QPaintEvent* event)override{QLabel::paintEvent(event);if(hasFocus()&&expandable()){QPainter painter(this);Ui::paintRoundedBox(&painter,QRectF(rect()).adjusted(1,1,-1,-1),{},Theme::current().accent,7);}}
private:
 bool pressed_=false;QPoint pressPosition_;
 void refit(){if(image.isNull())return;const auto available=contentsRect().size()-QSize(2*margin(),2*margin());auto picture=QPixmap::fromImage(image).scaled(thumbnail?QSize(available.height(),available.height()):available,Qt::KeepAspectRatio,Qt::SmoothTransformation);if(recording){QPainter painter(&picture);paintVideoBadge(painter,QRect(QPoint(),picture.size()),HistoryModel::duration(image.text(HistoryModel::durationKey).toLongLong()));}setPixmap(picture);}
};
// The inspector title is the file name, which can be one run with no break
// opportunity (a hash, or a UUID after "name-", since a hyphen never breaks
// before a digit). It breaks at word boundaries where it can and anywhere where
// it must, so it never sets the pane's minimum width: a wider pane would push
// the close button and Copy link past the window edge, where nobody can click them.
class HistoryTitle final:public QLabel {
public:
 explicit HistoryTitle(QWidget* parent):QLabel(parent){setTextFormat(Qt::PlainText);setWordWrap(true);}
 int heightForWidth(int width)const override{const auto m=contentsMargins();return int(std::ceil(document(width-m.left()-m.right())->size().height()))+m.top()+m.bottom();}
 QSize sizeHint()const override{const auto m=contentsMargins();const int width=int(std::ceil(QFontMetricsF(font()).horizontalAdvance(text())))+m.left()+m.right();return {width,heightForWidth(width)};}
 QSize minimumSizeHint()const override{const auto m=contentsMargins();return {m.left()+m.right(),fontMetrics().height()+m.top()+m.bottom()};}
protected:
 void paintEvent(QPaintEvent*)override{const auto area=contentsRect();auto laidOut=document(area.width());QPainter painter(this);painter.translate(area.topLeft());QAbstractTextDocumentLayout::PaintContext context;context.palette=palette();context.palette.setColor(QPalette::Text,palette().color(foregroundRole()));context.clip=QRectF(0,0,area.width(),area.height());laidOut->documentLayout()->draw(&painter,context);}
private:
 std::unique_ptr<QTextDocument> document(int width)const{
  auto d=std::make_unique<QTextDocument>();
  d->setDocumentMargin(0);
  d->setDefaultFont(font());
  QTextOption option;
  option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
  option.setAlignment(alignment());
  d->setDefaultTextOption(option);
  // Qt treats a hyphen before digits as a minus sign. Give a timestamped
  // filename break opportunities between fields, never inside a number.
  // Only the painted copy changes, so clipboard and accessibility keep the name.
  auto display=text();
  if(Theme::silver()&&!display.contains(' ')&&display.contains('-'))
   display.replace(QLatin1Char('-'),QStringLiteral("-\u200b"));
  d->setPlainText(display);
  d->setTextWidth(qMax(1,width));
  return d;
 }
};
// #2179: a page item's caption in the inspector, elided to two lines; the label keeps the whole text
// (tooltip and accessible name), and line breaks in it are kept.
class HistoryClamp final:public QLabel {
public:
 HistoryClamp(const QString& text,QWidget* parent):QLabel(text,parent){setTextFormat(Qt::PlainText);setWordWrap(true);QSizePolicy policy(QSizePolicy::Ignored,QSizePolicy::Preferred);policy.setHeightForWidth(true);setSizePolicy(policy);setToolTip(text);setAccessibleName(text);}
 bool hasHeightForWidth()const override{return true;}
 int heightForWidth(int width)const override{return int(qMin<qsizetype>(2,qMax<qsizetype>(1,lines(width).size())))*fontMetrics().lineSpacing();}
 QSize sizeHint()const override{return {0,heightForWidth(width()>0?width():Ui::scaled(320))};}
 QSize minimumSizeHint()const override{return {0,fontMetrics().lineSpacing()};}
protected:
 void paintEvent(QPaintEvent*)override{
  QPainter painter(this);painter.setFont(font());painter.setPen(palette().color(foregroundRole()));const auto shown=lines(width());const QFontMetrics metrics(font());
  for(int line=0;line<qMin<qsizetype>(2,shown.size());++line){auto text=shown[line];if(line==1&&shown.size()>2)text=metrics.elidedText(shown.mid(1).join(' ').simplified()+QChar(0x2026),Qt::ElideRight,width());painter.drawText(QRect(0,line*metrics.lineSpacing(),width(),metrics.lineSpacing()),Qt::AlignLeft|Qt::AlignVCenter,text);}
 }
private:
 QStringList lines(int width)const{
  auto text=this->text();text.replace(QLatin1Char('\n'),QChar::LineSeparator);QTextLayout layout(text,font());QTextOption option;option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);layout.setTextOption(option);QStringList result;
  layout.beginLayout();while(true){auto line=layout.createLine();if(!line.isValid())break;line.setLineWidth(qMax(1,width));result.append(text.mid(line.textStart(),line.textLength()).remove(QChar::LineSeparator).trimmed());}layout.endLayout();return result;
 }
};
class HistoryLink final:public QLineEdit {
public:explicit HistoryLink(QWidget* parent):QLineEdit(parent){}
protected:
 void paintEvent(QPaintEvent* event)override{
  if(hasFocus()||text().isEmpty()){QLineEdit::paintEvent(event);return;}
  QPainter painter(this);QStyleOptionFrame option;initStyleOption(&option);style()->drawPrimitive(QStyle::PE_PanelLineEdit,&option,&painter,this);
  const auto area=style()->subElementRect(QStyle::SE_LineEditContents,&option,this).adjusted(2,0,-2-textMargins().right(),0);painter.setClipRect(area);painter.setFont(font());painter.setPen(palette().color(isEnabled()?QPalette::Active:QPalette::Disabled,QPalette::Text));painter.drawText(area,Qt::AlignLeft|Qt::AlignVCenter,fontMetrics().elidedText(text(),Qt::ElideMiddle,area.width()));
 }
};
// The link and its verb share one raised outline; text entry and copying stay native.
class HistoryLinkBar final:public QWidget {
public:explicit HistoryLinkBar(QWidget* parent):QWidget(parent){setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);setFixedHeight(Ui::scaled(Ui::Metric::control));}
protected:void paintEvent(QPaintEvent*)override{if(property("standalone").toBool())return;QPainter painter(this);Ui::paintRoundedBox(&painter,rect(),Theme::current().surfaceRaised,Ui::controlStroke(),Ui::Metric::radius);}
};
class HistoryLinkCopy final:public QPushButton {
public:explicit HistoryLinkCopy(QWidget* parent):QPushButton(strings::history::window::copy_link(),parent){auto refresh=[this]{setProperty("uiPrimaryFill",Theme::silver()?QColor():Theme::scheme()==Theme::Scheme::Dark?QColor(0xD6D5CF):QColor());update();};refresh();connect(&Theme::Notifier::instance(),&Theme::Notifier::changed,this,refresh);}
protected:void paintEvent(QPaintEvent* event)override{if(property("standalone").toBool()){QPushButton::paintEvent(event);return;}
 QPainter painter(this);QStyleOptionButton option;initStyleOption(&option);const auto label=option.rect;option.rect.adjust(-Ui::Metric::radius,0,0,0);style()->drawControl(QStyle::CE_PushButtonBevel,&option,&painter,this);option.rect=label;style()->drawControl(QStyle::CE_PushButtonLabel,&option,&painter,this);painter.setPen(Ui::controlStroke());painter.drawLine(0,0,0,height()-1);}
};
// Keep one action row, dropping labels as a group when their measured widths do not fit.
class HistoryActionRow final:public QWidget {
public:explicit HistoryActionRow(QWidget* parent):QWidget(parent){setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);}
protected:
 // Show too: buttons shown or hidden while the row was hidden post no layout request, so labels dropped for
 // a wider set of buttons would otherwise stay dropped.
 bool event(QEvent* event)override{const bool result=QWidget::event(event);if(event->type()==QEvent::Resize||event->type()==QEvent::LayoutRequest||event->type()==QEvent::Show)if(auto* box=qobject_cast<QBoxLayout*>(layout())){int required=0,count=0;QList<QPushButton*> buttons;for(int i=0;i<box->count();++i)if(auto* widget=box->itemAt(i)->widget();widget&&!widget->isHidden()){if(auto* button=qobject_cast<QPushButton*>(widget)){if(!button->property("historyLabel").isValid())button->setProperty("historyLabel",button->text());QStyleOptionButton option;option.initFrom(button);option.text=button->property("historyLabel").toString();option.icon=button->icon();option.iconSize=button->iconSize();required+=button->style()->sizeFromContents(QStyle::CT_PushButton,&option,QSize(),button).width();buttons.append(button);}else required+=widget->sizeHint().width();++count;}required+=qMax(0,count-1)*box->spacing();const bool labels=width()>=required;for(auto* button:buttons){const auto text=labels?button->property("historyLabel").toString():QString{};if(button->text()!=text)button->setText(text);}setProperty("labelsVisible",labels);}return result;}
};
// A minimum-date sentinel leaves date entry and calendar navigation native.
class HistoryDate final:public QDateEdit {
public:explicit HistoryDate(QWidget* parent):QDateEdit(parent){Ui::leaveWheelToPane(this);setMinimumDate(QDate(1752,9,14));setSpecialValueText(strings::history::window::any_date());setCalendarPopup(true);setDate(minimumDate());calendarWidget()->installEventFilter(this);}
protected:
 void stepBy(int steps)override{if(date()==minimumDate())setDate(QDate::currentDate());else QDateEdit::stepBy(steps);}
 bool eventFilter(QObject* object,QEvent* event)override{if(object==calendarWidget()&&event->type()==QEvent::Show&&date()==minimumDate()){const auto today=QDate::currentDate();calendarWidget()->setCurrentPage(today.year(),today.month());}return QDateEdit::eventFilter(object,event);}
};
// Real label/value widgets keep selection native and share one measured gutter.
class HistorySummary final:public QWidget {
public:
 explicit HistorySummary(QWidget* parent):QWidget(parent){grid_=new QGridLayout(this);grid_->setContentsMargins(0,0,0,0);grid_->setHorizontalSpacing(space(Space::m));grid_->setVerticalSpacing(space(Space::s));setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);}
 // fileRow: the field holding the file's name, which elides in its middle instead of wrapping; -1 for none.
 void setFields(const QList<std::pair<QString,QString>>& fields,int fileRow=-1){
  while(auto* item=grid_->takeAt(0)){delete item->widget();delete item;}labels_.clear();values_.clear();QStringList text;int index=0;
  for(const auto& [key,value]:fields){auto* label=new QLabel(key,this);Ui::role(label,"meta");QLabel* content;if(index==fileRow){auto* file=new Ui::ElidedLabel(this);file->setElideMode(titleElision(value));file->setText(value);file->setObjectName("historyFileValue");content=file;}else content=new QLabel(value,this);Ui::role(content,"body");content->setAlignment(Qt::AlignLeft|Qt::AlignTop);content->setTextFormat(Qt::PlainText);content->setWordWrap(index!=fileRow);content->setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);// A wrapped value is as tall as its text at the column's width: setSizePolicy would drop the height-for-width
  // that setWordWrap set, and the label's own size hint then wraps a longer value onto two lines (uneven rows).
  {QSizePolicy policy(QSizePolicy::Ignored,QSizePolicy::Preferred);policy.setHeightForWidth(index!=fileRow);content->setSizePolicy(policy);}content->setMinimumWidth(0);content->setAccessibleName(strings::history::window::field(key,value));content->setToolTip(value);labels_.append(label);values_.append(content);text.append(strings::history::window::field(key,value));++index;}
  setProperty("text",text.join("\n"));setAccessibleDescription(text.join("\n"));arrange();for(auto* label:std::as_const(labels_))label->show();for(auto* value:std::as_const(values_))value->show();updateGeometry();
 }
protected:void resizeEvent(QResizeEvent* event)override{QWidget::resizeEvent(event);arrange();}
private:
 void arrange(){
  const int gutter=Ui::scaled(96);const bool stacked=width()<gutter+space(Space::m)+Ui::scaled(140);
  while(auto* item=grid_->takeAt(0)){delete item;}grid_->setColumnMinimumWidth(0,stacked?0:gutter);grid_->setColumnStretch(0,stacked?1:0);grid_->setColumnStretch(1,stacked?0:1);
  for(int i=0;i<labels_.size();++i){labels_[i]->setWordWrap(true);labels_[i]->setFixedWidth(stacked?width():gutter);labels_[i]->setAlignment(Qt::AlignLeft|Qt::AlignTop);labels_[i]->setContentsMargins(0,stacked?0:qMax(0,values_[i]->fontMetrics().ascent()-labels_[i]->fontMetrics().ascent()),0,0);grid_->addWidget(labels_[i],stacked?2*i:i,0,Qt::AlignLeft|Qt::AlignTop);grid_->addWidget(values_[i],stacked?2*i+1:i,stacked?0:1,Qt::AlignTop);}
  setProperty("stacked",stacked);
 }
 QGridLayout* grid_;QList<QLabel*> labels_,values_;
};
// One filter's editor under its chip or Filter: the same control the panel holds,
// lent for as long as the editor is open (closed returns it). It floats inside
// the window rather than as a popup, so keyboard focus stays with the window;
// Esc, a click elsewhere or focus moving away closes it.
class HistoryFilterEditor final:public QFrame {
public:
 explicit HistoryFilterEditor(QWidget* parent):QFrame(parent){setAttribute(Qt::WA_DeleteOnClose);setAutoFillBackground(false);connect(qApp,&QApplication::focusChanged,this,[this](QWidget*,QWidget* now){if(isVisible()&&now&&!isAncestorOf(now)&&now->window()==window())QTimer::singleShot(0,this,[this]{if(isVisible()&&!isAncestorOf(QApplication::focusWidget())&&!QApplication::activePopupWidget())close();});});window()->installEventFilter(this);}
 std::function<void()> closed;
protected:
 void paintEvent(QPaintEvent*)override{QPainter painter(this);const auto& t=Theme::current();Ui::paintRoundedBox(&painter,rect(),t.surfaceRaised,t.border,Ui::Metric::radius);}
 void keyPressEvent(QKeyEvent* event)override{if(event->key()==Qt::Key_Escape){close();event->accept();return;}QFrame::keyPressEvent(event);}
 bool eventFilter(QObject* object,QEvent* event)override{if(object==window()&&event->type()==QEvent::Resize)close();if(event->type()==QEvent::MouseButtonPress&&isVisible()){if(auto* widget=qobject_cast<QWidget*>(object);widget&&widget->window()==window()&&!isAncestorOf(widget)&&widget!=this)QTimer::singleShot(0,this,[this]{close();});}return QFrame::eventFilter(object,event);}
 void showEvent(QShowEvent* event)override{QFrame::showEvent(event);qApp->installEventFilter(this);}
 void hideEvent(QHideEvent* event)override{QFrame::hideEvent(event);qApp->removeEventFilter(this);if(auto done=std::exchange(closed,{}))done();}
};
// A filter chip: "Destination: Proton Drive" opens the filter's editor; × removes it.
class HistoryChipLabel final:public QToolButton {
public:
 HistoryChipLabel(const QString& key,const QString& value,QWidget* parent):QToolButton(parent),key_(key),value_(value){setText(key+": "+value);setProperty("visualRole","quiet");setProperty("uiFlush",true);setFocusPolicy(Qt::StrongFocus);setCursor(Qt::PointingHandCursor);}
 QSize sizeHint()const override{const QFontMetrics metrics(font());return {space(Space::m)+metrics.horizontalAdvance(key_+": ")+metrics.horizontalAdvance(value_)+space(Space::xs),Ui::scaled(Ui::Metric::control)};}
 QSize minimumSizeHint()const override{return sizeHint();}
protected:
 void paintEvent(QPaintEvent*)override{
  QPainter painter(this);QStyleOptionToolButton option;initStyleOption(&option);option.text.clear();option.icon={};style()->drawComplexControl(QStyle::CC_ToolButton,&option,&painter,this);
  const auto& t=Theme::current();const QFontMetrics metrics(font());const auto key=key_+": ";const int left=space(Space::m),keyWidth=metrics.horizontalAdvance(key);
  Ui::paintText(painter,QRectF(left,0,keyWidth+1,height()),key,t.textSecondary,font(),Qt::AlignLeft|Qt::AlignVCenter,Qt::ElideNone);
  Ui::paintText(painter,QRectF(left+keyWidth,0,qMax(0,width()-left-keyWidth),height()),value_,t.text,font());
 }
private:QString key_,value_;
};
class HistoryFilterChip final:public QWidget {
public:
 HistoryFilterChip(const QString& key,const QString& value,QWidget* parent):QWidget(parent){
  setFixedHeight(Ui::scaled(Ui::Metric::control));auto* row=new QHBoxLayout(this);row->setContentsMargins(1,1,space(Space::xs),1);row->setSpacing(0);
  edit=new HistoryChipLabel(key,value,this);row->addWidget(edit);remove=Ui::toolButton({},{},"quiet",this);remove->setIcon(Ui::chromeIcon("close"));remove->setIconSize(QSize(Ui::scaled(12),Ui::scaled(12)));remove->setFixedSize(Ui::scaled(24),Ui::scaled(24));row->addWidget(remove,0,Qt::AlignVCenter);
 }
 QToolButton *edit=nullptr,*remove=nullptr;
protected:void paintEvent(QPaintEvent*)override{QPainter painter(this);Ui::paintRoundedBox(&painter,rect(),Theme::current().surfaceRaised,Ui::controlStroke(),Ui::Metric::radius);}
};
// Chips in at most two lines: what does not fit folds into "+N more", which opens
// the panel of every filter; Clear filters ends the row.
class HistoryChipRow final:public QWidget {
public:
 explicit HistoryChipRow(QWidget* parent):QWidget(parent){QSizePolicy policy(QSizePolicy::Preferred,QSizePolicy::Fixed);policy.setHeightForWidth(true);setSizePolicy(policy);}
 void setItems(const QList<QWidget*>& chips,QToolButton* more,QWidget* trailing){chips_=chips;more_=more;trailing_=trailing;arrange(width(),true);updateGeometry();}
 bool hasHeightForWidth()const override{return true;}
 int heightForWidth(int width)const override{return const_cast<HistoryChipRow*>(this)->arrange(width,false);}
 QSize sizeHint()const override{return {Ui::scaled(400),heightForWidth(width()>0?width():Ui::scaled(800))};}
 QSize minimumSizeHint()const override{return {0,heightForWidth(width()>0?width():Ui::scaled(800))};}
 int folded()const{return folded_;}
protected:void resizeEvent(QResizeEvent* event)override{QWidget::resizeEvent(event);arrange(width(),true);}
private:
 int arrange(int width,bool apply){
  const auto margins=contentsMargins();const int available=qMax(1,width-margins.left()-margins.right()),gap=space(Space::s),line=Ui::scaled(Ui::Metric::control);
  const auto place=[&](const QList<QWidget*>& items,QList<QRect>* rects){int x=0,lines=1;for(auto* item:items){const int w=qMin(available,item->sizeHint().width());if(x>0&&x+w>available){++lines;x=0;}if(rects)rects->append(QRect(margins.left()+x,margins.top()+(lines-1)*(line+gap),w,line));x+=w+gap;}return lines;};
  const auto label=more_?more_->text():QString{};int shown=chips_.size();QList<QWidget*> items;
  for(;shown>=0;--shown){items=chips_.mid(0,shown);if(shown<chips_.size()&&more_){more_->setText(strings::history::window::shown_more(chips_.size()-shown));items.append(more_);}if(trailing_)items.append(trailing_);if(place(items,nullptr)<=2||shown==0)break;}
  QList<QRect> rects;const int lines=items.isEmpty()?0:place(items,&rects);
  if(!apply&&more_)more_->setText(label);
  if(apply){folded_=chips_.size()-shown;for(int i=0;i<chips_.size();++i)chips_[i]->setVisible(i<shown);if(more_)more_->setVisible(shown<chips_.size());for(int i=0;i<items.size();++i){items[i]->setGeometry(rects[i]);items[i]->show();}}
  return lines?margins.top()+lines*line+(lines-1)*gap+margins.bottom():0;
 }
 QList<QWidget*> chips_;QToolButton* more_=nullptr;QWidget* trailing_=nullptr;int folded_=0;
};
class HistoryCategoryDelegate final:public QStyledItemDelegate {
public:explicit HistoryCategoryDelegate(QObject* parent):QStyledItemDelegate(parent),navigation_(nullptr){}
 QSize sizeHint(const QStyleOptionViewItem& option,const QModelIndex& index)const override{if(index.flags()==Qt::NoItemFlags)return {0,9};auto measured=option;measured.rect.setWidth(static_cast<QListWidget*>(parent())->viewport()->width());auto size=navigation_.sizeHint(measured,index);if(parent()->property("denseHistory").toBool()&&size.height()<=Ui::scaled(Ui::Metric::navRow))size.setHeight(qMax(36,QFontMetrics(Ui::font()).height()+16));return size;}
 void paint(QPainter* painter,const QStyleOptionViewItem& option,const QModelIndex& index)const override{if(index.flags()==Qt::NoItemFlags){painter->save();painter->setPen(Theme::current().border);painter->drawLine(option.rect.left()+2,option.rect.center().y(),option.rect.right()-2,option.rect.center().y());painter->restore();}else navigation_.paint(painter,option,index);}
private:Ui::NavigationDelegate navigation_;
};
// Right of a wide row's text: its visible recovery action, the time column and
// a slot reserved for copy and more, independently of hover and focus.
struct Columns {QRect item,created,primary,actions;};
Columns historyColumns(const QRect& row,int timeWidth,int primary=0){
 Columns c;const int h=Ui::scaled(28),slot=2*h+space(Space::xs);
 c.actions=QRect(row.right()-slot+1,row.top(),slot,row.height());
 const int timeRight=c.actions.left()-space(Space::m);c.created=QRect(timeRight-timeWidth,row.top(),timeWidth,row.height());
 int textRight=c.created.left()-space(Space::l);if(primary){c.primary=QRect(textRight-primary,row.top(),primary,row.height());textRight=c.primary.left()-space(Space::l);}
 c.item=QRect(row.left(),row.top(),qMax(0,textRight-row.left()),row.height());return c;
}
// Row metrics follow only the application font and the UI family, and the
// list asks for them many times per row in every frame (#1064).
class FontMetric {
public:
 template<class Compute> int operator()(Compute compute){const auto font=QApplication::font();const auto family=Ui::uiFamily();if(!valid_||font!=font_||family!=family_){font_=font;family_=family;value_=compute();valid_=true;}return value_;}
private:QFont font_;QString family_;int value_=0;bool valid_=false;
};
// A day section's heading: 16 px semibold with its count beside it. The first
// sits under the header's own margin; every later day gets a hairline and 12 px
// of extra space above.
int dayHeadingLine(){static FontMetric memo;return memo([]{return qMax(Ui::lineHeight(Ui::Type::section),QFontMetrics(Ui::font(Ui::Type::section,true)).height());});}
int dayHeadingHeight(bool first=false){return (first?0:space(Space::m)+1+space(Space::l))+dayHeadingLine()+space(Space::xs);}
// The heading pinned over the list while its rows scroll under it.
int pinnedHeadingHeight(){return space(Space::s)+dayHeadingLine()+space(Space::s)+1;}
void paintDayHeading(QPainter& p,const QRect& line,const QString& title,const QString& count){
 const auto& t=Theme::current();const auto font=Ui::font(Ui::Type::section,true),note=Ui::font(Ui::Type::caption);const QFontMetricsF metrics(font);
 const auto shown=metrics.elidedText(title,Qt::ElideRight,line.width());const qreal width=metrics.horizontalAdvance(shown);
 Ui::paintText(p,QRectF(line.left(),line.top(),width+1,line.height()),shown,t.text,font,Qt::AlignLeft|Qt::AlignVCenter,Qt::ElideNone);
 if(!count.isEmpty()&&width+space(Space::s)<line.width()){const qreal baseline=Ui::opticalBaseline(metrics,shown,line.center().y()+0.5);p.save();p.setFont(note);p.setPen(t.textMuted);p.drawText(QPointF(line.left()+width+space(Space::s),baseline),QFontMetricsF(note).elidedText(count,Qt::ElideRight,line.width()-width-space(Space::s)));p.restore();}
}
// The time column fits the widest text it can show at this locale and text
// size: relative times, the short time of day, and Failed uploads' dates.
int timeColumnWidth(bool dates){
 static FontMetric plain,dated;
 auto measure=[dates]{const QFontMetrics metrics(Ui::font(Ui::Type::technical));int widest=0;const QDateTime now=QDateTime::currentDateTime();
  QStringList samples{strings::history::model::just_now(),strings::history::model::minutes_ago(59)};for(const int hour:{0,11,12,23})samples.append(HistoryModel::timeColumn(QDateTime(QDate::currentDate().addDays(-1),QTime(hour,59)),false));
  if(dates)for(int month=1;month<=12;++month){const QDateTime when(QDate(now.date().year()-1,month,28),QTime(23,59));samples.append(HistoryModel::timeColumn(when,true));}
  for(const auto& sample:samples)widest=qMax(widest,metrics.horizontalAdvance(sample));return widest+2;};
 return dates?dated(measure):plain(measure);
}
// Compact targets follow text enlargement.
int actionHeight(){return Ui::scaled(28);}
constexpr int historyThumbWidth=96,historyThumbHeight=60;
int rowTextInset(){return space(Ui::scaled(100)>125?Space::xs:Space::s);}
int compactTextInset(){return Ui::scaled(100)>125?qMin(space(Space::xs),Ui::Metric::space):rowTextInset();}
QFont historyTitleFont(bool selected=false){auto font=Ui::font(Ui::Type::body);font.setWeight(selected?QFont::DemiBold:QFont::Medium);return font;}
int compactMetadataGap(){static FontMetric memo;return memo([]{return Ui::scaled(100)>125?qMin(space(Space::xs),Ui::Metric::space):qMax(space(Space::xs),(actionHeight()-QFontMetrics(Ui::font(Ui::Type::technical)).height())/2);});}
int compactDetailGap(){return qMax(compactMetadataGap(),(actionHeight()-QFontMetrics(Ui::font(Ui::Type::technical)).height()+1)/2);}
int rowContentHeight(){static FontMetric memo;return memo([]{const int title=QFontMetrics(historyTitleFont()).height(),meta=QFontMetrics(Ui::font(Ui::Type::technical)).height();return qMax(Ui::Metric::historyRow,qMax(historyThumbHeight+4,qMax(title+meta+space(Space::xs)+2*compactTextInset()+4,compactTextInset()+title+compactMetadataGap()+(meta+actionHeight()+1)/2+4)));});}
// Compact insets leave room for the taller outcome without losing a whole row.
int galleryTextHeight(){return QFontMetrics(historyTitleFont()).height()+space(Space::s)+2*QFontMetrics(Ui::font(Ui::Type::technical)).height()+space(Space::s)+actionHeight();}
// The picture spends only the space left after the caption and status lines.
int galleryPicture(int cardWidth,int cardHeight){return qMax(1,qMin((cardWidth-2)*10/16,cardHeight-1-2*space(Space::m)-galleryTextHeight()));}
}
namespace {
// Facts that fit width when shown joined with " · ": the cut one becomes a fragment ending in "…". keepStyle: the
// fragment keeps the style of the fact it was cut from (the first fact when nothing of it is left); else it is
// plain, keyed "elided". A cut inside a separator joins the fact before it, plain. Decided by position, never by words.
QList<Fact> elidedFacts(const QList<Fact>& facts,const QFontMetrics& metrics,int width,bool keepStyle){
 const auto joined=HistoryModel::joined(facts);const auto elided=metrics.elidedText(joined,Qt::ElideRight,width);
 if(elided==joined)return facts;
 if(elided.isEmpty())return {};
 const auto body=elided.chopped(1);const auto plain=[](QString text){return Fact{std::move(text),FactRole::State,HistoryModel::Tone::Neutral,QStringLiteral("elided")};};
 QList<Fact> kept;qsizetype at=0;
 for(qsizetype k=0;k<facts.size();++k){
  const qsizetype end=at+facts[k].text.size();
  if(body.size()>=end+3){kept.append(facts[k]);at=end+3;continue;}
  if(body.size()>end){kept.append(plain(body.mid(at)+QChar(0x2026)));return kept;}
  auto fragment=facts[k];fragment.text=body.mid(at)+QChar(0x2026);
  if(!keepStyle)fragment=plain(fragment.text);else if(at==body.size()&&!facts.isEmpty()){const auto text=fragment.text;fragment=facts.first();fragment.text=text;}
  kept.append(fragment);return kept;
 }
 return kept;
}
}
void HistoryWindow::metadataDocument(QTextDocument& document,const QModelIndex& index,int width,bool createdColumn,bool bounded,bool compact,bool separated,int failureFacts,bool gallery){
 document.setDocumentMargin(0);document.setDefaultFont(Ui::font(Ui::Type::technical));QTextOption option;option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);document.setDefaultTextOption(option);
 const auto record=index.data(HistoryModel::RecordRole).toJsonObject();const auto& t=Theme::current();const bool failed=HistoryModel::failed(record);
 // What the row says, as facts: a failed row's status, else its detail line. Every choice below reads their roles,
 // tones and keys, never their words.
 auto facts=failed?HistoryModel::statusFacts(record):rowFactsOf(index);
 if(failed)for(auto& fact:facts)fact.outcome=true;
 Q_UNUSED(createdColumn);
 // A wide row's one detail line: kind · size · destination · state. State
 // words are never cut; the destination elides first (or goes, rather than
 // shrink below its first word), then the size and the file count go, and
 // last the kind by the destination's rule, so no "Re…" stub is left.
 if(bounded&&!compact&&!separated&&!failed){
  // Which parts may give way: 0 kind, 1 size, 2 file count, 3 destination; the rest are state words.
  QList<std::pair<int,Fact>> shown;bool seenDestination=false;
  for(const auto& fact:std::as_const(facts)){if(fact.text.isEmpty())continue;int role=4;
   if(fact.role==FactRole::Kind)role=0;else if(fact.role==FactRole::Size)role=1;else if(fact.role==FactRole::Count)role=2;else if(fact.role==FactRole::Destination&&!seenDestination){role=3;seenDestination=true;}
   shown.append({role,fact});}
  // #2179: a titled page's card in the gallery reads items · size · state, an untitled one size · state, since
  // its name already counts its items; its glyph says page.
  if(gallery&&HistoryModel::isPage(record)){shown.erase(std::remove_if(shown.begin(),shown.end(),[](const auto& part){return part.first==0||part.first==3;}),shown.end());
   const int items=HistoryModel::untitledPage(record)?0:HistoryModel::pageItemCount(record);if(items>0&&std::none_of(shown.begin(),shown.end(),[](const auto& part){return part.first==2;}))shown.prepend({2,Fact{strings::history::window::album_items(items),FactRole::Count}});}
  const auto html=[&](const QList<std::pair<int,Fact>>& line){QStringList spans;for(const auto& [role,fact]:line)spans.append(factSpan(fact,t.textMuted,role==4&&fact.outcome));return spans.join(separatorSpan(t.textMuted));};
  const auto measure=[&](const QList<std::pair<int,Fact>>& line){QTextDocument probe;probe.setDocumentMargin(0);probe.setDefaultFont(document.defaultFont());probe.setHtml(html(line));return probe.idealWidth();};
  const auto without=[&](int role){auto line=shown;line.erase(std::remove_if(line.begin(),line.end(),[role](const auto& part){return part.first==role;}),line.end());return line;};
  if(measure(shown)>width){
   const auto rest=without(3);const qreal spare=width-measure(rest)-QFontMetricsF(document.defaultFont()).horizontalAdvance(" · ");const QFontMetrics metrics(document.defaultFont());
   for(auto& [role,fact]:shown)if(role==3){const auto elided=metrics.elidedText(fact.text,Qt::ElideRight,int(spare));const auto first=fact.text.section(' ',0,0);fact.text=elided.size()>first.size()||elided==fact.text?elided:QString{};}
   shown=without(-1);shown.erase(std::remove_if(shown.begin(),shown.end(),[](const auto& part){return part.second.text.isEmpty();}),shown.end());
   for(const int role:{1,2})if(measure(shown)>width)shown=without(role);
   if(measure(shown)>width)for(auto& [role,fact]:shown)if(role==0){const auto others=without(0);const auto elided=metrics.elidedText(fact.text,Qt::ElideRight,qMax(0,int(width-measure(others)-metrics.horizontalAdvance(" · "))));const auto first=fact.text.section(' ',0,0);fact.text=elided.size()>first.size()||elided==fact.text?elided:QString{};}
   shown.erase(std::remove_if(shown.begin(),shown.end(),[](const auto& part){return part.second.text.isEmpty();}),shown.end());
  }
  option.setWrapMode(QTextOption::NoWrap);document.setDefaultTextOption(option);document.setHtml(html(shown));document.setTextWidth(qMax(20,width));return;
 }
 if(compact){
  // Its status facts (a failed row: its label and the first failureFacts facts after it) are kept before the
  // kind, size and destination, which give way first; the status elides last, then the time stays alone.
  const Fact created{index.data(HistoryModel::CreatedRole).toString()};
  QList<Fact> status;
  if(failed){status={Fact{HistoryModel::failureLabel(record),FactRole::Label,HistoryModel::Tone::Danger,QStringLiteral("failure")}};status+=failureDetailFacts(record).mid(0,failureFacts);}
  else for(const auto& fact:std::as_const(facts))if(!fact.text.isEmpty()&&fact.role!=FactRole::Kind&&fact.role!=FactRole::Size&&fact.role!=FactRole::Destination)status.append(fact);
  const QFontMetrics metrics(Ui::font(Ui::Type::technical));
  // One shown piece: a fact, and whether it is one of the status facts (secondary colour, outcome font).
  using Piece=std::pair<Fact,bool>;
  const auto span=[&](const Piece& piece){return factSpan(piece.first,piece.second?t.textSecondary:t.textMuted,piece.second);};
  const auto htmlOf=[&](const QList<Piece>& shown){QStringList spans;for(const auto& piece:shown)if(!piece.first.text.isEmpty())spans.append(span(piece));return spans.join(separatorSpan(t.textSecondary));};
  const auto measured=[&](const QList<Piece>& shown){QTextDocument measure;measure.setDocumentMargin(0);measure.setDefaultFont(document.defaultFont());measure.setHtml(htmlOf(shown));return measure.idealWidth();};
  QList<Piece> shown;
  if(!failed)for(const auto& fact:std::as_const(facts))if(!fact.text.isEmpty()&&(fact.role==FactRole::Kind||fact.role==FactRole::Size))shown.append({fact,false});
  const auto destination=std::find_if(facts.cbegin(),facts.cend(),[](const Fact& fact){return fact.role==FactRole::Destination;});
  if(!failed&&destination!=facts.cend()&&!destination->text.isEmpty())shown.append({*destination,false});
  for(const auto& fact:std::as_const(status))shown.append({fact,true});
  if(!created.text.isEmpty())shown.append({created,false});
  for(const auto role:{FactRole::Destination,FactRole::Size,FactRole::Kind})if(measured(shown)>width)
   shown.erase(std::remove_if(shown.begin(),shown.end(),[role](const Piece& piece){return !piece.second&&piece.first.role==role;}),shown.end());
  if(!status.isEmpty()&&measured(shown)>width){
   shown.erase(std::remove_if(shown.begin(),shown.end(),[](const Piece& piece){return piece.second;}),shown.end());
   const int reserved=created.text.isEmpty()?0:int(std::ceil(measured({{created,false}})))+metrics.horizontalAdvance(" · ");
   QList<Piece> shortened;for(const auto& fact:elidedFacts(status,metrics,qMax(0,width-reserved),true))shortened.append({fact,fact.key!=QLatin1String("elided")});
   shown=shortened+shown;
  }
  option.setWrapMode(QTextOption::NoWrap);document.setDefaultTextOption(option);document.setHtml(htmlOf(shown));document.setTextWidth(qMax(20,width));return;
 }
 if(bounded&&!failed)facts=elidedFacts(facts,QFontMetrics(document.defaultFont()),qMax(20,width),false);
 if(failed&&!separated){
  // Something to read before going on: body size, the destination in the label.
  auto line=rowFactsOf(index);if(line.isEmpty())line=HistoryModel::statusFacts(record);
  if(!line.isEmpty())line.last().text=withoutNextStep(record,line.last().text);
  const auto label=line.value(0).text;const auto detail=failurePhrases(line.mid(1),true);const auto body=Ui::font(Ui::Type::body);document.setDefaultFont(body);
  document.setHtml("<span style=\"color:"+t.danger.name()+";font-size:"+QString::number(body.pixelSize())+"px\">"+label.toHtmlEscaped()+"</span><span style=\"color:"+t.textSecondary.name()+";font-size:"+QString::number(body.pixelSize())+"px\">"+detail.toHtmlEscaped()+"</span>");
 }
 else if(!failed){QStringList spans;for(const auto& fact:std::as_const(facts))if(!fact.text.isEmpty())spans.append(factSpan(fact,t.textMuted,fact.outcome));document.setHtml(spans.join(separatorSpan(t.textMuted)));}
 if(separated){QStringList spans;for(const auto& fact:std::as_const(facts))if(!fact.text.isEmpty())spans.append(factSpan(fact,failed?t.textSecondary:t.textMuted,failed||fact.outcome));option.setWrapMode(QTextOption::NoWrap);document.setDefaultTextOption(option);document.setHtml(Ui::separatedLines(spans,Ui::font(Ui::Type::technical),width));}document.setTextWidth(qMax(20,width));
 if(failed){
  const auto created=index.data(HistoryModel::CreatedRole).toString();if(created.isEmpty())return;
  // The time has its own column beside a wide row.
  if(!separated)return;
  // Age spends only spare metadata space; it never displaces failure details.
  const auto original=document.toHtml();const qreal available=document.size().height();
  {QStringList spans;for(const auto& fact:std::as_const(facts))if(!fact.text.isEmpty())spans.append(factSpan(fact,t.textSecondary,true));spans.append(metadataSpan(created,t.textMuted));document.setHtml(Ui::separatedLines(spans,Ui::font(Ui::Type::technical),width));}
  document.setTextWidth(qMax(20,width));document.size();if(document.begin().layout()->lineCount()>2)document.setHtml(original);
 }
}
namespace {
// The row's body: right of the thumbnail in a list, under it in a gallery tile.
QRect rowBody(const QRect& outer,bool gallery,int heading){
 const auto card=gallery?outer.adjusted(space(Space::s),space(Space::s),-space(Space::s),-space(Space::s)):outer.adjusted(space(Space::s),heading+2,-space(Space::s),-2);
 if(gallery){const int top=card.top()+1+galleryPicture(card.width(),card.height())+space(Space::m);return QRect(card.left()+space(Space::l),top,card.width()-2*space(Space::l),qMax(0,card.bottom()-top+1));}
 const int left=card.left()+space(Space::s)+historyThumbWidth+space(Space::l);
 return QRect(left,card.top(),card.right()-space(Space::s)-left+1,rowContentHeight()-4);
}

}
QRect HistoryWindow::failureTextArea(const QSize& row,bool gallery,bool dayHeading){
 const auto body=rowBody(QRect(QPoint(),row),gallery,gallery||!dayHeading?0:dayHeadingHeight());
 const auto title=historyTitleFont(),meta=Ui::font(Ui::Type::technical);
 const bool compact=!gallery&&body.width()<Ui::scaled(480);
 const int top=body.top()+(gallery?0:compact?compactTextInset():rowTextInset())+QFontMetrics(title).height();
 const int extra=compact?compactMetadataGap()+compactDetailGap()+QFontMetrics(meta).height():6;
 return {body.left(),top+extra,qMax(20,body.width()),QFontMetrics(meta).height()};
}
namespace {
// Painted rows retain native selection and expose their commands to assistive technology.
class AccessibleHistoryItem final:public QAccessibleInterface,public QAccessibleActionInterface {
public:
 AccessibleHistoryItem(QListView* view,const QModelIndex& index,std::function<void(const QModelIndex&)> primary):view_(view),index_(index),primary_(std::move(primary)){}
 bool isValid()const override{return view_&&index_.isValid();}QObject* object()const override{return nullptr;}
 QAccessibleInterface* parent()const override{return view_?QAccessible::queryAccessibleInterface(view_):nullptr;}
 QAccessibleInterface* child(int)const override{return nullptr;}int childCount()const override{return 0;}int indexOfChild(const QAccessibleInterface*)const override{return -1;}
 QAccessibleInterface* childAt(int,int)const override{return nullptr;}
 QString text(QAccessible::Text type)const override{if(!isValid())return {};const bool failed=index_.data(HistoryModel::FailedRole).toBool();return type==QAccessible::Name?(failed?failureDescription(index_):index_.data(Qt::AccessibleTextRole).toString()):type==QAccessible::Description?(failed?strings::history::window::description_press_enter(failureDescription(index_)):strings::history::window::press_enter_details_menu_actions_2()):QString{};}
 void setText(QAccessible::Text,const QString&)override{}
 QRect rect()const override{return isValid()?QRect(view_->viewport()->mapToGlobal(view_->visualRect(index_).topLeft()),view_->visualRect(index_).size()).intersected(QRect(view_->viewport()->mapToGlobal(QPoint()),view_->viewport()->size())):QRect{};}
 QAccessible::Role role()const override{return QAccessible::ListItem;}
 QAccessible::State state()const override{QAccessible::State state;state.invalid=!isValid();if(!isValid())return state;state.selectable=true;state.multiSelectable=true;state.focusable=true;state.selected=view_->selectionModel()->isSelected(index_);state.focused=view_->hasFocus()&&view_->currentIndex()==index_;state.disabled=!view_->isEnabled();state.invisible=!view_->isVisible();state.offscreen=rect().isEmpty();return state;}
 void* interface_cast(QAccessible::InterfaceType type)override{return type==QAccessible::ActionInterface?static_cast<QAccessibleActionInterface*>(this):nullptr;}
 QStringList actionNames()const override{if(!isValid())return {};QStringList names{QAccessibleActionInterface::setFocusAction(),QAccessibleActionInterface::toggleAction(),QAccessibleActionInterface::showMenuAction()};const auto action=index_.data(HistoryModel::PrimaryActionRole).toString();if(!action.isEmpty())names.append(action);return names;}
 void doAction(const QString& name)override{if(!isValid()||!view_->isEnabled())return;if(name==QAccessibleActionInterface::setFocusAction()){view_->setFocus();view_->setCurrentIndex(index_);view_->scrollTo(index_);}else if(name==QAccessibleActionInterface::toggleAction())view_->selectionModel()->select(index_,QItemSelectionModel::Toggle|QItemSelectionModel::Rows);else if(name==QAccessibleActionInterface::showMenuAction()){view_->setCurrentIndex(index_);emit view_->customContextMenuRequested(view_->visualRect(index_).center());}else if(name==index_.data(HistoryModel::PrimaryActionRole).toString()&&primary_)primary_(index_);}
 QStringList keyBindingsForAction(const QString& name)const override{return name==QAccessibleActionInterface::showMenuAction()?QStringList{"Menu","Shift+F10"}:QStringList{};}
 const QPersistentModelIndex& index()const{return index_;}
private:QPointer<QListView> view_;QPersistentModelIndex index_;std::function<void(const QModelIndex&)> primary_;
};
class AccessibleHistoryList final:public QAccessibleWidget {
public:
 std::function<void(const QModelIndex&)> primaryAction;
 explicit AccessibleHistoryList(QListView* view):QAccessibleWidget(view,QAccessible::List),view_(view){}
 int childCount()const override{return view_->model()?view_->model()->rowCount():0;}
 ~AccessibleHistoryList()override{for(const auto id:std::as_const(items_))QAccessible::deleteAccessibleInterface(id);}
 QAccessibleInterface* child(int row)const override{if(row<0||row>=childCount())return nullptr;const auto index=view_->model()->index(row,0);for(const auto id:items_)if(auto* item=static_cast<AccessibleHistoryItem*>(QAccessible::accessibleInterface(id));item&&item->index()==index)return item;auto primary=[this](const QModelIndex& i){if(primaryAction)primaryAction(i);};auto* item=new AccessibleHistoryItem(view_,index,primary);items_.append(QAccessible::registerAccessibleInterface(item));return item;}
 int indexOfChild(const QAccessibleInterface* child)const override{const auto* item=dynamic_cast<const AccessibleHistoryItem*>(child);return item&&item->index().isValid()?item->index().row():-1;}
 QAccessibleInterface* childAt(int x,int y)const override{const auto index=view_->indexAt(view_->viewport()->mapFromGlobal(QPoint(x,y)));return index.isValid()?child(index.row()):nullptr;}
 QAccessibleInterface* focusChild()const override{return view_->hasFocus()?child(view_->currentIndex().row()):nullptr;}
private:QListView* view_;mutable QList<QAccessible::Id> items_;
};
class AccessibleHistoryPreview final:public QAccessibleWidget {
public:
 explicit AccessibleHistoryPreview(HistoryPreview* preview):QAccessibleWidget(preview,QAccessible::Button),preview_(preview){}
 QStringList actionNames()const override{return preview_->expandable()?QStringList{QAccessibleActionInterface::pressAction(),QAccessibleActionInterface::setFocusAction()}:QStringList{};}
 void doAction(const QString& name)override{if(name==QAccessibleActionInterface::pressAction()&&preview_->expandable())preview_->activate();else QAccessibleWidget::doAction(name);}
 QStringList keyBindingsForAction(const QString& name)const override{return name==QAccessibleActionInterface::pressAction()?QStringList{"Space","Enter"}:QStringList{};}
private:HistoryPreview* preview_;
};
QAccessibleInterface* historyAccessibility(const QString&,QObject* object){if(auto* preview=dynamic_cast<HistoryPreview*>(object);preview&&preview->activate)return new AccessibleHistoryPreview(preview);auto* view=qobject_cast<QListView*>(object);return view&&view->objectName()=="historyList"?new AccessibleHistoryList(view):nullptr;}
class HistoryDelegate final:public QStyledItemDelegate {
public:
 explicit HistoryDelegate(QListView* view):QStyledItemDelegate(view),view_(view){
  paintSecondary_=Ui::toolButton({}, {},"secondary",view_->viewport());paintSecondary_->setProperty("uiDensity","compact");paintSecondary_->hide();paintQuiet_=Ui::toolButton({}, {},"quiet",view_->viewport());paintQuiet_->setProperty("uiDensity","compact");paintQuiet_->hide();
  primary_=Ui::toolButton({}, {},"secondary",view_->viewport());primary_->setObjectName("historyRowPrimary");primary_->setToolButtonStyle(Qt::ToolButtonTextOnly);primary_->setProperty("uiDensity","compact");primary_->hide();connect(primary_,&QToolButton::clicked,this,[this]{const auto i=grid()?QModelIndex(actionIndex_):view_->currentIndex();if(i.isValid()&&primaryShown(i)&&primary)primary(i);});
  more_=Ui::toolButton({}, {},"quiet",view_->viewport());more_->setObjectName("historyRowMore");more_->setIcon(Ui::chromeIcon("more"));more_->setProperty("uiDensity","compact");more_->hide();view_->viewport()->installEventFilter(this);
  // Opaque, so scrolling moves the pixels already drawn and paints only the
  // strip scrolled in; eventFilter fills what the transparent view used to show.
  view_->viewport()->setAttribute(Qt::WA_OpaquePaintEvent);
  details_=Ui::toolButton({}, {},"quiet",view_->viewport());details_->setObjectName("historyRowDetails");details_->setIcon(Ui::chromeIcon("chevron-right"));details_->setAccessibleName(strings::history::window::show_details());details_->setAccessibleDescription(strings::history::window::open_selected_item_details_enter());details_->setToolTip(strings::history::window::show_details_enter());details_->setProperty("uiDensity","compact");details_->hide();connect(details_,&QToolButton::clicked,this,[this]{if(details)details(view_->currentIndex());});
  connect(more_,&QToolButton::clicked,this,[this]{const auto i=grid()?QModelIndex(actionIndex_):view_->currentIndex();if(i.isValid()&&menu){menuOpen_=true;menu(i,more_->mapToGlobal(QPoint(0,more_->height())));menuOpen_=false;updateMore();}});
  for(auto* button:{primary_,more_})button->installEventFilter(this);QWidget::setTabOrder(view_,primary_);QWidget::setTabOrder(primary_,more_);
  auto update=[this]{QTimer::singleShot(0,this,[this]{updateMore();});};
  connect(view_->selectionModel(),&QItemSelectionModel::currentChanged,this,update);connect(view_->selectionModel(),&QItemSelectionModel::selectionChanged,this,update);connect(view_->verticalScrollBar(),&QScrollBar::valueChanged,this,update);connect(view_->model(),&QAbstractItemModel::modelReset,this,update);
  auto cancel=[this]{cancelPress();};connect(view_->model(),&QAbstractItemModel::modelAboutToBeReset,this,cancel);connect(view_->model(),&QAbstractItemModel::modelReset,this,[this]{captions_.clear();metadata_.clear();forgetPass();thumbnails_.setMaxCost(HistoryModel::thumbnailCacheCost(view_->model()->rowCount()));});connect(&Theme::Notifier::instance(),&Theme::Notifier::changed,this,[this]{captions_.clear();metadata_.clear();forgetPass();primary_->setProperty("historyGlyph",QVariant());});
  for(const auto change:{&QAbstractItemModel::rowsInserted,&QAbstractItemModel::rowsRemoved})connect(view_->model(),change,this,[this]{metadata_.clear();forgetPass();});
  connect(view_->model(),&QAbstractItemModel::layoutChanged,this,[this]{metadata_.clear();forgetPass();});
  connect(view_->model(),&QAbstractItemModel::dataChanged,this,[this](const QModelIndex&,const QModelIndex&,const QList<int>& roles){if(roles!=QList<int>{HistoryModel::ThumbnailRole}){metadata_.clear();forgetPass();}});connect(view_->model(),&QAbstractItemModel::rowsAboutToBeRemoved,this,cancel);connect(view_->model(),&QAbstractItemModel::layoutAboutToBeChanged,this,cancel);connect(view_->model(),&QAbstractItemModel::dataChanged,this,[this](const QModelIndex&,const QModelIndex&,const QList<int>& roles){if(roles.isEmpty()||roles.contains(HistoryModel::PrimaryActionRole))cancelPress();});
 }
 void updateMore(){
  // This runs on every viewport paint, so it changes the buttons only when
  // their state differs: each change repaints them, and the viewport under them.
  const auto set=[](QObject* object,const char* name,const QVariant& value){if(object->property(name)!=value)object->setProperty(name,value);};

  QModelIndex i=view_->currentIndex();
  if(grid()){
   if((primary_->hasFocus()||more_->hasFocus()||primary_->underMouse()||more_->underMouse()||menuOpen_)&&actionIndex_.isValid())i=actionIndex_;
   else if(hovered_.isValid())i=hovered_;
  }
  const auto row=view_->visualRect(i);const auto bounds=i.isValid()?menuRect(row,i):QRect();
  const bool visible=i.isValid()&&inlineActions(i)&&view_->viewport()->rect().intersects(bounds)&&bounds.top()>=(covered?covered():0)&&(grid()||view_->selectionModel()->isSelected(i))&&(grid()||view_->selectionModel()->selectedRows().size()<=1||row.contains(view_->viewport()->mapFromGlobal(QCursor::pos())));
  actionIndex_=i;set(more_,"uiOnMedia",grid());set(primary_,"uiOnMedia",grid()&&i.isValid()&&compactIcon(i));set(details_,"uiOnMedia",false);more_->setVisible(visible);const bool showDetails=visible&&detailsShown(i)&&view_->selectionModel()->selectedRows().size()==1;const bool showPrimary=visible&&primaryShown(i);
  set(primary_,"visualRole",QString((grid()&&!recovery(i))||(!grid()&&compactIcon(i))?"quiet":"secondary"));primary_->setVisible(showPrimary);
  if(showPrimary){const auto label=i.data(HistoryModel::PrimaryActionRole).toString();primary_->setEnabled(true);const bool icon=iconPrimary(row,i);const bool copyLink=rowAction(i)==HistoryModel::RowAction::CopyLink;const QString glyph=copyLink||icon?"copy":"";if(primary_->property("historyGlyph").toString()!=glyph||primary_->icon().isNull()!=glyph.isEmpty()){primary_->setIcon(glyph.isEmpty()?QIcon{}:Ui::icon(glyph));primary_->setProperty("historyGlyph",glyph);}primary_->setIconSize(QSize(Ui::scaled(16),Ui::scaled(16)));primary_->setToolButtonStyle(icon?Qt::ToolButtonIconOnly:copyLink?Qt::ToolButtonTextBesideIcon:Qt::ToolButtonTextOnly);primary_->setText(label);primary_->setToolTip(icon?label:QString());primary_->setAccessibleName(label);{const auto scope=rowAction(i)==HistoryModel::RowAction::RetryUpload?HistoryModel::retryScope(i.data(HistoryModel::RecordRole).toJsonObject()):QString();primary_->setAccessibleDescription(scope.isEmpty()?strings::history::window::action_for(label,i.data().toString()):strings::history::window::action_for_scope(label,i.data().toString(),scope));if(!scope.isEmpty())primary_->setToolTip(Ui::tooltipText(scope));}primary_->setGeometry(primaryRect(row,i));}
  details_->setVisible(showDetails);details_->setText(grid()?strings::history::window::details():QString{});details_->setToolButtonStyle(grid()?Qt::ToolButtonTextOnly:Qt::ToolButtonIconOnly);if(showDetails){details_->setGeometry(detailsRect(row,i));}
  if(!visible)return;const auto name=strings::history::window::more_actions_for(i.data(HistoryModel::RecordRole).toJsonObject()["name"].toString());more_->setAccessibleName(name);more_->setToolTip(name);more_->setGeometry(bounds);raiseActions();
 }
 // Keep the shown actions above the cards, raising only when out of order:
 // a raise repaints the viewport, and every viewport paint runs updateMore.
 void raiseActions(){
  QWidgetList order,shown;for(auto* button:{primary_,details_,more_})if(button->isVisible())order.append(button);
  for(auto* child:view_->viewport()->children())if(auto* widget=qobject_cast<QWidget*>(child);widget&&widget->isVisible())shown.append(widget);
  if(shown.mid(shown.size()-order.size())!=order)for(auto* button:std::as_const(order))button->raise();
 }
 bool helpEvent(QHelpEvent* event,QAbstractItemView* view,const QStyleOptionViewItem& option,const QModelIndex& i)override{
  // Qt also asks about the gaps between gallery tiles, where there is no row.
  if(!i.isValid())return QStyledItemDelegate::helpEvent(event,view,option,i);
  if(wide(option.rect,i)&&timeRect(option.rect,i).contains(event->pos())){QToolTip::showText(event->globalPos(),Ui::tooltipText(strings::history::window::created_at(i.data(HistoryModel::CreatedTipRole).toString())),view);return true;}
  if(i.data(HistoryModel::FailedRole).toBool()&&!menuRect(option.rect,i).contains(event->pos())){QToolTip::showText(event->globalPos(),Ui::tooltipText(failureDescription(i)),view);return true;}
  if(inlineActions(i)&&menuRect(option.rect,i).contains(event->pos())){QToolTip::showText(event->globalPos(),Ui::tooltipText(strings::history::window::more_actions_for(i.data(HistoryModel::RecordRole).toJsonObject()["name"].toString())),view);return true;}return QStyledItemDelegate::helpEvent(event,view,option,i);
 }
 bool eventFilter(QObject* watched,QEvent* event)override{
  if(grid()&&watched==view_->viewport()&&(event->type()==QEvent::MouseMove||event->type()==QEvent::Leave)){
   const auto hovered=event->type()==QEvent::Leave?QModelIndex{}:view_->indexAt(static_cast<QMouseEvent*>(event)->position().toPoint());if(hovered_!=hovered){hovered_=hovered;updateMore();view_->viewport()->update();}
  }
  if((watched==primary_||watched==more_)&&(event->type()==QEvent::FocusIn||event->type()==QEvent::FocusOut||event->type()==QEvent::Leave))QTimer::singleShot(0,this,[this]{updateMore();view_->viewport()->update();});
  if(watched==view_->viewport()&&event->type()==QEvent::MouseMove&&pressed_.isValid()&&(static_cast<QMouseEvent*>(event)->position().toPoint()-pressPosition_).manhattanLength()>QApplication::startDragDistance())cancelPress();
  if(watched==view_->viewport()&&(event->type()==QEvent::Hide||event->type()==QEvent::UngrabMouse))cancelPress();
  if(watched==view_->viewport()&&event->type()==QEvent::Hide)thumbnails_.clear();
  if(watched==view_->viewport()&&event->type()==QEvent::Paint){QPainter painter(view_->viewport());painter.fillRect(static_cast<QPaintEvent*>(event)->rect(),Theme::current().bg);}
  if(watched==view_->viewport()&&(event->type()==QEvent::Resize||event->type()==QEvent::Show||event->type()==QEvent::Paint)){
   updateMore();
  }
  if(watched==view_->viewport()&&event->type()==QEvent::Resize){
   // A scrollbar changes the wrapping width after the first layout. Recompute
   // the scroll range from that final width so an oversized error's last lines
   // remain reachable, including after selecting a row or resizing the splitter.
   QTimer::singleShot(0,view_,[view=view_]{view->doItemsLayout();});
  }
  if(watched==primary_||watched==more_)return false;
  return QStyledItemDelegate::eventFilter(watched,event);
 }
 std::function<void(const QModelIndex&)> primary,details;
 std::function<void(const QModelIndex&,const QPoint&)> menu;
 // Whether a gallery card already has its details open beside it.
 std::function<bool()> inspectorBeside,compactList;
 bool grid()const{return view_->viewMode()==QListView::IconMode;}
 bool menuOnly()const{return !grid();}
 bool dated()const{const auto* model=qobject_cast<HistoryModel*>(view_->model());return model&&!model->daySections();}
 // Copy link and Copy result use the reserved slot; a recovery action has a labelled button left of the time.
 bool slotPrimary(const QModelIndex& i)const{return compactIcon(i);}
 Columns rowColumns(const QRect& body,const QModelIndex& i)const{return historyColumns(body,timeColumnWidth(dated()),!i.data(HistoryModel::PrimaryActionRole).toString().isEmpty()&&!slotPrimary(i)?primaryWidth(i):0);}
 bool wide(const QRect& r,const QModelIndex& i)const{return !grid()&&!compactRow(r,i);}
 int actionTop(const QRect& r,const QModelIndex& i)const{const auto c=card(r,i);return i.data(HistoryModel::FailedRole).toBool()?c.top()+(c.height()-actionHeight())/2:c.top()+(rowContentHeight()-4-actionHeight())/2;}
 bool beside(const QModelIndex& i)const{return menuOnly()||(grid()&&inspectorBeside&&inspectorBeside()&&view_->selectionModel()->isSelected(i));}
 // Details open from Enter, a double-click, the row menu or the header's details toggle.
 bool detailsShown(const QModelIndex&)const{return false;}
 // The primary action by kind, never by its words (PrimaryActionRole is only the button text).
 static HistoryModel::RowAction rowAction(const QModelIndex& i){return HistoryModel::RowAction(i.data(HistoryModel::PrimaryKindRole).toInt());}
 bool recovery(const QModelIndex& i)const{using enum HistoryModel::RowAction;const auto action=rowAction(i);return action==RetryUpload||action==RetryLocalSave||action==RetryDeletion||action==FinishShareLink||action==EditAlbum;}
 // An open inspector holds compact rows' actions; only failures keep Retry in the row.
 bool inlineActions(const QModelIndex& i)const{if(grid())return true;if(!inspectorBeside||!inspectorBeside())return true;return !(view_->selectionModel()->selectedRows().size()==1&&view_->selectionModel()->isSelected(i))&&(!compactRows()||i.data(HistoryModel::FailedRole).toBool()||rowAction(i)==HistoryModel::RowAction::FinishShareLink);}
 bool rowPrimary(const QModelIndex& i)const{if(!inlineActions(i))return false;return !i.data(HistoryModel::PrimaryActionRole).toString().isEmpty();}
 bool primaryShown(const QModelIndex& i)const{if(grid())return !i.data(HistoryModel::PrimaryActionRole).toString().isEmpty()&&inlineActions(i);return rowPrimary(i)&&inlineActions(i)&&(view_->selectionModel()->selectedRows().size()<=1||recovery(i))&&!i.data(HistoryModel::PrimaryActionRole).toString().isEmpty();}
 int heading(const QModelIndex& i)const{return !grid()&&!i.data(HistoryModel::DayRole).toString().isEmpty()?dayHeadingHeight(i.row()==0):0;}
 QRect card(QRect r,const QModelIndex& i)const{return grid()?r.adjusted(space(Space::s),space(Space::s),-space(Space::s),-space(Space::s)):r.adjusted(space(Space::s),heading(i)+2,-space(Space::s),-2);}
 // Cards share their row; picture height stays bounded even in a single column.
 // The flow layout always reserves a scrollbar's extent (QListViewPrivate::prepareItemsLayout).
 int galleryWidth()const{const int s=view_->spacing(),reserve=view_->style()->pixelMetric(QStyle::PM_ScrollView_ScrollBarOverlap,nullptr,view_->verticalScrollBar())?0:view_->style()->pixelMetric(QStyle::PM_ScrollBarExtent,nullptr,view_->verticalScrollBar());const int available=qMax(160,view_->maximumViewportSize().width()-reserve-2*s),minimum=qMin(Ui::scaled(248),310),columns=qMax(1,available/(minimum+s)),width=available/columns-s-1;return qMax(160,width);}
 // Failure metadata wraps below the title and reserved actions.
 // Hover and selection never change the reserved height.
 int listDetailsSpace()const{return 0;}
 int detailsWidth()const{return qMax(details_->sizeHint().width(),QFontMetrics(Ui::font()).horizontalAdvance(strings::history::window::details())+30);}
 // A tile's caption, the same three lines on every tile: the name on up to two
 // lines, then the list's detail line with the time at its right. A failure
 // keeps one line of name and gives the next two to where the upload was going
 // and its recovery text, or "Details in ⋯"; when neither fits its row grows.
 struct GalleryCaption {QStringList title;std::shared_ptr<QTextLayout> failure;std::shared_ptr<QTextDocument> detail;int height=0;bool time=true,timeBelow=false;};
 // Every caption's size, paint and action placement asks for its whole row's.
 // Keep each one until the text it shows, its width or the theme changes.
 GalleryCaption galleryCaption(const QModelIndex& i,int width)const{
  const bool failed=i.data(HistoryModel::FailedRole).toBool();
  const auto source=QStringList{i.data().toString(),i.data(HistoryModel::SubtitleRole).toString(),i.data(HistoryModel::CreatedRole).toString(),i.data(HistoryModel::OutputRole).toString(),QString::number(failed),QString::number(Ui::font(Ui::Type::technical).pixelSize())}.join(QChar(0x1f));
  auto cached=captions_.constFind({i.row(),width});
  if(cached!=captions_.cend()&&cached->first==source)return cached->second;
  if(captions_.size()>4096)captions_.clear();
  const auto caption=layoutGalleryCaption(i,width);captions_.insert({i.row(),width},{source,caption});return caption;
 }
 static int galleryTimeWidth(const QModelIndex& i){return QFontMetrics(Ui::font(Ui::Type::technical)).horizontalAdvance(i.data(HistoryModel::CreatedRole).toString());}
 GalleryCaption layoutGalleryCaption(const QModelIndex& i,int width)const{
  GalleryCaption caption;const auto titleFont=historyTitleFont();const QFontMetrics title(titleFont);const auto name=i.data().toString();const bool failed=i.data(HistoryModel::FailedRole).toBool();
  const int meta=QFontMetrics(Ui::font(Ui::Type::technical)).height(),time=galleryTimeWidth(i);
  if(failed)caption.title={title.elidedText(name,titleElision(name),width)};
  else{QTextLayout layout(name,titleFont);QTextOption option;option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);layout.setTextOption(option);layout.beginLayout();auto line=layout.createLine();line.setLineWidth(width);const int end=line.textStart()+line.textLength();layout.endLayout();
   const auto rest=name.mid(end).trimmed();caption.title=rest.isEmpty()?QStringList{name}:QStringList{name.left(end).trimmed(),title.elidedText(rest,titleElision(name),width)};}
  if(!failed){caption.detail=std::make_shared<QTextDocument>();HistoryWindow::metadataDocument(*caption.detail,i,qMax(20,width-time-space(Space::s)),false,true,false,false,0,true);caption.height=2*title.height()+space(Space::xs)+meta;return caption;}
  const auto body=Ui::font(Ui::Type::body);const QFontMetrics bodyMetrics(body);const auto& t=Theme::current();auto facts=rowFactsOf(i);if(facts.isEmpty())facts=HistoryModel::statusFacts(i.data(HistoryModel::RecordRole).toJsonObject());const auto line=HistoryModel::joined(facts);const auto label=facts.value(0).text;
  const auto withDetails=[&](const QString& detail){return HistoryModel::joined({facts.value(0),Fact{detail}});};
  const auto lay=[&](const QString& text,bool room=true){
   auto layout=std::make_shared<QTextLayout>(text,body);QTextOption option;option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);layout->setTextOption(option);
   QTextCharFormat danger,rest;danger.setForeground(t.danger);rest.setForeground(t.textSecondary);layout->setFormats({{0,int(label.size()),danger},{int(label.size()),int(text.size()-label.size()),rest}});
   // The last line leaves room for the time at its right.
   const auto pass=[&](int shortFrom){layout->beginLayout();int count=0;while(true){auto made=layout->createLine();if(!made.isValid())break;made.setLineWidth(count>=shortFrom?qMax(20,width-time-space(Space::s)):width);made.setPosition(QPointF(0,count*bodyMetrics.height()));++count;}layout->endLayout();return count;};
   int lines=pass(INT_MAX);if(room)for(int attempt=0;attempt<3;++attempt){const int next=pass(lines-1);if(next==lines)break;lines=next;}
   return layout;};
  // The time takes only spare room on the last line; it never displaces the failure text.
  caption.failure=lay(line);
  // #2179: a failed page's tile gives its cause, the first clause of its message, whole across the two lines,
  // giving up the time before a word of it. When it still doesn't fit, the short cause ("Item 3 changed") stands
  // in; a failure without one elides by words, and "Details in ⋯" only when less than two words of it fit. The
  // tooltip and accessible text keep the whole message. Edit page or Retry upload on the picture is the next step.
  if(const auto record=i.data(HistoryModel::RecordRole).toJsonObject();HistoryModel::isPage(record)){// Legacy: the first clause of the stored page error (OperationService's English), until page errors carry
   // their cause apart; pageShortCause is the coded form.
   auto cause=facts.size()>1?HistoryModel::joined(facts.mid(1)).section(". ",0,0).section(", so ",0,0).trimmed():QString{};while(!cause.isEmpty()&&QStringLiteral(".!?…").contains(cause.back()))cause.chop(1);
   caption.failure=lay(cause.isEmpty()?label:withDetails(cause));
   if(const auto brief=pageShortCause(record);caption.failure->lineCount()>2&&lay(caption.failure->text(),false)->lineCount()>2){
    if(!brief.isEmpty())caption.failure=lay(withDetails(brief));else{
    // Start from the words the first two lines hold, then drop words until the cause and its ellipsis fit.
    const auto held=caption.failure->lineAt(1);auto words=cause.left(qMax(0,held.textStart()+held.textLength()-int(label.size())-3)).split(' ',Qt::SkipEmptyParts);std::shared_ptr<QTextLayout> elided;
    for(;words.size()>=2;words.removeLast()){auto text=words.join(' ');while(!text.isEmpty()&&QStringLiteral(",;:·").contains(text.back()))text.chop(1);elided=lay(withDetails(text+QChar(0x2026)));if(elided->lineCount()<=2)break;elided.reset();}
    caption.failure=elided?elided:lay(withDetails(strings::history::window::details_in()));}}}
  else if(caption.failure->lineCount()>2){auto fallback=lay(withDetails(strings::history::window::details_in()));if(fallback->lineCount()<=2)caption.failure=fallback;}
  // A failure that fits one line whole keeps it, and the time takes the second line the caption reserves anyway.
  {auto bare=lay(caption.failure->text(),false);if(bare->lineCount()==1&&caption.failure->lineCount()>=2){caption.failure=bare;caption.timeBelow=true;}
   else if(bare->lineCount()<caption.failure->lineCount()||(caption.failure->lineCount()>2&&bare->lineCount()<=2)){caption.failure=bare;caption.time=false;}}
  caption.height=title.height()+space(Space::xs)+qMax(2,caption.failure->lineCount())*bodyMetrics.height();return caption;
 }
 int galleryPrimaryWidth(const QModelIndex& i)const{
  const auto kind=rowAction(i);if(kind==HistoryModel::RowAction::None)return 0;if(kind==HistoryModel::RowAction::CopyLink)return actionHeight();const auto action=i.data(HistoryModel::PrimaryActionRole).toString();
  if(const auto found=passPrimaryWidths_.constFind(action);found!=passPrimaryWidths_.cend())return *found;
  const int width=qMax(Ui::scaled(84),QFontMetrics(Ui::font(Ui::Type::technical)).horizontalAdvance(action)+space(Space::xxl));holdForPass();passPrimaryWidths_.insert(action,width);return width;
 }
 // Smooth scaling every visible preview on every paint is most of a gallery
 // frame; keep each preview's scaled copy until its image or size changes.
 QImage scaledThumbnail(const QImage& image,const QSize& target)const{
  const auto mode=grid()?Qt::KeepAspectRatioByExpanding:Qt::KeepAspectRatio;const auto key=std::make_pair(image.cacheKey(),std::make_pair(std::make_pair(target.width(),target.height()),int(mode)));
  if(const auto* found=thumbnails_.object(key))return *found;
  const auto scaled=image.scaled(target,mode,Qt::SmoothTransformation);thumbnails_.insert(key,new QImage(scaled),qMax(1,int(scaled.sizeInBytes()/1024)));return scaled;
 }
 // One layout or paint pass asks for each gallery row many times: once per
 // card and again for each card's actions. Its answers hold until the event
 // loop turns, or until the model or theme changes within the pass.
 void holdForPass()const{if(passQueued_)return;passQueued_=true;QTimer::singleShot(0,const_cast<HistoryDelegate*>(this),[this]{forgetPass();});}
 void forgetPass()const{passRows_.clear();passPrimaryWidths_.clear();passQueued_=false;}
 // A row's rich-text metadata is the costliest part of its layout and paint,
 // and scrolling lays out every visible row again. Keep each document until
 // its row data, status line (age, local copy), font or theme changes (#1064).
 std::shared_ptr<QTextDocument> metadataFor(const QModelIndex& i,int width,bool createdColumn,bool bounded=false,bool compact=false,bool separated=false,int facts=0)const{
  const quint64 key=(quint64(quint32(i.row()))<<32)|(quint64(quint16(width))<<16)|(quint64(quint8(facts))<<4)|(createdColumn?1:0)|(bounded?2:0)|(compact?4:0)|(separated?8:0);
  const auto status=i.data(HistoryModel::SubtitleRole).toString()+QChar(u'\n')+i.data(HistoryModel::CreatedRole).toString();const auto font=QApplication::font();
  auto found=metadata_.find(key);
  if(found==metadata_.end()||found->status!=status||found->font!=font){
   if(metadata_.size()>2048)metadata_.clear();
   auto document=std::make_shared<QTextDocument>();HistoryWindow::metadataDocument(*document,i,width,createdColumn,bounded,compact,separated,facts);
   found=metadata_.insert(key,{status,font,document});
  }
  return found->document;
 }
 struct GalleryRow {int caption=0,picture=0,height=0;};
 // The tiles sharing a tile's row: a day section starts a new row (HistoryList).
 std::function<std::pair<int,int>(int)> galleryRun;
 // The height the view's pinned day heading covers at the top of the viewport.
 std::function<int()> covered;
 int galleryColumns()const{const int s=view_->spacing(),reserve=view_->style()->pixelMetric(QStyle::PM_ScrollView_ScrollBarOverlap,nullptr,view_->verticalScrollBar())?0:view_->style()->pixelMetric(QStyle::PM_ScrollBarExtent,nullptr,view_->verticalScrollBar());return qMax(1,(view_->maximumViewportSize().width()-reserve-2*s)/(galleryWidth()+s));}
 GalleryRow galleryRow(const QModelIndex& i,int width)const{
  // Fit is a row decision from full captions, never from interaction state.
  int start=0,end=0;if(galleryRun)std::tie(start,end)=galleryRun(i.row());else{const int columns=galleryColumns();start=i.row()/columns*columns;end=start+columns;}end=qMin(end,i.model()->rowCount());
  const int bodyWidth=qMax(1,width-2*space(Space::s)-2*space(Space::l));
  const auto key=std::make_pair(std::make_pair(start,width),std::make_pair(end,view_->viewport()->height()));
  if(const auto found=passRows_.constFind(key);found!=passRows_.cend())return *found;
  GalleryRow row;for(int index=start;index<end;++index)row.caption=qMax(row.caption,galleryCaption(i.model()->index(index,0),bodyWidth).height);
  const int padding=2*space(Space::s)+1+space(Space::m)+row.caption+space(Space::m);
  row.picture=qMax(1,qMin((width-2*space(Space::s)-2)*10/16,view_->viewport()->height()-2*view_->spacing()-padding));row.height=padding+row.picture;
  holdForPass();passRows_.insert(key,row);return row;
 }
 QRect galleryPictureRect(const QRect& r,const QModelIndex& i)const{const auto c=card(r,i);return {c.left()+1,c.top()+1,c.width()-2,galleryRow(i,r.width()).picture};}
 QRect galleryBody(const QRect& r,const QModelIndex& i)const{const auto c=card(r,i);const int top=c.top()+1+galleryRow(i,r.width()).picture+space(Space::m);return {c.left()+space(Space::l),top,qMax(1,c.width()-2*space(Space::l)),galleryRow(i,r.width()).caption};}
 // Copy link and more overlay the picture's top-right corner; a recovery action sits on its lower-left.
 QRect galleryActionRect(QRect r,const QModelIndex& i,int column)const{
  const auto picture=galleryPictureRect(r,i);const int h=actionHeight();const QRect more(picture.right()-space(Space::s)-h+1,picture.top()+space(Space::s),h,h);
  if(column==2)return more;if(slotPrimary(i))return QRect(more.left()-space(Space::xs)-h,more.top(),h,h);
  const int w=qMin(galleryPrimaryWidth(i),qMax(h,picture.width()-2*space(Space::s)));return QRect(picture.left()+space(Space::s),picture.bottom()-space(Space::s)-h+1,w,h);
 }
 QRect detailsRect(QRect r,const QModelIndex& i)const{if(grid())return galleryActionRect(r,i,1);const auto b=menuRect(r,i);const int w=grid()?detailsWidth():actionHeight();const int h=grid()?b.height():w;return QRect(b.left()-space(Space::s)-w,b.top()+(b.height()-h)/2,w,h);}
 int primaryWidth(const QModelIndex& i)const{return qMax(Ui::scaled(84),int(std::ceil(QFontMetricsF(Ui::labelFont()).horizontalAdvance(i.data(HistoryModel::PrimaryActionRole).toString())))+space(Space::xxl)+(rowAction(i)==HistoryModel::RowAction::CopyLink?Ui::scaled(16)+space(Space::s):0));}
 bool compactRow(const QRect& r,const QModelIndex& i)const{return !grid()&&rowBody(r,false,heading(i)).width()<Ui::scaled(480);}
 bool compactRows()const{return !grid()&&rowBody(QRect(0,0,qMax(160,view_->viewport()->width()-2*view_->spacing()),rowContentHeight()),false,0).width()<Ui::scaled(480);}
 // Compact copy actions are icons (name in the tooltip); recovery stays labelled.
 bool compactIcon(const QModelIndex& i)const{const auto action=rowAction(i);return !i.data(HistoryModel::FailedRole).toBool()&&(action==HistoryModel::RowAction::CopyLink||action==HistoryModel::RowAction::CopyResult);}
 bool iconPrimary(const QRect& r,const QModelIndex& i)const{Q_UNUSED(r);return compactIcon(i);}
 // Independent of hover and selection, so nothing reflows on interaction.
 int compactActionWidth(const QModelIndex& i)const{
  const bool failed=i.data(HistoryModel::FailedRole).toBool();if(!failed&&inspectorBeside&&inspectorBeside()&&rowAction(i)!=HistoryModel::RowAction::FinishShareLink)return 0;
  if(i.data(HistoryModel::PrimaryActionRole).toString().isEmpty())return space(Space::s)+actionHeight();
  return space(Space::s)+actionHeight()+(compactIcon(i)?space(Space::xs)+actionHeight():space(Space::s)+primaryWidth(i));
 }
 int compactMetadataTop(const QRect& r,const QModelIndex& i)const{return rowBody(r,false,heading(i)).top()+compactTextInset()+QFontMetrics(historyTitleFont()).height()+compactMetadataGap();}
 int compactErrorTop(const QRect& r,const QModelIndex& i)const{return compactMetadataTop(r,i)+QFontMetrics(Ui::font(Ui::Type::technical)).height()+compactDetailGap();}
 // A compact failure's facts flow as one block, never shortened while there is room:
 // the status line takes the facts that fit before its time, the rest share the detail
 // line with Retry and ⋯, and the actions take their own line only when that can't fit.
 int compactStatusFacts(const QRect& r,const QModelIndex& i)const{
  const auto record=i.data(HistoryModel::RecordRole).toJsonObject();const auto facts=factWords(failureDetailFacts(record));const auto created=i.data(HistoryModel::CreatedRole).toString();const int width=rowBody(r,false,heading(i)).width();
  for(int count=facts.size();count>0;--count){QStringList expected{HistoryModel::failureLabel(record)};expected+=facts.mid(0,count);if(!created.isEmpty())expected.append(created);if(metadataFor(i,width,false,false,true,false,count)->toPlainText()==expected.join(" · "))return count;}
  return 0;
 }
 bool compactFailureActionsBelow(const QRect& r,const QModelIndex& i)const{
  if(!compactRow(r,i)||!i.data(HistoryModel::FailedRole).toBool())return false;const auto rest=factWords(failureDetailFacts(i.data(HistoryModel::RecordRole).toJsonObject())).mid(compactStatusFacts(r,i)).join(" · ");
  return !rest.isEmpty()&&QFontMetrics(Ui::font(Ui::Type::technical)).horizontalAdvance(rest)>rowBody(r,false,heading(i)).width()-compactActionWidth(i);
 }
 int compactDetailHeight(const QRect& r,const QModelIndex& i)const{
  const int meta=QFontMetrics(Ui::font(Ui::Type::technical)).height();if(!compactFailureActionsBelow(r,i))return meta;
  QTextDocument detail;compactFailureDetail(detail,i,rowBody(r,false,heading(i)).width(),compactStatusFacts(r,i),true);return qMax(meta,int(std::ceil(detail.size().height())));
 }
 int inlineTextWidth(const QRect& r,const QModelIndex& i)const{
  const auto body=rowBody(r,false,heading(i));if(wide(r,i))return qMax(20,rowColumns(body,i).item.width());return qMax(20,(i.data(HistoryModel::FailedRole).toBool()?body.width()-actionHeight()-space(Space::s)-listDetailsSpace()-(rowPrimary(i)?primaryWidth(i)+space(Space::s):0):rowColumns(body,i).item.width())-space(Space::s));
 }
 bool actionsBelow(const QRect& r,const QModelIndex& i)const{
  if(compactRow(r,i))return !i.data(HistoryModel::FailedRole).toBool()&&rowBody(r,false,heading(i)).width()-compactActionWidth(i)<QFontMetrics(Ui::font(Ui::Type::technical)).horizontalAdvance(i.data(HistoryModel::CreatedRole).toString())+space(Space::xxl);
  if(!grid())return false;
  const auto body=rowBody(r,false,heading(i));const auto metadata=metadataFor(i,inlineTextWidth(r,i),!rowColumns(body,i).created.isEmpty());
  return std::ceil(metadata->size().height())>rowContentHeight()-4-2*rowTextInset()-QFontMetrics(historyTitleFont()).height()-6;
 }
 QRect primaryRect(QRect r,const QModelIndex& i)const{
  const auto c=card(r,i);const int h=actionHeight(),detailsSpace=detailsShown(i)?listDetailsSpace():0;const int w=qMin(primaryWidth(i),qMax(0,c.width()-2*space(Space::m)-h-space(Space::s)-(grid()?detailsWidth()+space(Space::s):detailsSpace)));
  if(grid())return galleryActionRect(r,i,0);
  if(wide(r,i)){const auto columns=rowColumns(rowBody(r,false,heading(i)),i);return slotPrimary(i)?QRect(columns.actions.left(),actionTop(r,i),h,h):QRect(columns.primary.left(),actionTop(r,i),columns.primary.width(),h);}
  // Compact failures keep their title and status line whole: actions share the detail line when it fits beside them.
  if(compactRow(r,i)&&i.data(HistoryModel::FailedRole).toBool()){const int meta=QFontMetrics(Ui::font(Ui::Type::technical)).height();return QRect(c.right()-space(Space::s)-h-space(Space::s)-w,compactErrorTop(r,i)+(compactFailureActionsBelow(r,i)?compactDetailHeight(r,i)+space(Space::xs):(meta-h)/2),w,h);}
  if(compactRow(r,i)){const bool icon=compactIcon(i);const int width=icon?h:w;return QRect(c.right()-space(Space::s)-h-(icon?space(Space::xs):space(Space::s))-width,actionsBelow(r,i)?c.bottom()-h-space(Space::s):c.top()+(c.height()-h)/2,width,h);}
  if(i.data(HistoryModel::FailedRole).toBool())return QRect(c.right()-space(Space::s)-h-space(Space::s)-detailsSpace-w,c.top()+(c.height()-h)/2,w,h);
  return QRect(c.right()-space(Space::s)-h-space(Space::s)-detailsSpace-w,actionsBelow(r,i)?c.bottom()-h-space(Space::s):c.top()+(rowContentHeight()-4-h)/2,w,h);
 }
 QRect menuRect(QRect r,const QModelIndex& i)const{if(grid())return galleryActionRect(r,i,2);if(wide(r,i)){const auto columns=rowColumns(rowBody(r,false,heading(i)),i);return QRect(columns.actions.right()-actionHeight()+1,actionTop(r,i),actionHeight(),actionHeight());}
 return compactMenuRect(r,i);}
 QRect timeRect(QRect r,const QModelIndex& i)const{const auto columns=rowColumns(rowBody(r,false,heading(i)),i);return QRect(columns.created.left(),actionTop(r,i),columns.created.width(),actionHeight());}
 QRect compactMenuRect(QRect r,const QModelIndex& i)const{const auto b=primaryRect(r,i);const auto c=card(r,i);const int h=actionHeight();return QRect(c.right()-space(Space::s)-h,b.top(),h,h);}
 static QString errorText(const QModelIndex& i){return HistoryModel::statusText(i.data(HistoryModel::RecordRole).toJsonObject());}
 QSize sizeHint(const QStyleOptionViewItem&,const QModelIndex& i)const override{
  if(grid()){
   const int width=galleryWidth();return {width,galleryRow(i,width).height};
  }
  const int width=qMax(160,view_->viewport()->width()-2*view_->spacing());
  int height=rowContentHeight()+heading(i);const auto outer=QRect(0,0,width,height);
  if(compactRow(outer,i)){
   const bool below=actionsBelow(outer,i),failed=i.data(HistoryModel::FailedRole).toBool();const int metaHeight=QFontMetrics(Ui::font(Ui::Type::technical)).height();int bottom=compactMetadataTop(outer,i)+metaHeight+(below?0:qMax(0,(actionHeight()-metaHeight)/2));
   // Room for the actions centred on the detail line, inset inside the card.
   if(failed)return {width,qMax(rowContentHeight()+metaHeight+space(Space::xs)+heading(i),compactErrorTop(outer,i)+(compactFailureActionsBelow(outer,i)?compactDetailHeight(outer,i)+space(Space::xs)+actionHeight():(metaHeight+actionHeight()+1)/2)+space(Space::xs)+3)};
   height=qMax(rowContentHeight(),bottom-heading(i)+2+(below?actionHeight()+space(Space::m):0))+heading(i);return {width,height};
  }
  if(i.data(HistoryModel::FailedRole).toBool()){const auto metadata=metadataFor(i,inlineTextWidth(outer,i),false);height=qMax(rowContentHeight(),rowTextInset()+QFontMetrics(historyTitleFont()).height()+6+int(std::ceil(metadata->size().height()))+rowTextInset()+4)+heading(i);}
  if(actionsBelow(outer,i)){
   const auto body=rowBody(outer,false,heading(i));const auto metadata=metadataFor(i,body.width(),false);
   const int text=rowTextInset()+qMax(8,rowTextInset())+4+QFontMetrics(historyTitleFont()).height()+6+int(std::ceil(metadata->size().height()));
   height=qMax(rowContentHeight(),text)+heading(i)+actionHeight()+12;
  }
  return {width,height};
 }
 void paint(QPainter* p,const QStyleOptionViewItem& option,const QModelIndex& i)const override{
  const auto& t=Theme::current();p->save();p->setRenderHint(QPainter::Antialiasing);const auto outer=option.rect;const auto group=i.data(HistoryModel::DayRole).toString();
  if(const int top=heading(i)){
   // A day after the first starts below a hairline; the heading aligns with the thumbnails and the page heading.
   if(i.row()>0){p->save();p->setRenderHint(QPainter::Antialiasing,false);p->setPen(t.border);p->drawLine(outer.left()+space(Space::s),outer.top()+space(Space::m),outer.right()-space(Space::s),outer.top()+space(Space::m));p->restore();}
   paintDayHeading(*p,QRect(outer.left()+2*space(Space::s),outer.top()+top-space(Space::xs)-dayHeadingLine(),outer.width()-4*space(Space::s),dayHeadingLine()),group,i.data(HistoryModel::DayCountRole).toString());
  }
  const auto r=card(outer,i);const bool chosen=option.state&QStyle::State_Selected;const bool hover=option.state&QStyle::State_MouseOver;const bool failed=i.data(HistoryModel::FailedRole).toBool();
  const auto record=i.data(HistoryModel::RecordRole).toJsonObject();
  // Selection is neutral; keyboard focus has its own amber outline.
  if(chosen)Ui::paintSelection(*p,r);
  else if(grid())Ui::paintRoundedBox(p,r,hover?t.surfaceRaised:t.surface,{},Ui::Metric::containerRadius);
  else Ui::paintRoundedBox(p,r,hover?t.surface:t.bg,{},8);
  // The keyboard-current row carries the sidebar's accent bar, in single and multiple selection.
  if(chosen&&!grid()&&i==view_->currentIndex())p->fillRect(QRectF(r.left(),r.top()+space(Space::s),2,qMax(0,r.height()-2*space(Space::s))),t.accent);

  const int rowTop=r.top();const int rowHeight=grid()?r.height():rowContentHeight()-4;
  QRect thumb=grid()?QRect(r.left()+1,r.top()+1,r.width()-2,galleryRow(i,outer.width()).picture):QRect(r.left()+space(Space::s),rowTop+(rowHeight-historyThumbHeight)/2,historyThumbWidth,historyThumbHeight);
  // Dark pictures need an edge against the dark page: a hairline ring just outside the picture.
  if(!grid()&&Theme::scheme()==Theme::Scheme::Dark)Ui::paintRoundedBox(p,QRectF(thumb).adjusted(-1,-1,1,1),t.border,{},5);
  Ui::paintRoundedBox(p,thumb,t.well,{},4);
  const auto image=qvariant_cast<QImage>(i.data(HistoryModel::ThumbnailRole));const bool page=HistoryModel::isPage(record);QRect picture=thumb;
  p->save();p->setClipPath(Ui::roundedClip(p,thumb,4),Qt::IntersectClip);
  if(!image.isNull()){const auto target=grid()?image.size()*qMin(1.0,qMax(double(thumb.width())/image.width(),double(thumb.height())/image.height())):thumb.size();const auto scaled=scaledThumbnail(image,target);const QPoint origin(thumb.center().x()-scaled.width()/2,thumb.center().y()-scaled.height()/2);p->drawImage(origin,scaled);if(!grid())picture=QRect(origin,scaled.size()).intersected(thumb);if(video(record)&&!page)paintVideoBadge(*p,grid()?thumb:QRect(origin,scaled.size()),HistoryModel::duration(image.text(HistoryModel::durationKey).toLongLong()));}
  else{
   // No preview: an honest file-type glyph, never a fabricated picture. A page shows its first item's type.
   auto category=record["category"].toString();const int side=grid()?36:24;
   if(page){const auto items=HistoryModel::pageItems(record);const auto type=items.isEmpty()?QString():items.first().toObject().value("type").toString();category=type.startsWith("image/")?"images":type.startsWith("video/")?"videos":type.startsWith("text/")?"text":"other";}
   Ui::icon(category=="images"?"images":category=="videos"?"record":category=="text"?"clipboard":"document").paint(p,QRect(thumb.center()-QPoint(side/2,side/2),QSize(side,side)));
  }
  p->restore();
  // #2179: a page carries the page-stack badge at its picture's lower right (a gallery's recovery action is lower left).
  if(page)paintPageBadge(*p,picture,grid());

  // The primary action uses its own measured width; hover icons keep a fixed slot.
  const auto action=i.data(HistoryModel::PrimaryActionRole).toString();const bool showPrimary=primaryShown(i);const bool routineActionsShown=inlineActions(i)&&(hover||chosen||(grid()&&(i==view_->currentIndex()||i==actionIndex_))||((option.state&QStyle::State_HasFocus)&&view_->hasFocus()));const bool actionsShown=routineActionsShown||(inlineActions(i)&&(recovery(i)||(grid()&&failed)));
  const auto primaryBounds=primaryRect(outer,i);const auto moreBounds=menuRect(outer,i);
  const QRect body=grid()?galleryBody(outer,i):rowBody(outer,false,heading(i));
  const auto columns=grid()?Columns{body,{},{},{}}:rowColumns(body,i);
  const bool below=actionsBelow(outer,i),compact=compactRow(outer,i);
  int itemWidth=qMax(0,columns.item.width()-12);
  if(compact)itemWidth=qMax(0,body.width()-(below||failed?0:compactActionWidth(i)));
  else if(!grid()&&!below)itemWidth=inlineTextWidth(outer,i);
  else if(grid()||below)itemWidth=body.width();
  const auto titleFont=historyTitleFont(!grid()&&chosen),metaFont=Ui::font(Ui::Type::technical);
  const int lineTop=grid()?body.top():rowTop+(compact?compactTextInset():rowTextInset());
  // #2079: an encrypted link shows a lock before its name.
  if(!grid()){const int titleHeight=QFontMetrics(titleFont).height();int lock=0;
   if(i.data(HistoryModel::RecordRole).toJsonObject()["encrypted"].toBool()){lock=titleHeight-2;Ui::icon("lock").paint(p,QRect(columns.item.left(),lineTop+1,lock,lock));lock+=space(Space::xs);}
   Ui::paintText(*p,QRectF(columns.item.left()+lock,lineTop,itemWidth-lock,titleHeight),i.data().toString(),t.text,titleFont,Qt::AlignLeft|Qt::AlignVCenter,compact?Qt::ElideRight:titleElision(i.data().toString()));}
  const int metadataWidth=compact?qMax(20,body.width()-(below||failed?0:compactActionWidth(i))):!grid()&&failed?inlineTextWidth(outer,i):itemWidth;
  const int metadataTop=compact?compactMetadataTop(outer,i):lineTop+QFontMetrics(titleFont).height()+(grid()?space(Space::xs):6);
  const QRectF metadata(columns.item.left(),metadataTop,metadataWidth,QFontMetrics(metaFont).height());
  if(compact){
   const int statusFacts=failed?compactStatusFacts(outer,i):0;const auto document=metadataFor(i,metadataWidth,false,false,true,false,statusFacts);p->save();p->translate(metadata.topLeft());p->setClipRect(QRectF(0,0,metadataWidth,QFontMetrics(metaFont).height()));document->drawContents(p);p->restore();
   if(failed){const bool own=compactFailureActionsBelow(outer,i);QTextDocument error;compactFailureDetail(error,i,body.width()-(own?0:compactActionWidth(i)),statusFacts,own);p->save();p->translate(body.left(),compactErrorTop(outer,i));p->setClipRect(QRectF(0,0,body.width(),own?compactDetailHeight(outer,i):QFontMetrics(metaFont).height()));error.drawContents(p);p->restore();}
  }
  else if(!grid()){const auto document=metadataFor(i,metadataWidth,false,true);p->save();p->translate(metadata.topLeft());const int available=below?r.bottom()-actionHeight()-12-metadata.top()+1:r.bottom()-metadata.top()+1;p->setClipRect(QRectF(0,0,metadataWidth,available));document->drawContents(p);p->restore();}
  else{
   // The name, then the detail line at the caption's foot with the time at its right.
   const auto caption=galleryCaption(i,body.width());const QFontMetrics titleMetrics(titleFont);int y=body.top();
   // #2079: the encrypted lock leads the first line of the name, as in the list.
   int lock=0;if(i.data(HistoryModel::RecordRole).toJsonObject()["encrypted"].toBool()){lock=titleMetrics.height()-2;Ui::icon("lock").paint(p,QRect(body.left(),y+1,lock,lock));lock+=space(Space::xs);}
   for(const auto& line:caption.title){Ui::paintText(*p,QRectF(body.left()+lock,y,body.width()-lock,titleMetrics.height()),line,t.text,titleFont,Qt::AlignLeft|Qt::AlignVCenter,lock?Qt::ElideRight:Qt::ElideNone);y+=titleMetrics.height();lock=0;}
   const int metaHeight=QFontMetrics(metaFont).height();
   if(caption.detail){const int top=body.top()+body.height()-metaHeight;p->save();p->translate(body.left(),top);p->setClipRect(QRectF(0,0,body.width(),metaHeight));caption.detail->drawContents(p);p->restore();Ui::paintText(*p,QRectF(body.left(),top,body.width(),metaHeight),i.data(HistoryModel::CreatedRole).toString(),t.textSecondary,metaFont,Qt::AlignRight|Qt::AlignVCenter);}
   else if(caption.failure){const int top=body.top()+titleMetrics.height()+space(Space::xs);caption.failure->draw(p,QPointF(body.left(),top));const auto last=caption.failure->lineAt(caption.failure->lineCount()-1);const int lineHeight=QFontMetrics(Ui::font(Ui::Type::body)).height();
    if(caption.time)Ui::paintText(*p,QRectF(body.left(),top+(caption.timeBelow?1:caption.failure->lineCount()-1)*lineHeight,body.width(),lineHeight),i.data(HistoryModel::CreatedRole).toString(),t.textSecondary,metaFont,Qt::AlignRight|Qt::AlignVCenter);Q_UNUSED(last);}
  }
  if(!grid()){
   // The time column: right-aligned, apart from the picture so it never reads as a duration.
   if(!compact)Ui::paintText(*p,QRectF(timeRect(outer,i)),i.data(HistoryModel::CreatedRole).toString(),t.textSecondary,Ui::font(Ui::Type::technical),Qt::AlignRight|Qt::AlignVCenter);

  }
  if(actionsShown){
   auto* style=view_->style();
   // Actions on the picture keep a backdrop that stays readable over any image.
   if(paintQuiet_->property("uiOnMedia").toBool()!=grid())paintQuiet_->setProperty("uiOnMedia",grid());
   if(grid()){p->save();p->setPen(Qt::NoPen);p->setBrush(Theme::mediaScrim());for(const auto& backdrop:{moreBounds,showPrimary&&slotPrimary(i)?primaryBounds:QRect()})if(!backdrop.isEmpty())Ui::paintRoundedBox(p,backdrop,Theme::mediaScrim(),{},Ui::Metric::compactRadius);p->restore();}
   if(showPrimary&&(!grid()||i!=actionIndex_||!primary_->isVisible())){QStyleOptionButton button;button.rect=primaryBounds;const bool icon=iconPrimary(outer,i);button.text=icon?QString{}:action;if(rowAction(i)==HistoryModel::RowAction::CopyLink||icon){button.icon=Ui::icon("copy");button.iconSize=QSize(Ui::scaled(16),Ui::scaled(16));}button.state=QStyle::State_Enabled|(option.state&QStyle::State_MouseOver&&primaryBounds.contains(view_->viewport()->mapFromGlobal(QCursor::pos()))?QStyle::State_MouseOver:QStyle::State_None);if(pressed_==i&&pressedAction_==1)button.state|=QStyle::State_Sunken;button.fontMetrics=QFontMetrics(Ui::font());p->save();p->setFont(Ui::font());style->drawControl(QStyle::CE_PushButton,&button,p,(grid()&&!recovery(i))||(!grid()&&iconPrimary(outer,i))?paintQuiet_:paintSecondary_);p->restore();}
   if(grid()&&detailsShown(i)&&(i!=view_->currentIndex()||!details_->isVisible())){QStyleOptionButton button;button.rect=detailsRect(outer,i);button.text=strings::history::window::details();button.state=QStyle::State_Enabled;style->drawControl(QStyle::CE_PushButton,&button,p,details_);}
   if(!grid()||i!=actionIndex_||!more_->isVisible()){QStyleOptionButton more;more.rect=moreBounds;more.state=QStyle::State_Enabled|(moreBounds.contains(view_->viewport()->mapFromGlobal(QCursor::pos()))?QStyle::State_MouseOver:QStyle::State_None);style->drawPrimitive(QStyle::PE_PanelButtonCommand,&more,p,more_);const int side=Ui::scaled(Ui::Metric::icon);Ui::paintChromeGlyph(*p,QRectF(moreBounds.center().x()-side/2.0,moreBounds.center().y()-side/2.0,side,side),"more",grid()?Theme::onMedia():t.textSecondary);}
  }
  if(i.data(HistoryModel::ActiveRole).toBool()){const int progress=i.data(HistoryModel::ProgressRole).toInt();if(progress>=0){QRectF bar(grid()?galleryPictureRect(outer,i).left():columns.item.left(),grid()?galleryPictureRect(outer,i).bottom()-2:r.bottom()-(below?actionHeight()+12:0)-8,qMax(20,itemWidth),3);Ui::paintRoundedBox(p,bar,t.surfaceRaised,{},1.5);bar.setWidth(bar.width()*progress/100);Ui::paintRoundedBox(p,bar,t.text,{},1.5);}}
  if((option.state&QStyle::State_HasFocus)&&view_->hasFocus()&&view_->window()->testAttribute(Qt::WA_KeyboardFocusChange))Ui::paintRoundedBox(p,r,{},t.accent,8);
  p->restore();
 }
 // #2182: the current press is on an inline action, so it starts no drag.
 bool actionPressed()const{return pressed_.isValid();}
 bool editorEvent(QEvent* event,QAbstractItemModel*,const QStyleOptionViewItem& option,const QModelIndex& i)override{
  if(event->type()!=QEvent::MouseButtonPress&&event->type()!=QEvent::MouseButtonRelease)return false;
  auto* mouse=static_cast<QMouseEvent*>(event);if(mouse->button()!=Qt::LeftButton)return false;
  const auto pos=mouse->position().toPoint();const int target=!inlineActions(i)?0:primaryShown(i)&&primaryRect(option.rect,i).contains(pos)?1:detailsShown(i)&&detailsRect(option.rect,i).contains(pos)?2:menuRect(option.rect,i).contains(pos)?3:0;
  if(event->type()==QEvent::MouseButtonPress){cancelPress();if(target){pressed_=i;pressedAction_=target;pressPosition_=pos;view_->viewport()->update();}return target!=0;}
  const bool activate=target&&pressed_==i&&pressedAction_==target&&(pos-pressPosition_).manhattanLength()<=QApplication::startDragDistance();cancelPress();if(!activate)return false;
  if(target==1&&primary)primary(i);else if(target==2&&details)details(i);else if(target==3&&menu)menu(i,mouse->globalPosition().toPoint());return true;
 }
private:
 void cancelPress(){pressed_=QPersistentModelIndex{};pressedAction_=0;view_->viewport()->update();}
 mutable QHash<std::pair<int,int>,std::pair<QString,GalleryCaption>> captions_;
 struct Metadata {QString status;QFont font;std::shared_ptr<QTextDocument> document;};
 mutable QHash<quint64,Metadata> metadata_;
 // Scaled previews for the cards on screen, in KiB; dropped while the list is hidden.
 mutable QCache<std::pair<qint64,std::pair<std::pair<int,int>,int>>,QImage> thumbnails_{6144};
 mutable QHash<std::pair<std::pair<int,int>,std::pair<int,int>>,GalleryRow> passRows_;mutable QHash<QString,int> passPrimaryWidths_;mutable bool passQueued_=false;
 QListView* view_;QToolButton *primary_,*details_,*more_,*paintSecondary_,*paintQuiet_;QPersistentModelIndex pressed_,hovered_,actionIndex_;bool menuOpen_=false;int pressedAction_=0;QPoint pressPosition_;
};
}
namespace {
// The History list and gallery. The day at the top of the viewport keeps its
// heading pinned over the rows scrolling under it: painted after the rows,
// taking no clicks, and keyboard movement never leaves the current row under it.
class HistoryList final:public QListView {
public:
 explicit HistoryList(QWidget* parent):QListView(parent){
  connect(verticalScrollBar(),&QScrollBar::valueChanged,this,[this](int value){const int moved=qAbs(value-lastScroll_);lastScroll_=value;
   // Scrolling moves the pixels already drawn: repaint where the pinned heading was and is.
   if(pinnedShown_||viewMode()==IconMode)viewport()->update(QRect(0,0,viewport()->width(),pinnedHeadingHeight()+moved+2));});
 }
 struct Pinned {bool shown=false;QString title,count;int top=0;};
 // Gallery day sections: each day starts a new row of tiles under its heading.
 // QListView places icon-mode items itself only with free movement; the flow
 // still sizes them, then each tile moves to its section's grid (doItemsLayout).
 std::function<int()> columns;
 // #2182: History draws the drag itself. QListView's own drag would move gallery
 // tiles inside the view (free movement) and offer Move to the drop target.
 // The drag starts from the row the press landed on, never from a press an inline
 // action button took (actionPressed), whatever else is selected.
 std::function<void(const QModelIndex&)> dragOut;std::function<bool()> actionPressed;
 void startDrag(Qt::DropActions)override{if(dragOut&&dragFrom_.isValid())dragOut(dragFrom_);}
 std::pair<int,int> run(int row)const{return row>=0&&row<int(runs_.size())?runs_.at(row):std::pair<int,int>{row,row+1};}
 void doItemsLayout()override{
  const bool gallery=viewMode()==IconMode&&model();if(gallery)computeRuns();else{runs_.clear();headings_.clear();}
  QListView::doItemsLayout();if(gallery)placeTiles();
 }
 // The section whose heading has scrolled above the viewport's top edge.
 Pinned pinned()const{
  Pinned result;if(!model()||!model()->rowCount())return result;
  if(viewMode()==IconMode){
   const int offset=verticalOffset();int current=-1;for(int i=0;i<headings_.size();++i)if(headings_[i].line.top()-offset<0)current=i;
   if(current<0)return result;const auto first=model()->index(headings_[current].row,0);result.shown=true;result.title=first.data(HistoryModel::SectionRole).toString();result.count=first.data(HistoryModel::DayCountRole).toString();
   if(current+1<headings_.size()){const int arriving=headings_[current+1].hairline-offset;result.top=qMin(0,arriving-pinnedHeadingHeight());}
   return result;
  }
  QModelIndex top;for(int y=0;y<qMin(viewport()->height(),pinnedHeadingHeight()*2)&&!top.isValid();y+=4)top=QListView::indexAt(QPoint(viewport()->width()/2,y));
  if(!top.isValid())return result;const auto title=top.data(HistoryModel::SectionRole).toString();if(title.isEmpty())return result;
  int start=top.row();while(start>0&&model()->index(start-1,0).data(HistoryModel::SectionRole).toString()==title)--start;
  const auto first=visualRect(model()->index(start,0));const int ownHeading=first.top()+dayHeadingHeight(start==0)-space(Space::xs)-dayHeadingLine();
  if(ownHeading>=0)return result;
  result.shown=true;result.title=title;result.count=top.data(HistoryModel::DayCountRole).toString();
  // The next day's heading pushes the pinned one up as it arrives.
  for(int row=top.row()+1;row<model()->rowCount();++row){const auto next=model()->index(row,0);if(next.data(HistoryModel::DayRole).toString().isEmpty())continue;const int arriving=visualRect(next).top()+space(Space::m);result.top=qMin(0,arriving-pinnedHeadingHeight());break;}
  return result;
 }
 // The pinned heading covers the top of the viewport: nothing under it is hit,
 // hovered or pressed through it.
 int coveredHeight()const{const auto pin=pinned();return pin.shown?pin.top+pinnedHeadingHeight():0;}
 QModelIndex indexAt(const QPoint& point)const override{return point.y()<coveredHeight()?QModelIndex{}:QListView::indexAt(point);}
 void scrollTo(const QModelIndex& index,ScrollHint hint=EnsureVisible)override{
  QListView::scrollTo(index,hint);
  if(!index.isValid()||(viewMode()==ListMode&&!index.data(HistoryModel::DayRole).toString().isEmpty()))return;
  const auto pin=pinned();const int covered=pin.shown?pin.top+pinnedHeadingHeight():0;const auto rect=visualRect(index);
  if(pin.shown&&rect.top()<covered)verticalScrollBar()->setValue(verticalScrollBar()->value()-(covered-rect.top()));
 }
protected:
 // A press on the pinned heading stays there: it neither selects the row under it nor clears the selection.
 void mousePressEvent(QMouseEvent* event)override{if((swallowed_=event->position().toPoint().y()<coveredHeight())){event->accept();dragFrom_=QPersistentModelIndex{};return;}const QPersistentModelIndex at=indexAt(event->position().toPoint());QListView::mousePressEvent(event);dragFrom_=actionPressed&&actionPressed()?QPersistentModelIndex{}:at;}
 void mouseDoubleClickEvent(QMouseEvent* event)override{if((swallowed_=event->position().toPoint().y()<coveredHeight())){event->accept();return;}QListView::mouseDoubleClickEvent(event);}
 void mouseMoveEvent(QMouseEvent* event)override{if(swallowed_&&event->buttons()!=Qt::NoButton){event->accept();return;}QListView::mouseMoveEvent(event);}
 void mouseReleaseEvent(QMouseEvent* event)override{if(std::exchange(swallowed_,false)){event->accept();return;}QListView::mouseReleaseEvent(event);}
 void paintEvent(QPaintEvent* event)override{
  QListView::paintEvent(event);QPainter painter(viewport());const auto& t=Theme::current();
  if(viewMode()==IconMode)for(const auto& heading:headings_){const int offset=verticalOffset();if(!event->rect().intersects(QRect(0,heading.hairline-offset,viewport()->width(),heading.line.bottom()-heading.hairline+1)))continue;
   if(!heading.first)painter.fillRect(QRect(space(Space::s),heading.hairline-offset,qMax(0,viewport()->width()-2*space(Space::s)),1),t.border);const auto first=model()->index(heading.row,0);paintDayHeading(painter,heading.line.translated(0,-offset),first.data(HistoryModel::DayRole).toString(),first.data(HistoryModel::DayCountRole).toString());}
  const auto pin=pinned();pinnedShown_=pin.shown;if(!pin.shown)return;const int height=pinnedHeadingHeight();const QRect band(0,pin.top,viewport()->width(),height);
  painter.fillRect(band,t.bg);painter.fillRect(QRect(space(Space::s),band.bottom(),qMax(0,viewport()->width()-2*space(Space::s)),1),t.border);
  const int left=viewMode()==IconMode?space(Space::s):2*space(Space::s);paintDayHeading(painter,QRect(left,pin.top+space(Space::s),viewport()->width()-left-2*space(Space::s),dayHeadingLine()),pin.title,pin.count);
 }
private:
 bool swallowed_=false;QPersistentModelIndex dragFrom_;
 void computeRuns(){
  const int count=model()->rowCount(),width=qMax(1,columns?columns():1);runs_.assign(count,{0,0});int start=0;
  for(int row=0;row<=count;++row){const bool section=row<count&&row>0&&!model()->index(row,0).data(HistoryModel::DayRole).toString().isEmpty();if(row==count||section||row-start==width){for(int i=start;i<row;++i)runs_[i]={start,row};start=row;}}
 }
 void placeTiles(){
  headings_.clear();const int count=model()->rowCount();int y=spacing(),row=0;
  while(row<count){const auto [start,end]=runs_.at(row);const auto first=model()->index(start,0);const auto title=first.data(HistoryModel::DayRole).toString();
   if(!title.isEmpty()){Heading heading;heading.first=start==0;heading.hairline=y+(heading.first?0:space(Space::m));y+=heading.first?space(Space::s):space(Space::m)+1+space(Space::l);heading.line=QRect(space(Space::s),y,qMax(0,viewport()->width()-2*space(Space::s)),dayHeadingLine());heading.row=start;heading.title=title;headings_.append(heading);y+=dayHeadingLine()+space(Space::xs);}
   int height=0,x=spacing();for(int i=start;i<end;++i){const auto index=model()->index(i,0);const auto size=rectForIndex(index).size();setPositionForIndex(QPoint(x,y),index);x+=size.width()+spacing();height=qMax(height,size.height());}
   y+=height+spacing();row=qMax(end,row+1);}
 }
 struct Heading {QRect line;int hairline=0,row=0;QString title;bool first=false;};
 std::vector<std::pair<int,int>> runs_;QList<Heading> headings_;
 int lastScroll_=0;bool pinnedShown_=false;
};
}
// Keeps a control reached from the keyboard in its scroll area's view while it holds the focus: a
// move or size change of it, or of a box between it and the scrolled widget, scrolls it back in (#2261).
namespace {
class FocusFollower final:public QObject{
public:
 using QObject::QObject;
 void follow(QScrollArea* scroll,QWidget* focused){
  scroll_=scroll;focused_=focused;for(auto* w=focused;w&&w!=scroll->widget();w=w->parentWidget()){w->installEventFilter(this);path_.append(w);}
  // The scroll range grows after the boxes inside are laid out, so a move past the old end is followed then.
  range_=connect(scroll->verticalScrollBar(),&QScrollBar::rangeChanged,this,[this]{keepInView();});
  // Scrolling away by hand (wheel, drag, page or arrow; never ensureWidgetVisible's setValue) ends it
  // until the next keyboard move, so a later relayout never pulls the view back.
  for(auto* bar:{scroll->verticalScrollBar(),scroll->horizontalScrollBar()})actions_.append(connect(bar,&QAbstractSlider::actionTriggered,this,[this]{clear();}));
 }
 void clear(){for(const auto& w:std::as_const(path_))if(w)w->removeEventFilter(this);path_.clear();disconnect(range_);for(const auto& c:std::as_const(actions_))disconnect(c);actions_.clear();scroll_.clear();focused_.clear();}
protected:
 bool eventFilter(QObject*,QEvent* event)override{if(event->type()==QEvent::Move||event->type()==QEvent::Resize)keepInView();return false;}
private:
 void keepInView(){if(scroll_&&focused_&&focused_->hasFocus()&&scroll_->widget()&&scroll_->widget()->isAncestorOf(focused_))scroll_->ensureWidgetVisible(focused_);}
 QPointer<QScrollArea> scroll_;QPointer<QWidget> focused_;QList<QPointer<QWidget>> path_;QMetaObject::Connection range_;QList<QMetaObject::Connection> actions_;
};
}
HistoryWindow::HistoryWindow(UiSession& session,QWidget* parent):RetainedWindow(parent),session_(session){
 chooser_=new FileDialog(this);
 setObjectName("historyPage");setWindowTitle(putgd::strings::core::window::title(strings::history::window::history_topic()));resize(1080,760);auto* page=new QHBoxLayout(this);page->setContentsMargins(0,0,0,0);page->setSpacing(0);
 // Sidebar: categories and failed uploads.
 auto* sidebar=new Ui::Surface("surface",Qt::RightEdge,this);sidebar->setObjectName("historySidebar");sidebar->setFixedWidth(Ui::railWidth());page->addWidget(sidebar);
 auto* side=new QVBoxLayout(sidebar);side->setContentsMargins(space(Space::m),space(Space::l),space(Space::m),space(Space::l));side->setSpacing(space(Space::s));
 // The scroll areas are no Tab stops of their own (#2248): unnamed and drawing nothing, they took focus
 // a user could not see. Tab into a control inside still scrolls it into view.
 auto* navigationScroll=new QScrollArea(sidebar);navigationScroll->setObjectName("historyNavigationScroll");navigationScroll->setFocusPolicy(Qt::NoFocus);navigationScroll->setFrameShape(QFrame::NoFrame);navigationScroll->setWidgetResizable(true);navigationScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);Ui::transparentView(navigationScroll);side->addWidget(navigationScroll,1);auto* navigation=new Ui::Surface("surface",{},navigationScroll);navigation->setObjectName("historyNavigation");auto* navigationBox=new QVBoxLayout(navigation);navigationBox->setContentsMargins(0,0,0,0);navigationBox->setSpacing(space(Space::s));navigationScroll->setWidget(navigation);
 categories_=new QListWidget(sidebar);categories_->setObjectName("historyCategories");categories_->setAccessibleName(strings::history::window::show_history_items());categories_->setFrameShape(QFrame::NoFrame);categories_->setIconSize(QSize(18,18));categories_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);categories_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);categories_->setItemDelegate(new HistoryCategoryDelegate(categories_));Ui::transparentView(categories_);categories_->setMouseTracking(true);
 for(const auto& [glyph,label,category]:QList<std::tuple<QString,QString,QString>>{{"history",strings::history::window::all_items(),""},{"images",strings::history::window::images(),"images"},{"record",strings::history::window::recordings(),"videos"},{"document",strings::history::window::other_files(),"text+other"}}){auto* item=new QListWidgetItem(Ui::icon(glyph),label,categories_);item->setData(Ui::NavigationDelegate::WrapLabelRole,true);item->setData(Qt::UserRole,category);}
 categories_->setCurrentRow(0);
 // Keep every category on one line at the current text size.

 {auto* separator=new QListWidgetItem(categories_);separator->setFlags(Qt::NoItemFlags);separator->setSizeHint(QSize(0,9));auto* failed=new QListWidgetItem(Ui::icon("failed-uploads"),strings::history::window::failed_uploads(),categories_);failed->setData(Ui::NavigationDelegate::WrapLabelRole,true);failed->setData(Qt::UserRole,"failed");}
 categories_->setFixedHeight(5*Ui::scaled(Ui::Metric::navRow)+13);navigationBox->addWidget(categories_);

 navigationBox->addStretch();
 auto* content=new QWidget(this);content->setObjectName("historyContent");page->addWidget(content,1);auto* layout=new QVBoxLayout(content);layout->setContentsMargins(0,0,0,0);layout->setSpacing(0);
 auto* headerBar=new HistoryHeader(content);headerBar->setObjectName("historyHeader");auto* toolbar=new QWidget(headerBar);toolbar->installEventFilter(this);toolbar->setObjectName("historyCompactControls");toolbar->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);auto* headerBox=new QVBoxLayout(headerBar);headerBox->setContentsMargins(0,0,0,0);headerBox->addWidget(toolbar);auto* header=new QGridLayout(toolbar);header->setSizeConstraint(QLayout::SetNoConstraint);header->setContentsMargins(space(Space::xxl),Ui::pageHeaderTop(),space(Space::l),space(Space::s));header->setRowMinimumHeight(0,Ui::Metric::control);header->setSpacing(space(Space::s));header->setVerticalSpacing(space(Space::xs));// The page is already named by the navigation; the heading names what is shown.
 // Long combined headings ("Recordings · failed uploads") elide before they crowd search.
 // The compact layout opens the inspector over the list; this returns to it.
 detailsBack_=Ui::toolButton(strings::history::window::back_to_list(),{},"quiet",this);detailsBack_->setObjectName("historyDetailsBack");detailsBack_->setProperty("uiFlush",true);detailsBack_->setIcon(Ui::chromeIcon("chevron-left"));detailsBack_->setIconSize(QSize(14,14));detailsBack_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);detailsBack_->setToolTip(strings::history::window::back_to_list_esc());detailsBack_->hide();header->addWidget(detailsBack_,0,0);connect(detailsBack_,&QToolButton::clicked,this,[this]{setDetailsOpen(false);});
 {auto* back=new QAction(this);back->setObjectName("historyDetailsEscape");back->setShortcut(QKeySequence(Qt::Key_Escape));back->setShortcutContext(Qt::WidgetWithChildrenShortcut);back->setEnabled(false);addAction(back);connect(back,&QAction::triggered,this,[this]{for(auto* child:children())if(auto* editor=dynamic_cast<HistoryFilterEditor*>(child);editor&&editor->isVisible()){editor->close();return;}if(enlargedStage_&&!enlargedStage_->isHidden())leaveStage();else if(expandedPreview_&&expandedPreview_->isVisible())expandedPreview_->reject();else if(paneVisible())closeDetails();else if(table_->selectionModel()->selectedRows().size()>1){table_->clearSelection();(filmMode_?static_cast<QListView*>(strip_):table_)->setFocus(Qt::OtherFocusReason);}});}
 auto* heading=new Ui::ElidedLabel(this);heading->setText(strings::history::window::all_items());heading->setObjectName("historyHeading");heading->setElideMode(Qt::ElideRight);heading->setTextFormat(Qt::PlainText);Ui::role(heading,"title");auto* headingGroup=new QWidget(toolbar);headingGroup->setObjectName("historyHeadingGroup");headingGroup->setFixedHeight(Ui::scaled(Ui::Metric::control));auto* headingBox=new QHBoxLayout(headingGroup);headingBox->setContentsMargins(0,0,0,0);headingBox->setSpacing(space(Space::s));headingBox->addWidget(heading,0,Qt::AlignVCenter);count_=new Ui::ElidedLabel(headingGroup);count_->setObjectName("historyCount");static_cast<Ui::ElidedLabel*>(count_)->setElideMode(Qt::ElideRight);Ui::role(count_,"bodySecondary");headingBox->addWidget(count_,1,Qt::AlignVCenter);headingBox->addStretch();header->addWidget(headingGroup,0,0);header->setColumnStretch(0,1);
 auto* search=new QLineEdit(this);search->setObjectName("historySearch");search->setAccessibleName(strings::history::window::search_history_by_file_name());search->setPlaceholderText(strings::history::window::search_history());search->setMaxLength(256);search->setClearButtonEnabled(true);search->setMinimumWidth(180);search->setMaximumWidth(300);header->setHorizontalSpacing(space(Space::l));header->addWidget(search,0,1);
 // Filter opens the add-filter menu directly; active filters show as chips under the header.
 auto* advancedToggle=Ui::toolButton(strings::history::window::filter(),"filter","quiet",this);advancedToggle->setObjectName("historyFiltersExpanded");advancedToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);advancedToggle->setAccessibleName(strings::history::window::filter_history());advancedToggle->setToolTip(strings::history::window::add_a_filter());advancedToggle->setPopupMode(QToolButton::InstantPopup);header->addWidget(advancedToggle,0,2);filtersToggle_=advancedToggle;
 // Restrictions stay visible while the filters are collapsed: "Filters · N" and the way back.
 clearFilters_=Ui::toolButton(strings::history::window::clear_filters(),{},"quiet",this);clearFilters_->setObjectName("historyClearFilters");clearFilters_->setToolTip(strings::history::window::clear_active_filters_search_category());clearFilters_->hide();connect(clearFilters_,&QToolButton::clicked,this,[this]{clearFilters(false);});
 // List and Gallery: one segmented choice.
 // An icon segmented control, so it never reads as a second row of tabs.
 auto* listButton=new QToolButton(this);listButton->setObjectName("historyListMode");listButton->setIcon(Ui::icon("view-list"));listButton->setCheckable(true);listButton->setChecked(true);listButton->setAccessibleName(strings::history::window::list_view());listButton->setToolTip(strings::history::window::list_view());grid_=new QToolButton(this);grid_->setObjectName("historyGridMode");grid_->setIcon(Ui::icon("view-grid"));grid_->setCheckable(true);grid_->setAccessibleName(strings::history::window::gallery_view());grid_->setToolTip(strings::history::window::gallery_view());auto* views=new Ui::SegmentTrack(this);views->setObjectName("historyViewMode");views->setAccessibleName(strings::history::window::history_view());filmButton_=new QToolButton(views);
 filmButton_->setObjectName("historyFilmstripMode");
 filmButton_->setIcon(Ui::icon("view-strip"));filmButton_->setCheckable(true);
 filmButton_->setAccessibleName(strings::history::window::filmstrip_view());
 filmButton_->setToolTip(filmButton_->accessibleName());
 connect(filmButton_,&QToolButton::clicked,this,[this]{chooseView("filmstrip");});
 for(auto* b:{listButton,grid_,filmButton_}){b->setFocusPolicy(Qt::StrongFocus);b->setToolButtonStyle(Qt::ToolButtonIconOnly);b->setIconSize(QSize(Ui::scaled(Ui::Metric::icon),Ui::scaled(Ui::Metric::icon)));Ui::focusTooltips(b);views->addButton(b);}header->addWidget(views,0,4);
 filmButton_->setVisible(Theme::silver());
 auto* category=Ui::toolButton({},"history","quiet",headingGroup);
 category->setObjectName("historyCategoryMenu");
 category->setAccessibleName(categories_->accessibleName());category->setToolTip(categories_->accessibleName());
 category->setPopupMode(QToolButton::InstantPopup);
 failedShortcut_=new QPushButton(headingGroup);
 failedShortcut_->setObjectName("historyFailedShortcut");
 Ui::role(failedShortcut_,"danger");
 failedShortcut_->hide();
 headingBox->insertWidget(1,failedShortcut_);
 connect(failedShortcut_,&QPushButton::clicked,this,[this]{categories_->setCurrentRow(5);});
 if(Theme::silver()){
  heading->hide();
  category->setText(heading->text());
  category->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
 }
 auto* choices=new QMenu(category);category->setMenu(choices);headingBox->insertWidget(0,category);
 connect(choices,&QMenu::aboutToShow,this,[this,choices]{
  choices->clear();
  for(int i=0;i<categories_->count();++i){
   auto* item=categories_->item(i);
   if(!(item->flags()&Qt::ItemIsEnabled)){choices->addSeparator();continue;}
   auto* entry=choices->addAction(item->icon(),item->text());entry->setCheckable(true);entry->setChecked(i==categories_->currentRow());
   connect(entry,&QAction::triggered,this,[this,i]{categories_->setCurrentRow(i);});
  }
 });
 // The details pane's switch: pressed while details are on.
 detailsToggle_=Ui::toolButton({},"panel-right","quiet",this);detailsToggle_->setObjectName("historyDetailsToggle");detailsToggle_->setCheckable(true);detailsToggle_->setChecked(true);detailsToggle_->setIconSize(QSize(Ui::scaled(Ui::Metric::icon),Ui::scaled(Ui::Metric::icon)));detailsToggle_->setFixedSize(Ui::scaled(Ui::Metric::control),Ui::scaled(Ui::Metric::control));Ui::focusTooltips(detailsToggle_);header->addWidget(detailsToggle_,0,5);connect(detailsToggle_,&QToolButton::clicked,this,[this]{toggleDetails();});
 layout->addWidget(headerBar);
 connect(listButton,&QToolButton::clicked,this,[this]{chooseView("list");});connect(grid_,&QToolButton::clicked,this,[this]{chooseView("gallery");});
 // Active filters as chips, aligned with the heading; at most two lines.
 filterChips_=new HistoryChipRow(headerBar);filterChips_->setObjectName("historyFilterChips");filterChips_->setContentsMargins(space(Space::xxl),0,space(Space::l),space(Space::s));filterChips_->setAccessibleName(strings::history::window::active_filters());filterChips_->hide();
 auto* advanced=new QWidget(this);advanced->setObjectName("historyFiltersPanel");auto* advancedBox=new QVBoxLayout(advanced);advancedBox->setContentsMargins(space(Space::l),0,space(Space::l),space(Space::m));advancedBox->setSpacing(space(Space::s));auto* filters=new QGridLayout;filters->setContentsMargins(0,0,0,0);filters->setAlignment(Qt::AlignTop);filters->setHorizontalSpacing(space(Space::s));filters->setVerticalSpacing(space(Space::s));const QStringList keys{"from","to","mime","profileId","uploadStatus","localStatus","remoteStatus"};const QStringList labels{strings::history::window::from_date(),strings::history::window::through_date(),strings::history::window::file_type(),strings::history::window::destination(),strings::history::window::upload_state(),strings::history::window::local_copy_state(),strings::history::window::remote_file_state()};
 QList<QWidget*> filterCells;QMap<QString,QWidget*> filterWidgets;auto* technical=new QWidget(advanced);auto* techBox=new QVBoxLayout(technical);techBox->setContentsMargins(0,0,0,0);technical->hide();
 for(int i=0;i<keys.size();++i){const auto key=keys[i];auto* raw=new QLineEdit(advanced);raw->setMaxLength(256);raw->setObjectName("historyFilter"+key);raw->setAccessibleName(labels[i]);raw->hide();connect(raw,&QLineEdit::returnPressed,this,&HistoryWindow::applyFilters);
  auto* cell=new QWidget(advanced);auto* field=new QVBoxLayout(cell);cell->setMinimumWidth(Ui::scaled(160));field->setContentsMargins(0,0,0,0);field->setSpacing(space(Space::xs));field->setAlignment(Qt::AlignTop);auto* label=new QLabel(labels[i],cell);label->setWordWrap(true);Ui::role(label,"caption");label->setFixedHeight(qMax(Ui::scaled(20),label->fontMetrics().height()));field->addWidget(label);
  if(key=="from"||key=="to"){
   auto* line=new QHBoxLayout;line->setContentsMargins(0,0,0,0);line->setSpacing(space(Space::xs));auto* date=new HistoryDate(cell);date->setObjectName("historyDate"+key);date->setDisplayFormat(QLocale().dateFormat(QLocale::ShortFormat));date->setAccessibleName(labels[i]);date->setFixedHeight(qMax(Ui::scaled(32),date->fontMetrics().height()+space(Space::s)));label->setBuddy(date);line->addWidget(date,1);auto* clear=Ui::toolButton({}, {},"quiet",cell);clear->setObjectName("historyDateClear"+key);clear->setIcon(Ui::chromeIcon("close"));clear->setFixedSize(Ui::scaled(32),Ui::scaled(32));clear->setAccessibleName(key=="from"?strings::history::window::clear_from_date():strings::history::window::clear_through_date());clear->setToolTip(clear->accessibleName());clear->setEnabled(false);clear->hide();line->addWidget(clear);field->addLayout(line);
   auto dateValue=[key](QDate d){return QDateTime(d,key=="to"?QTime(23,59,59,999):QTime(0,0)).toUTC().toString(Qt::ISODateWithMs);};connect(clear,&QToolButton::clicked,raw,&QLineEdit::clear);connect(date,&QDateEdit::dateChanged,this,[raw,date,dateValue](QDate d){raw->setText(d==date->minimumDate()?QString{}:dateValue(d));});
   connect(raw,&QLineEdit::textChanged,this,[date,clear](const QString& value){const QSignalBlocker block(date);const auto parsed=value.contains('T')?QDateTime::fromString(value,Qt::ISODateWithMs).toLocalTime().date():QDate::fromString(value,Qt::ISODate);date->setDate(parsed.isValid()?parsed:date->minimumDate());clear->setEnabled(!value.isEmpty());clear->setVisible(!value.isEmpty());});
  }else if(key=="mime"){raw->setParent(cell);raw->show();raw->setPlaceholderText(strings::history::window::any_type_e_g_image());label->setBuddy(raw);raw->setFixedHeight(qMax(Ui::scaled(32),raw->fontMetrics().height()+space(Space::s)));field->addWidget(raw);}
  else{
   auto* combo=Ui::choiceBox(cell);combo->setObjectName("historyChoice"+key);combo->setAccessibleName(labels[i]);combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);combo->setMinimumContentsLength(10);combo->addItem(strings::history::window::any(),QString{});label->setBuddy(combo);combo->setFixedHeight(qMax(Ui::scaled(32),combo->fontMetrics().height()+space(Space::s)));field->addWidget(combo);
   QList<std::pair<QString,QString>> choices;
   if(key=="uploadStatus")choices={{"uploaded",strings::history::window::choice_uploaded()},{"local_only",strings::history::window::local_only()},{"pending",strings::history::window::waiting_to_upload()},{"uploading",strings::history::window::uploading_2()},{"failed",strings::history::window::failed_2()},{"unknown",strings::history::window::status_unknown()},{"cancelled",strings::history::window::cancelled()},{"not_requested",strings::history::window::not_requested()},{"skipped",strings::history::window::skipped()},{"conflict",strings::history::window::conflict()}};
   else if(key=="localStatus")choices={{"saved",strings::history::window::saved()},{"disabled",strings::history::window::not_requested()},{"pending",strings::history::window::waiting_to_save()},{"failed",strings::history::window::save_failed()}};
   else if(key=="remoteStatus")choices={{"not_requested",strings::history::window::deletion_not_requested()},{"present",strings::history::window::available()},{"pending",strings::history::window::waiting_deletion()},{"deleting",strings::history::window::choice_deleting()},{"removed",strings::history::window::choice_deleted()},{"already_missing",strings::history::window::already_missing()},{"failed",strings::history::window::choice_deletion_failed()},{"unknown",strings::history::window::status_unknown()},{"changed",strings::history::window::remote_file_changed()},{"superseded",strings::history::window::replaced_by_newer_upload()},{"hidden_version_retained",strings::history::window::hidden_old_version_stored()},{"version_retained",strings::history::window::old_version_stored()},{"unsupported_safe_removal",strings::history::window::safe_delete_unavailable()}};
   for(const auto& [value,name]:std::as_const(choices))combo->addItem(name,value);
   if(key=="remoteStatus"){showCancelled_=new QCheckBox(strings::history::window::include_cancelled(),technical);showCancelled_->setObjectName("historyShowCancelled");showCancelled_->setCheckable(true);showCancelled_->setAccessibleName(strings::history::window::include_cancelled());techBox->addWidget(showCancelled_);connect(showCancelled_,&QCheckBox::toggled,this,[this](bool show){if(model_){model_->setShowCancelled(show);updateFilterSummary();emit viewStateChanged();}});}
   if(key=="profileId"){
    auto refresh=[this,combo,raw]{const QSignalBlocker block(combo);const auto value=raw->text();combo->clear();combo->addItem(strings::history::window::any_destination(),QString{});for(const auto& v:session_.document()["profiles"].toArray()){const auto profile=v.toObject();combo->addItem(profile["label"].toString(),profile["id"].toString());}int index=combo->findData(value);if(index<0){combo->addItem(strings::history::window::unavailable_destination(),value);index=combo->count()-1;}combo->setCurrentIndex(index);};refresh();connect(&session_,&UiSession::accepted,this,refresh);

   }
   connect(combo,&QComboBox::currentIndexChanged,this,[combo,raw]{raw->setText(combo->currentData().toString());});connect(raw,&QLineEdit::textChanged,this,[combo,key](const QString& value){const QSignalBlocker block(combo);int index=combo->findData(value);if(index<0&&key=="remoteStatus"&&QStringList{"available","deleted","needs_attention"}.contains(value)){combo->setCurrentIndex(0);return;}if(index<0){combo->addItem(key=="profileId"?strings::history::window::unavailable_destination():strings::history::window::other_recorded_state(),value);index=combo->count()-1;}combo->setCurrentIndex(index);});
  }
  if(key=="remoteStatus"){
   filterCells.append(cell);filterWidgets["exactRemoteStatus"]=cell;label->setText(strings::history::window::exact_remote_state());auto* ordinary=new QWidget(advanced);auto* group=new QVBoxLayout(ordinary);ordinary->setMinimumWidth(Ui::scaled(160));group->setContentsMargins(0,0,0,0);group->setSpacing(space(Space::xs));auto* caption=new QLabel(strings::history::window::remote_file_state(),ordinary);Ui::role(caption,"caption");caption->setFixedHeight(qMax(Ui::scaled(20),caption->fontMetrics().height()));group->addWidget(caption);auto* choice=Ui::choiceBox(ordinary);choice->setObjectName("historyRemoteState");choice->setPlaceholderText(strings::history::window::exact_remote_state());choice->setAccessibleName(caption->text());caption->setBuddy(choice);choice->setFixedHeight(qMax(Ui::scaled(32),choice->fontMetrics().height()+space(Space::s)));for(const auto& [value,name]:QList<std::pair<QString,QString>>{{"",strings::history::window::any()},{"available",strings::history::window::available()},{"deleted",strings::history::window::choice_deleted()},{"needs_attention",strings::history::window::needs_attention()}})choice->addItem(name,value);choice->setCurrentIndex(0);group->addWidget(choice);filterCells.append(ordinary);filterWidgets[key]=ordinary;ordinary->setProperty("filterKey",key);cell->setProperty("filterKey","exactRemoteStatus");connect(raw,&QLineEdit::textChanged,this,[this,cell,ordinary](const QString& value){const bool aggregate=QStringList{"available","deleted","needs_attention"}.contains(value);cell->setProperty("filterActive",!value.isEmpty()&&!aggregate);ordinary->setProperty("filterActive",aggregate);cell->setProperty("filterRevealed",false);ordinary->setProperty("filterRevealed",false);if(fitFilters_)fitFilters_();});
   connect(choice,&QComboBox::currentIndexChanged,this,[choice,raw]{raw->setText(choice->currentData().toString());});connect(raw,&QLineEdit::textChanged,this,[choice](const QString& value){const QSignalBlocker block(choice);choice->setCurrentIndex(choice->findData(value));});
  }else{filterCells.append(cell);filterWidgets[key]=cell;cell->setProperty("filterKey",key);connect(raw,&QLineEdit::textChanged,this,[this,cell](const QString& value){cell->setProperty("filterActive",!value.isEmpty());cell->setProperty("filterRevealed",false);if(fitFilters_)fitFilters_();});}
 }
 advancedBox->addLayout(filters);
 auto* techToggle=new QToolButton(advanced);techToggle->setObjectName("historyTechnicalFiltersExpanded");techToggle->setText(strings::history::window::technical_filters());Ui::disclosure(techToggle);techToggle->setProperty("uiFlush",true);techToggle->hide();advancedBox->addWidget(technical);connect(techToggle,&QToolButton::toggled,technical,&QWidget::setVisible);
 auto* filterScroll=new QScrollArea(this);filterScroll->setObjectName("historyFiltersScroll");filterScroll->setWidgetResizable(true);filterScroll->setFrameShape(QFrame::NoFrame);filterScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);filterScroll->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);filterScroll->setWidget(advanced);Ui::transparentView(filterScroll);filterScroll->hide();auto* addFilter=Ui::toolButton(strings::history::window::filter_3(),{},"quiet",advanced);addFilter->setObjectName("historyAddFilter");addFilter->setAccessibleName(strings::history::window::add_a_history_filter());auto* filterMenu=new QMenu(addFilter);filterMenu->setObjectName("historyAddFilterMenu");addFilter->setMenu(filterMenu);addFilter->setPopupMode(QToolButton::InstantPopup);
 filterMenu->setToolTipsVisible(true);advancedToggle->setMenu(filterMenu);
 for(const auto& key:QStringList{"from","to","profileId","uploadStatus","localStatus","remoteStatus","mime","exactRemoteStatus"}){auto* cell=filterWidgets[key];auto* label=cell->findChild<QLabel*>();auto* action=filterMenu->addAction(label->text());action->setObjectName("historyAddFilter"+key);connect(action,&QAction::triggered,this,[this,cell,key]{
  // From the header the filter's own editor opens under Filter; with every filter shown it is revealed in the panel.
  if(!allFilters_->isChecked()&&editFilter_){editFilter_(key,filtersToggle_);return;}
  cell->setProperty("filterRevealed",true);if(fitFilters_)fitFilters_();auto* control=cell->findChild<QComboBox*>();if(control)control->setFocus(Qt::OtherFocusReason);else if(auto* date=cell->findChild<QDateEdit*>())date->setFocus(Qt::OtherFocusReason);else if(auto* line=cell->findChild<QLineEdit*>())line->setFocus(Qt::OtherFocusReason);});connect(filterMenu,&QMenu::aboutToShow,action,[this,cell,action,key]{const bool locked=key=="uploadStatus"&&categories_->currentRow()==5;action->setEnabled(!locked&&!cell->property("filterActive").toBool()&&!cell->property("filterRevealed").toBool());action->setToolTip(locked?strings::history::window::locked_to_failed_failed_uploads():QString{});});}
 filterMenu->addSeparator();auto* canceledFilter=filterMenu->addAction(strings::history::window::include_cancelled());canceledFilter->setObjectName("historyAddFilterCancelled");canceledFilter->setCheckable(true);connect(canceledFilter,&QAction::toggled,showCancelled_,&QCheckBox::setChecked);connect(showCancelled_,&QCheckBox::toggled,canceledFilter,&QAction::setChecked);connect(showCancelled_,&QCheckBox::toggled,this,[this,technical](bool show){technical->setVisible(show);if(fitFilters_)fitFilters_();});
 // Every filter at once, technical ones included: the panel under the header.
 filterMenu->addSeparator();allFilters_=filterMenu->addAction(strings::history::window::all_filters());allFilters_->setObjectName("historyAllFilters");allFilters_->setCheckable(true);
 fitFilters_=[this,advanced,filterScroll,filters,filterCells,addFilter]{const int available=filterScroll->viewport()->width()-2*space(Space::l);int minimum=Ui::scaled(160);while(auto* item=filters->takeAt(0))delete item;QList<QWidget*> shown;for(auto* cell:filterCells){if(cell->property("filterEditing").toBool())continue;const bool visible=cell->property("filterActive").toBool()||cell->property("filterRevealed").toBool();cell->setVisible(visible);if(visible){shown.append(cell);minimum=qMax(minimum,cell->minimumSizeHint().width());}}const int columns=qBound(1,(available+space(Space::s))/(minimum+space(Space::s)),4);for(int i=0;i<4;++i){filters->setColumnMinimumWidth(i,i<qMin(columns,int(shown.size()))?minimum:0);filters->setColumnStretch(i,i<qMin(columns,int(shown.size()))?1:0);}for(int i=0;i<shown.size();++i)filters->addWidget(shown[i],i/columns,i%columns);filters->addWidget(addFilter,shown.size()/columns,shown.size()%columns,Qt::AlignLeft|Qt::AlignBottom);advanced->layout()->activate();const int column=split_?split_->height():height();int reserve=0;if(model_&&model_->rowCount()){for(int row=0;row<qMin(2,model_->rowCount());++row)reserve+=table_->sizeHintForRow(row)+2*table_->spacing();}else reserve+=2*rowContentHeight()+dayHeadingHeight();filterScroll->setFixedHeight(qMin(advanced->sizeHint().height(),qMax(1,qMin(column*2/5,column-reserve))));};fitFilters_();auto fitFilters=fitFilters_;connect(allFilters_,&QAction::toggled,this,[filterScroll,fitFilters]{QTimer::singleShot(0,filterScroll,fitFilters);});connect(techToggle,&QToolButton::toggled,this,[filterScroll,fitFilters]{QTimer::singleShot(0,filterScroll,fitFilters);});connect(allFilters_,&QAction::toggled,filterScroll,&QWidget::setVisible);
 editFilter_=[this,filterWidgets,advanced](const QString& key,QWidget* anchor){
  auto* cell=filterWidgets.value(key);if(!cell||cell->property("filterEditing").toBool())return;
  auto* editor=new HistoryFilterEditor(this);editor->setObjectName("historyFilterEditor");auto* box=new QVBoxLayout(editor);box->setContentsMargins(space(Space::l),space(Space::m),space(Space::l),space(Space::l));
  cell->setProperty("filterEditing",true);box->addWidget(cell);cell->show();editor->setMinimumWidth(qMax(Ui::scaled(260),cell->minimumSizeHint().width()+2*space(Space::l)));Ui::styleWindow(*editor);
  editor->closed=[this,cell,advanced]{cell->hide();cell->setParent(advanced);cell->setProperty("filterEditing",false);cell->setProperty("filterRevealed",false);if(fitFilters_)fitFilters_();applyFilters();};
  for(auto* child:children())if(auto* open=dynamic_cast<HistoryFilterEditor*>(child);open&&open!=editor)open->close();
  editor->adjustSize();auto origin=anchor->mapTo(this,QPoint(0,anchor->height()+space(Space::xs)));origin.setX(qBound(0,origin.x(),qMax(0,width()-editor->width()-space(Space::l))));
  editor->move(origin);editor->show();editor->raise();
  if(auto* control=cell->findChild<QComboBox*>())control->setFocus(Qt::PopupFocusReason);else if(auto* date=cell->findChild<QDateEdit*>())date->setFocus(Qt::PopupFocusReason);else if(auto* line=cell->findChild<QLineEdit*>())line->setFocus(Qt::PopupFocusReason);
 };

 activeBanner_=new QWidget(this);activeBanner_->setObjectName("historyActiveBanner");auto* activeLayout=new QGridLayout(activeBanner_);activeLayout->setContentsMargins(space(Space::xxl),space(Space::s),space(Space::l),space(Space::s));activeLayout->setSpacing(space(Space::m));activeLabel_=new Ui::ElidedLabel(this);activeLabel_->setTextFormat(Qt::PlainText);activeLabel_->setWordWrap(false);activeLabel_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);activeLabel_->setObjectName("historyActiveSummary");activeLayout->addWidget(activeLabel_,0,0);activeLayout->setColumnStretch(0,1);progress_=new QProgressBar(this);progress_->setAccessibleName(strings::history::window::active_upload_progress());progress_->setTextVisible(false);progress_->setFixedHeight(Ui::scaled(4));progress_->setMaximumWidth(180);activeLayout->addWidget(progress_,0,1);auto* moreActive=new QPushButton(this);moreActive->setObjectName("historyMoreActive");Ui::role(moreActive,"textAction");activeLayout->addWidget(moreActive,0,2);connect(moreActive,&QPushButton::clicked,this,[this]{clearFilters(true);findChild<QLineEdit*>("historyFilteruploadStatus")->setText("uploading");applyFilters();table_->scrollToTop();(filmMode_?static_cast<QListView*>(strip_):table_)->setFocus();});auto* activeCancel=new QPushButton(strings::history::window::cancel_upload(),this);activeCancel->setObjectName("cancelBannerOperation");activeCancel->setAccessibleName(strings::history::window::cancel_active_capture_upload());activeLayout->addWidget(activeCancel,0,3);auto* cancelAll=new QPushButton(this);cancelAll->setObjectName("cancelAllBannerOperations");activeLayout->addWidget(cancelAll,0,4);connect(cancelAll,&QPushButton::clicked,this,&HistoryWindow::prepareCancelAll);connect(activeCancel,&QPushButton::clicked,this,[this]{if(activeId_.isEmpty())return;session_.request("operation.cancel",{{"id",activeId_}},this,[g=QPointer<HistoryWindow>(this)](Error e,QJsonObject){if(g){g->notify(e,strings::history::window::cancellation_requested());g->refresh();}});});layout->addWidget(activeBanner_);activeBanner_->hide();layout->addWidget(filterChips_);
 previewRequestTimer_=new QTimer(this);previewRequestTimer_->setSingleShot(true);previewRequestTimer_->setInterval(400);connect(previewRequestTimer_,&QTimer::timeout,this,&HistoryWindow::requestPreview);
 searchTimer_=new QTimer(this);searchTimer_->setSingleShot(true);searchTimer_->setInterval(250);connect(searchTimer_,&QTimer::timeout,this,&HistoryWindow::applyFilters);connect(search,&QLineEdit::textChanged,this,[this]{searchTimer_->start();});search->installEventFilter(this);connect(search,&QLineEdit::returnPressed,this,&HistoryWindow::applyFilters);for(const auto& key:keys)connect(findChild<QLineEdit*>("historyFilter"+key),&QLineEdit::textChanged,this,[this]{searchTimer_->start();});
 connect(categories_,&QListWidget::currentRowChanged,this,[this]{if(restoringCategory_)return;auto* state=findChild<QLineEdit*>("historyFilteruploadStatus");if(categories_->currentRow()==5)state->setText("failed");else if(filterValue(this,"uploadStatus")=="failed")state->clear();applyFilters();});
 heading_=heading;connect(categories_,&QListWidget::currentRowChanged,this,&HistoryWindow::updateHeading);
 static const bool accessibilityInstalled=[] {QAccessible::installFactory(historyAccessibility);return true;}();Q_UNUSED(accessibilityInstalled);
 model_=new HistoryModel(session,this);table_=new HistoryList(this);table_->setObjectName("historyList");table_->setAccessibleName(strings::history::window::history_items_upload_activity());table_->setAccessibleDescription(strings::history::window::press_enter_details_menu_actions_2());table_->setModel(model_);table_->setFrameShape(QFrame::NoFrame);Ui::transparentView(table_);table_->setMouseTracking(true);table_->setSelectionMode(QAbstractItemView::ExtendedSelection);table_->setResizeMode(QListView::Adjust);table_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);table_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);table_->setSpacing(0);table_->setContextMenuPolicy(Qt::CustomContextMenu);auto* delegate=new HistoryDelegate(table_);table_->setItemDelegate(delegate);static_cast<HistoryList*>(table_)->columns=[delegate]{return delegate->galleryColumns();};static_cast<HistoryList*>(table_)->dragOut=[this](const QModelIndex& pressed){dragOut(pressed);};static_cast<HistoryList*>(table_)->actionPressed=[delegate]{return delegate->actionPressed();};delegate->galleryRun=[list=static_cast<HistoryList*>(table_)](int row){return list->run(row);};delegate->covered=[list=static_cast<HistoryList*>(table_)]{return list->coveredHeight();};delegate->details=[this](const QModelIndex& i){table_->selectionModel()->setCurrentIndex(i,QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);openSelectedDetails();};delegate->primary=[this](const QModelIndex& i){primaryAction(i);};if(auto* accessible=dynamic_cast<AccessibleHistoryList*>(QAccessible::queryAccessibleInterface(table_)))accessible->primaryAction=delegate->primary;delegate->menu=[this](const QModelIndex& i,const QPoint& p){showRowMenu(i,p,true);};delegate->inspectorBeside=[this]{return !compact_&&inspectorScroll_&&!inspectorScroll_->isHidden();};delegate->compactList=[this]{return compact_;};auto* openDetails=new QAction(this);openDetails->setShortcuts({QKeySequence(Qt::Key_Return),QKeySequence(Qt::Key_Enter)});openDetails->setShortcutContext(Qt::WidgetShortcut);table_->addAction(openDetails);connect(openDetails,&QAction::triggered,this,[this]{if(!table_->selectionModel()->selectedRows().isEmpty())openSelectedDetails();});connect(table_,&QListView::clicked,this,[this]{if(grid_->isChecked()&&QApplication::keyboardModifiers()==Qt::NoModifier&&table_->selectionModel()->selectedRows().size()==1)openSelectedDetails();});connect(table_,&QListView::doubleClicked,this,[this]{if(!table_->selectionModel()->selectedRows().isEmpty())openSelectedDetails();});connect(table_,&QWidget::customContextMenuRequested,this,[this](const QPoint& p){const auto i=table_->indexAt(p);if(i.isValid())showRowMenu(i,table_->viewport()->mapToGlobal(p));});auto* rowMenu=new QAction(this);rowMenu->setShortcuts({QKeySequence(Qt::Key_Menu),QKeySequence(Qt::SHIFT|Qt::Key_F10)});rowMenu->setShortcutContext(Qt::WidgetShortcut);table_->addAction(rowMenu);connect(rowMenu,&QAction::triggered,this,[this]{const auto i=table_->currentIndex();if(i.isValid())showRowMenu(i,table_->viewport()->mapToGlobal(table_->visualRect(i).center()));});
 // Empty history and no matching items say different things (applyFilters).
 emptyState_=new QWidget(this);emptyState_->setObjectName("historyEmptyState");{auto* box=new QVBoxLayout(emptyState_);box->setContentsMargins(space(Space::xl),space(Space::xl),space(Space::xl),space(Space::xl));box->setSpacing(space(Space::s));box->addStretch(2);
  empty_=new QLabel(strings::history::window::no_items_yet(),emptyState_);empty_->setObjectName("historyEmpty");empty_->setTextFormat(Qt::PlainText);empty_->setWordWrap(true);empty_->setAlignment(Qt::AlignCenter);Ui::role(empty_,"sectionTitle");box->addWidget(empty_);
  emptyBody_=new QLabel(emptyState_);emptyBody_->setObjectName("historyEmptyHint");emptyBody_->setTextFormat(Qt::PlainText);emptyBody_->setWordWrap(true);emptyBody_->setAlignment(Qt::AlignCenter);Ui::role(emptyBody_,"muted");box->addWidget(emptyBody_);
  resetView_=new QPushButton(strings::history::window::clear_search_filters(),emptyState_);resetView_->setObjectName("historyResetView");resetView_->hide();retryLoading_=new QPushButton(strings::history::window::retry_loading(),emptyState_);retryLoading_->setObjectName("historyRetryLoading");Ui::role(retryLoading_,"primary");retryLoading_->setAccessibleName(strings::history::window::retry_loading_name());retryLoading_->hide();auto* loadActions=new QWidget(emptyState_);loadActions->setObjectName("historyLoadActions");auto* loadButtons=new QHBoxLayout(loadActions);loadButtons->setContentsMargins(0,0,0,0);loadButtons->setSpacing(space(Space::s));loadButtons->addWidget(retryLoading_);auto* diagnostics=new QPushButton(strings::history::window::save_diagnostics(),loadActions);diagnostics->setObjectName("historyLoadDiagnostics");loadButtons->addWidget(diagnostics);loadActions->hide();box->addWidget(loadActions,0,Qt::AlignHCenter);connect(diagnostics,&QPushButton::clicked,this,[this,diagnostics]{diagnostics->setEnabled(false);session_.request("ui.diagnostics",{{"action","openPackage"}},this,[g=QPointer<HistoryWindow>(this),diagnostics](Error e,QJsonObject){if(!g)return;diagnostics->setEnabled(true);if(e)g->notify(e);});});connect(retryLoading_,&QPushButton::clicked,this,&HistoryWindow::refresh);box->addSpacing(space(Space::xs));box->addWidget(resetView_,0,Qt::AlignHCenter);connect(resetView_,&QPushButton::clicked,this,[this]{clearFilters(true);});box->addStretch(3);}
 // Align row content and gallery cards with the heading; selection keeps its inner padding.
 auto* listPane=new QWidget(this);auto* listBox=new QVBoxLayout(listPane);listBox->setContentsMargins(space(Space::xxl)-2*space(Space::s),0,space(Space::s),0);listBox->setSpacing(0);columns_=new QWidget(listPane);columns_->setObjectName("historyColumns");columns_->hide();filterScroll->installEventFilter(this);listBox->addWidget(table_,1);
 // Several selected rows: what they can do together.
 selectionBar_=new QWidget(listPane);selectionBar_->setObjectName("historySelectionBar");selectionBar_->setAccessibleName(strings::history::window::selection_actions());{auto* bar=new QHBoxLayout(selectionBar_);bar->setContentsMargins(space(Space::xs),0,0,0);bar->setSpacing(space(Space::s));
  selectionCount_=new QLabel(selectionBar_);selectionCount_->setObjectName("historySelectionCount");selectionCount_->setTextFormat(Qt::PlainText);Ui::role(selectionCount_,"title");bar->addWidget(selectionCount_);selectionNote_=new Ui::ElidedLabel(selectionBar_);selectionNote_->setObjectName("historySelectionNote");static_cast<Ui::ElidedLabel*>(selectionNote_)->setElideMode(Qt::ElideRight);Ui::role(selectionNote_,"bodySecondary");// The note takes the room up to the buttons; no stretch competes with it, so it elides only when out of room.
bar->addWidget(selectionNote_,1);
  auto* details=new QAction(strings::history::window::show_details(),this);details->setObjectName("historyShowDetails");details->setToolTip(strings::history::window::show_selected_item_details_enter());connect(details,&QAction::triggered,this,[this]{openSelectedDetails();});
  copyLinks_=new QPushButton(strings::history::window::copy_links(),selectionBar_);copyLinks_->setObjectName("historyCopyLinks");copyLinks_->setToolTip(strings::history::window::copy_available_links_from_selection());bar->addWidget(copyLinks_);selectionLinkHint_=new QLabel(selectionBar_);selectionLinkHint_->setObjectName("historySelectionLinkHint");selectionLinkHint_->setWordWrap(true);Ui::role(selectionLinkHint_,"meta");selectionLinkHint_->hide();bar->addWidget(selectionLinkHint_);connect(copyLinks_,&QPushButton::clicked,this,[this]{copySelectedLinks();});
  // #2179: Share as one page (Add to page draft while a draft exists), folding after Delete and before Copy links.
  sharePage_=new QPushButton(strings::history::window::make_an_album(),selectionBar_);sharePage_->setObjectName("historySharePage");bar->addWidget(sharePage_);connect(sharePage_,&QPushButton::clicked,this,[this]{sharePage();});
  deleteSelected_=new QPushButton(strings::history::window::delete_from_destination(),selectionBar_);deleteSelected_->setObjectName("historyDeleteSelected");Ui::role(deleteSelected_,"danger");bar->addWidget(deleteSelected_);connect(deleteSelected_,&QPushButton::clicked,this,[this]{const auto ids=deletableIds();prepareDelete(ids,int(selectedFiles().size())-int(ids.size()));});
  auto* more=Ui::toolButton({}, {},"quiet",selectionBar_);more->setObjectName("historySelectionMore");more->setIcon(Ui::chromeIcon("more"));more->setAccessibleName(strings::history::window::more_selection_actions());more->setToolTip(more->accessibleName());bar->addWidget(more);auto* menu=new QMenu(more);more->setMenu(menu);more->setPopupMode(QToolButton::InstantPopup);
  auto* copyMarkdown=menu->addAction(strings::history::window::copy_as_markdown());copyMarkdown->setObjectName("historySelectionCopyMarkdown");connect(copyMarkdown,&QAction::triggered,this,[this]{copySelectedLinks("markdown");});
  auto* copyDetails=menu->addAction(strings::history::window::copy_details());copyDetails->setObjectName("historyCopySelectionDetails");connect(copyDetails,&QAction::triggered,this,[this]{QJsonArray details;for(const auto& row:table_->selectionModel()->selectedRows())details.append(model_->record(row.row()));QApplication::clipboard()->setText(QString::fromUtf8(QJsonDocument(details).toJson(QJsonDocument::Indented)));Ui::feedback(status_,strings::history::window::selected_item_details_copied());});
  auto* clearSelection=menu->addAction(strings::history::window::clear_selection());clearSelection->setObjectName("historyClearSelection");connect(clearSelection,&QAction::triggered,this,[this]{table_->clearSelection();(filmMode_?static_cast<QListView*>(strip_):table_)->setFocus();});
  // Folded here when the header is too narrow for the bar's own buttons.
  auto* foldedDelete=new QAction(strings::history::window::delete_from_destination(),menu);foldedDelete->setObjectName("historySelectionMenuDelete");connect(foldedDelete,&QAction::triggered,deleteSelected_,&QPushButton::click);auto* foldedCopy=new QAction(menu);foldedCopy->setObjectName("historySelectionMenuCopyLinks");connect(foldedCopy,&QAction::triggered,copyLinks_,&QPushButton::click);auto* foldedShare=new QAction(menu);foldedShare->setObjectName("historySelectionMenuSharePage");connect(foldedShare,&QAction::triggered,sharePage_,&QPushButton::click);menu->insertAction(copyMarkdown,foldedCopy);menu->insertAction(copyDetails,foldedShare);menu->insertAction(copyDetails,foldedDelete);menu->setToolTipsVisible(true);
  selectionClear_=Ui::toolButton(strings::history::window::clear_selection(),{},"quiet",selectionBar_);selectionClear_->setObjectName("historySelectionClear");selectionClear_->setToolTip(strings::history::window::clear_selection_esc());bar->addWidget(selectionClear_);connect(selectionClear_,&QToolButton::clicked,this,[this]{table_->clearSelection();(filmMode_?static_cast<QListView*>(strip_):table_)->setFocus();});}

 selectionBar_->hide();
 list_=new QStackedWidget(this);list_->addWidget(listPane);list_->addWidget(emptyState_);
 split_=new QSplitter(Qt::Horizontal,this);split_->setObjectName("historySplitter");split_->setChildrenCollapsible(false);auto* listColumn=new QWidget(split_);listColumn->setObjectName("historyListColumn");auto* listColumnBox=new QVBoxLayout(listColumn);listColumnBox->setContentsMargins(0,0,0,0);listColumnBox->setSpacing(0);listColumnBox->addWidget(filterScroll);listColumnBox->addWidget(columns_);listColumnBox->addWidget(list_,1);split_->addWidget(listColumn);inspectorScroll_=new QScrollArea(this);inspectorScroll_->setObjectName("historyInspectorScroll");inspectorScroll_->setFocusPolicy(Qt::NoFocus);inspectorScroll_->setWidgetResizable(true);inspectorScroll_->setFrameShape(QFrame::NoFrame);inspectorScroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);auto* inspector=new Ui::Surface("surface",{},this);inspector->setObjectName("historyInspector");auto* inspectorBox=new QVBoxLayout(inspector);inspectorBox->setContentsMargins(0,0,0,0);singleInspector_=new QWidget(inspector);singleInspector_->setObjectName("historySingleInspector");auto* inspect=new QVBoxLayout(singleInspector_);inspect->setAlignment(Qt::AlignTop);inspect->setContentsMargins(space(Space::l),space(Space::l),space(Space::l),space(Space::l));inspect->setSpacing(space(Space::s));inspectorBox->addWidget(singleInspector_,1);selectionInspector_=new QWidget(inspector);selectionInspector_->setObjectName("historySelectionInspector");auto* selectionBox=new QVBoxLayout(selectionInspector_);selectionBox->setContentsMargins(space(Space::l),space(Space::l),space(Space::l),space(Space::l));selectionBox->setSpacing(space(Space::l));auto* selectionTitle=new QLabel(strings::history::window::selected_items(),selectionInspector_);selectionTitle->setObjectName("historySelectionTitle");Ui::role(selectionTitle,"sectionTitle");auto* selectionHeading=new QHBoxLayout;selectionHeading->addWidget(selectionTitle,1);selectionHeading->addWidget(findChild<QToolButton*>("historySelectionMore"));selectionDetailsClose_=Ui::toolButton({},{},"quiet",selectionInspector_);selectionDetailsClose_->setObjectName("historySelectionDetailsClose");selectionDetailsClose_->setIcon(Ui::chromeIcon("close"));selectionDetailsClose_->setAccessibleName(strings::history::window::close_details());selectionDetailsClose_->setToolTip(strings::history::window::close_details_esc());selectionDetailsClose_->setFixedSize(Ui::scaled(Ui::Metric::iconTarget),Ui::scaled(Ui::Metric::iconTarget));selectionHeading->addWidget(selectionDetailsClose_,0,Qt::AlignTop);connect(selectionDetailsClose_,&QToolButton::clicked,this,[this]{closeDetails();});selectionBox->addLayout(selectionHeading);selectionSummary_=new HistorySummary(selectionInspector_);selectionSummary_->setObjectName("historySelectionSummary");selectionSummary_->setAccessibleName(strings::history::window::selection_count_total_size_destinations());selectionBox->addWidget(selectionSummary_);selectionBox->addWidget(selectionBar_);selectionBox->addStretch();inspectorBox->addWidget(selectionInspector_,1);selectionInspector_->hide();
 stage_=new HistoryStage(listColumn);stage_->setObjectName("historyStage");stage_->installEventFilter(this);
 listColumnBox->insertWidget(0,stage_,1);
 connect(stage_,&QPushButton::clicked,this,[this]{expandPreview();});
 strip_=new HistoryStrip(listColumn);strip_->setObjectName("historyFilmstrip");
 strip_->setModel(model_);strip_->setSelectionModel(table_->selectionModel());
 strip_->dragOut=[this](const QModelIndex& index){dragOut(index);};
 strip_->enlarge=[this]{expandPreview();};
 listColumnBox->addWidget(strip_);
 quickRow_=new Ui::Surface("surface",Qt::BottomEdge,listColumn);
 auto* quickLayout=new QHBoxLayout(quickRow_);
 quickLayout->setContentsMargins(space(Space::l),space(Space::xs),space(Space::s),space(Space::xs));
 quickTitle_=new Ui::ElidedLabel(quickRow_);
 quickTitle_->setTextFormat(Qt::PlainText);
 quickTitle_->setElideMode(Qt::ElideMiddle);
 quickLayout->addWidget(quickTitle_,1);
 quickAction_=new QPushButton(quickRow_);
 quickAction_->setObjectName("historyQuickAction");
 Ui::role(quickAction_,"primary");
 quickLayout->addWidget(quickAction_);
 auto* quickDetails=new QPushButton(strings::history::window::details(),quickRow_);
 quickDetails->setObjectName("historyQuickDetails");
 quickLayout->addWidget(quickDetails);
 connect(quickDetails,&QPushButton::clicked,this,[this]{openSelectedDetails();});
 connect(quickAction_,&QPushButton::clicked,this,[this]{
  auto* target=retry_->isHidden()?copy_:retry_;
  if(!target->isHidden()&&!currentDetail_.isEmpty())target->click();
 });
 quickRow_->hide();
 listColumnBox->insertWidget(1,quickRow_);
 connect(strip_,&QListView::activated,this,[this](const QModelIndex&){if(!expandPreview())openSelectedDetails();});
 connect(strip_,&QListView::customContextMenuRequested,this,[this](const QPoint& pos){
  const auto index=strip_->indexAt(pos);
  if(index.isValid())showRowMenu(index,strip_->viewport()->mapToGlobal(pos));
 });
 connect(model_,&HistoryModel::busyChanged,strip_,&QWidget::setDisabled);
 connect(table_->selectionModel(),&QItemSelectionModel::currentChanged,strip_,[this](const QModelIndex& i){
  if(filmMode_&&i.isValid())strip_->scrollTo(i);
 });
 preview_=new HistoryPreview(this);static_cast<HistoryPreview*>(preview_)->activate=[this]{expandPreview();};preview_->setToolTip(strings::history::window::expand_preview_enter_space());preview_->setAccessibleDescription(strings::history::window::press_enter_space_to_expand());preview_->setText(strings::history::window::select_a_capture_to_preview());preview_->setObjectName("historyPreview");Ui::role(preview_,"well");preview_->setAccessibleName(strings::history::window::expand_preview());preview_->setAlignment(Qt::AlignCenter);preview_->setWordWrap(true);preview_->setMinimumHeight(180);preview_->setMaximumHeight(260);preview_->setMargin(8);preview_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);inspect->addWidget(preview_);
 expandPreview_=new QPushButton(preview_);expandPreview_->setObjectName("expandHistoryPreview");expandPreview_->setAccessibleName(strings::history::window::expand_preview());expandPreview_->setToolTip(strings::history::window::expand_preview());expandPreview_->setIcon(Ui::icon("zoom-fit"));expandPreview_->setIconSize(QSize(Ui::scaled(20),Ui::scaled(20)));expandPreview_->setFocusPolicy(Qt::NoFocus);Ui::role(expandPreview_,"quiet");expandPreview_->hide();static_cast<HistoryPreview*>(preview_)->expandButton=expandPreview_;connect(expandPreview_,&QPushButton::clicked,this,[this]{preview_->setFocus();expandPreview();});
 previewStatus_=new QLabel(inspector);previewStatus_->setObjectName("historyPreviewStatus");previewStatus_->setTextFormat(Qt::PlainText);previewStatus_->setWordWrap(true);Ui::role(previewStatus_,"meta");previewStatus_->hide();inspect->addWidget(previewStatus_);retryPreview_=new QPushButton(strings::history::window::retry_preview(),inspector);retryPreview_->setObjectName("retryHistoryPreview");retryPreview_->hide();inspect->addWidget(retryPreview_,0,Qt::AlignLeft);connect(retryPreview_,&QPushButton::clicked,this,[this]{const auto id=currentDetail_.value("id").toString();previewRetry_=true;previewRefused_.remove(id);previewErrors_.remove(id);pendingPreviewPath_.clear();requestPreview();});
 title_=new HistoryTitle(this);title_->setObjectName("historyTitle");Ui::role(title_,Theme::silver()?"title":"sectionTitle");auto* inspectorHeader=new QHBoxLayout;inspectorHeader->addWidget(title_,1);detailsClose_=Ui::toolButton({}, {},"quiet",inspector);detailsClose_->setObjectName("historyDetailsClose");detailsClose_->setIcon(Ui::chromeIcon("close"));detailsClose_->setAccessibleName(strings::history::window::close_details());detailsClose_->setToolTip(strings::history::window::close_details_esc());detailsClose_->setFixedSize(Ui::scaled(Ui::Metric::iconTarget),Ui::scaled(Ui::Metric::iconTarget));detailsClose_->hide();inspectorHeader->addWidget(detailsClose_,0,Qt::AlignTop);connect(detailsClose_,&QToolButton::clicked,this,[this]{closeDetails();});inspect->insertLayout(0,inspectorHeader);outcome_=new HistoryOutcome(this);outcome_->setObjectName("historyOutcome");outcome_->setProperty("uiStatus",true);inspect->addWidget(outcome_);retry_=new QPushButton(strings::history::model::retry_upload(),this);retry_->setObjectName("retryOperation");Ui::role(retry_,Theme::silver()?"primary":"secondary");retry_->setFixedHeight(Ui::scaled(Ui::Metric::control));retry_->setMinimumWidth(0);retry_->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);inspect->addWidget(retry_);
 deletionStatus_=new QLabel(inspector);deletionStatus_->setObjectName("historyDeletionStatus");deletionStatus_->setTextFormat(Qt::PlainText);deletionStatus_->setWordWrap(true);inspect->addWidget(deletionStatus_);deletionStatus_->hide();
 deletionRetry_=new QPushButton(strings::history::model::retry_deletion(),inspector);deletionRetry_->setObjectName("retryHistoryDeletion");deletionCancel_=new QPushButton(strings::history::window::cancel_deletion(),inspector);deletionCancel_->setObjectName("cancelHistoryDeletion");
 // A deletion that can't finish here (#1763): Retry keeps its saved progress, or the file leaves History on purpose.
 deletionForget_=new QPushButton(strings::history::window::remove_from_history_only(),inspector);deletionForget_->setObjectName("forgetHistoryDeletion");Ui::role(deletionForget_,"secondary");
 // A deletion the destination's credentials stopped (#1753): unlock them here, or open the
 // destination when they were for one session only.
 deletionUnlock_=new QPushButton(strings::history::window::unlock_saved_credentials(),inspector);deletionUnlock_->setObjectName("unlockHistoryDeletionCredentials");deletionDestination_=new QPushButton(strings::history::window::open_destination_settings(),inspector);deletionDestination_->setObjectName("openHistoryDeletionDestination");
 Ui::role(deletionRetry_,"primary");auto* deletionButtons=new QHBoxLayout;deletionButtons->setSpacing(space(Space::s));for(auto* b:{deletionUnlock_,deletionDestination_,deletionRetry_,deletionCancel_,deletionForget_}){deletionButtons->addWidget(b);b->hide();}inspect->addLayout(deletionButtons);
 connect(deletionUnlock_,&QPushButton::clicked,this,[this]{const auto file=currentDetail_.value("id").toString();if(file.isEmpty())return;deletionUnlock_->setEnabled(false);Ui::feedback(deletionStatus_,strings::history::window::unlocking_saved_credentials());
  session_.request("history.unlockCredentials",{{"id",file}},this,[g=QPointer<HistoryWindow>(this),file](Error e,QJsonObject){if(!g)return;g->deletionUnlock_->setEnabled(true);if(g->currentDetail_.value("id")!=file)return;
   if(e){Ui::feedback(g->deletionStatus_,e.message,true);g->notify(e);return;}
   g->deletionUnlock_->hide();Ui::success(g->deletionStatus_,strings::history::window::credentials_loaded());});});
 connect(deletionDestination_,&QPushButton::clicked,this,[this]{emit destinationSettingsRequested(currentDetail_.value("receipt").toObject()["destination"].toObject()["profileId"].toString());});
 connect(deletionRetry_,&QPushButton::clicked,this,[this]{deletionAction("delete.retry");});connect(deletionCancel_,&QPushButton::clicked,this,[this]{deletionAction("delete.cancel");});connect(deletionForget_,&QPushButton::clicked,this,&HistoryWindow::forgetSelectedDeletion);

 items_=Ui::choiceBox(this);items_->setObjectName("historyItems");items_->setAccessibleName(strings::history::window::select_a_file_in_capture());items_->hide();inspect->addWidget(items_);connect(items_,&QComboBox::currentIndexChanged,this,[this]{if(restoringSelection_)return;selectedItemId_=items_->currentData().toString();loadSelectedItem();emit viewStateChanged();});
 auto* linkRule=Ui::rule(inspector);linkRule->setObjectName("historyLinkRule");inspect->addWidget(linkRule);
 auto* privacy=new QWidget(inspector);
 privacy->setObjectName("historyPrivacy");privacy->hide();
 auto* privacyRow=new QHBoxLayout(privacy);
 privacyRow->setContentsMargins(0,space(Space::xs),0,0);privacyRow->setSpacing(space(Space::s));
 auto* lock=new QLabel(privacy);const int glyphSize=Ui::scaled(Ui::Metric::icon);
 lock->setObjectName("historyPrivacyLock");
 const auto refreshLock=[lock,glyphSize]{
  lock->setPixmap(Ui::icon("lock",Theme::current().text).pixmap(glyphSize,glyphSize));
 };
 connect(&Theme::Notifier::instance(),&Theme::Notifier::changed,lock,refreshLock);
 refreshLock();privacyRow->addWidget(lock);
 privacyRow->addWidget(Ui::label(strings::history::model::encrypted(),"sectionTitle",privacy),1);
 inspect->addWidget(privacy);
 consequence_=new QLabel(inspector);
 consequence_->setObjectName("historySharingConsequence");consequence_->setWordWrap(true);
 consequence_->setTextFormat(Qt::PlainText);Ui::role(consequence_,"bodySecondary");
 consequence_->hide();inspect->addWidget(consequence_);
 auto* linkBar=new HistoryLinkBar(inspector);linkBar->setObjectName("historyLinkBar");auto* linkBox=new QHBoxLayout(linkBar);linkBox->setContentsMargins(space(Space::s),0,0,0);linkBox->setSpacing(0);link_=new HistoryLink(linkBar);link_->setFrame(false);link_->setObjectName("historyLink");link_->setReadOnly(true);Ui::role(link_,"technical");link_->setAccessibleName(strings::history::window::stored_share_link());link_->setPlaceholderText(strings::history::window::no_share_link_available());linkBox->addWidget(link_,1);inspect->addWidget(linkBar);
 linkExpiry_=new QLabel(this);linkExpiry_->setObjectName("historyLinkExpiry");linkExpiry_->setTextFormat(Qt::PlainText);linkExpiry_->setWordWrap(true);Ui::role(linkExpiry_,"meta");linkExpiry_->hide();inspect->addWidget(linkExpiry_);
 copy_=new HistoryLinkCopy(linkBar);copy_->setObjectName("copyHistoryLink");copy_->setIcon(Ui::icon("copy"));Ui::role(copy_,"primary");copy_->setFixedHeight(Ui::scaled(Ui::Metric::control));linkBox->addWidget(copy_);
 auto* unlockLink=new QPushButton(strings::history::window::unlock_saved_credentials(),inspector);unlockLink->setObjectName("historyUnlockLinkCredentials");Ui::role(unlockLink,"textAction");inspect->addWidget(unlockLink,0,Qt::AlignLeft);unlockLink->hide();
 actions_=new QGridLayout;actions_->setSpacing(space(Space::s));actions_->setColumnStretch(0,1);inspect->addLayout(actions_);
 open_=new QPushButton(strings::history::window::open(),this);open_->setObjectName("openHistoryLink");open_->setProperty("uiFlush",true);open_->setIcon(Ui::icon("open-external"));open_->setToolTip(strings::history::window::open_in_browser());open_->setAccessibleName(strings::history::window::open_in_browser());browserAction_=new HistoryActionRow(inspector);browserAction_->setObjectName("historyInspectorActions");browserAction_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);auto* actionRow=new QHBoxLayout(browserAction_);actionRow->setContentsMargins(0,0,0,0);actionRow->setSpacing(space(Space::xs));actionRow->addWidget(open_,0,Qt::AlignLeft|Qt::AlignVCenter);browserFeedback_=new QLabel(inspector);browserFeedback_->setObjectName("historyBrowserFeedback");browserFeedback_->setWordWrap(true);browserFeedback_->setTextFormat(Qt::PlainText);Ui::role(browserFeedback_,"danger");browserFeedback_->hide();inspect->addWidget(browserFeedback_);
 copyImage_=new QPushButton(strings::history::window::copy_image(),this);copyImage_->setObjectName("copyHistoryImage");saveAs_=new QPushButton(strings::history::window::save_a_copy(),this);saveAs_->setObjectName("saveHistoryAs");saveAs_->setToolTip(strings::history::window::save_a_copy_of_the());editAgain_=new QPushButton(strings::history::window::edit(),this);editAgain_->setObjectName("editHistoryImage");editAgain_->setIcon(Ui::icon("edit"));editAgain_->setAccessibleName(strings::history::window::edit_image());actionRow->addWidget(editAgain_,0,Qt::AlignLeft|Qt::AlignVCenter);editAgain_->setToolTip(strings::history::window::edit_the_saved_copy_earlier());connect(editAgain_,&QPushButton::clicked,this,[this]{editAgain(currentDetail_);});
 // #1428: Copy text beside Edit again; Show QR code after Open, beside Copy link.
 showQr_=new QPushButton(strings::history::window::qr_code(),this);showQr_->setObjectName("showHistoryQrCode");showQr_->setIcon(Ui::icon("qr-code"));showQr_->setAccessibleName(strings::history::window::show_qr_code());actionRow->insertWidget(actionRow->indexOf(open_)+1,showQr_,0,Qt::AlignLeft|Qt::AlignVCenter);connect(showQr_,&QPushButton::clicked,this,[this]{requestQrCode(currentDetail_);});
 // #2179: a shared page is never changed in place; its items start a new page.
 editAsNew_=new QPushButton(strings::history::window::edit_as_new_album(),this);editAsNew_->setObjectName("editHistoryPageAsNew");editAsNew_->setIcon(Ui::icon("page-stack"));editAsNew_->setIconSize(QSize(Ui::scaled(16),Ui::scaled(16)));Ui::role(editAsNew_,"quiet");editAsNew_->setProperty("uiDensity","compact");editAsNew_->setProperty("uiFlush",true);editAsNew_->hide();connect(editAsNew_,&QPushButton::clicked,this,[this]{editPage(currentDetail_.value("id").toString());});
 copyText_=new QPushButton(strings::history::window::copy_text(),this);copyText_->setObjectName("copyHistoryText");copyText_->setIcon(Ui::icon("copy-text"));copyText_->setAccessibleName(strings::history::window::copy_text_from_image());actionRow->addWidget(copyText_,0,Qt::AlignLeft|Qt::AlignVCenter);connect(copyText_,&QPushButton::clicked,this,[this]{copyText(currentDetail_);});
 textPoll_=new QTimer(this);textPoll_->setInterval(250);connect(textPoll_,&QTimer::timeout,this,&HistoryWindow::pollText);saveDiagnostics_=new QPushButton(strings::history::window::save_diagnostics(),this);saveDiagnostics_->setObjectName("saveHistoryDiagnostics");saveDiagnostics_->setAccessibleName(strings::history::window::save_diagnostics_upload());saveDiagnostics_->setIcon(Ui::icon("download"));actionRow->addWidget(saveDiagnostics_,0,Qt::AlignLeft|Qt::AlignVCenter);saveDiagnostics_->setToolTip(strings::history::window::save_a_redacted_diagnostics_package());saveDiagnostics_->hide();connect(saveDiagnostics_,&QPushButton::clicked,this,[this]{const auto rows=table_->selectionModel()->selectedRows();if(rows.size()==1)saveDiagnostics(model_->record(rows.first().row())["operationId"].toString());});for(auto* button:{open_,showQr_,copyText_,copyImage_,saveAs_,editAgain_,saveDiagnostics_}){button->setIconSize(QSize(Ui::scaled(16),Ui::scaled(16)));Ui::role(button,"quiet");button->setProperty("uiDensity","compact");}copyImage_->hide();saveAs_->hide();auto* actionMore=Ui::toolButton({}, {},"quiet",browserAction_);actionMore->setObjectName("historyInspectorMore");actionMore->setProperty("uiDensity","compact");actionMore->setIcon(Ui::chromeIcon("more"));actionMore->setAccessibleName(strings::history::window::more_file_actions());actionMore->setToolTip(actionMore->accessibleName());auto* fileMenu=new QMenu(actionMore);fileMenu->setObjectName("historyInspectorMenu");actionMore->setMenu(fileMenu);actionMore->setPopupMode(QToolButton::InstantPopup);actionRow->addWidget(actionMore,0,Qt::AlignLeft|Qt::AlignVCenter);actionRow->addStretch();
 // #2179: Edit as new page after QR code, so ⋯ stays last.
 actionRow->insertWidget(actionRow->indexOf(actionMore),editAsNew_,0,Qt::AlignLeft|Qt::AlignVCenter);editAsNew_->setProperty("uiFlush",false);
 if(Theme::silver()){
  inspectorHeader->insertWidget(1,actionMore,0,Qt::AlignTop);
  delete actionRow;
  auto* grid=new QGridLayout(browserAction_);
  grid->setContentsMargins(0,space(Space::xs),0,space(Space::xs));grid->setSpacing(space(Space::xs));
  grid->setColumnStretch(0,1);grid->setColumnStretch(1,1);
 }
 // #2180: the file chosen here, also one file of a batch, as Markdown.
 {auto* markdown=fileMenu->addAction(strings::history::window::copy_as_markdown());markdown->setObjectName("historyInspectorCopyMarkdown");connect(markdown,&QAction::triggered,this,[this]{const auto record=selectedRecord();if(!record.isEmpty())copyHistoryLink(record,"markdown");});connect(fileMenu,&QMenu::aboutToShow,markdown,[this,markdown]{const bool link=currentDetail_.value("linkAvailable").toBool()||currentDetail_.value("linkRefreshable").toBool();markdown->setVisible(link);markdown->setEnabled(link);markdown->setText(currentDetail_.value("linkRefreshable").toBool()?strings::history::window::refresh_copy_as_markdown():strings::history::window::copy_as_markdown());});}
 for(auto* button:{copyImage_,saveAs_}){auto* action=fileMenu->addAction(button->text());action->setObjectName(button->objectName()+"Action");connect(action,&QAction::triggered,button,&QPushButton::click);connect(fileMenu,&QMenu::aboutToShow,action,[button,action]{action->setVisible(button->isEnabled());action->setEnabled(button->isEnabled());});}
 // #2179: Share as one page (or Add to page draft) for this item, and Forget key… for an encrypted page.
 fileMenu->setToolTipsVisible(true);inspectorPage_=fileMenu->addAction(strings::history::window::make_an_album());inspectorPage_->setObjectName("historyInspectorSharePage");connect(inspectorPage_,&QAction::triggered,this,[this]{sharePage();});
 forgetKey_=fileMenu->addAction(Ui::icon("lock"),strings::history::window::forget_key());forgetKey_->setObjectName("historyInspectorForgetKey");forgetKey_->setVisible(false);connect(forgetKey_,&QAction::triggered,this,[this]{forgetEncryptKey(currentDetail_.value("id").toString());});
 connect(fileMenu,&QMenu::aboutToShow,this,[this]{updatePageActions();});cancel_=new QPushButton(strings::history::window::cancel_upload(),this);cancel_->setObjectName("cancelOperation");
 share_=new QPushButton(strings::history::window::create_share_link(),this);share_->setObjectName("shareHistoryLink");revoke_=new QPushButton(strings::history::window::revoke_link(),this);revoke_->setObjectName("revokeHistoryLink");inspectLink_=new QPushButton(strings::history::window::inspect_link(),this);inspectLink_->setObjectName("inspectHistoryLink");for(auto* b:{share_,revoke_,inspectLink_})b->hide();connect(share_,&QPushButton::clicked,this,[this]{changeSharing("create");});connect(revoke_,&QPushButton::clicked,this,[this]{changeSharing("revoke");});connect(inspectLink_,&QPushButton::clicked,this,[this]{changeSharing("inspect");});
 capabilityHint_=new QLabel(inspector);capabilityHint_->setObjectName("historyCapabilityHint");capabilityHint_->setWordWrap(true);capabilityHint_->setTextFormat(Qt::PlainText);inspect->insertWidget(inspect->indexOf(outcome_),capabilityHint_);capabilityHint_->hide();changeLocalCopies_=new QPushButton(strings::history::window::local_copy_settings(),inspector);changeLocalCopies_->setObjectName("historyChangeLocalCopies");changeLocalCopies_->setToolTip(strings::history::window::open_settings_save_share_to());Ui::role(changeLocalCopies_,"textAction");changeLocalCopies_->setProperty("uiFlush",true);inspect->addWidget(changeLocalCopies_,0,Qt::AlignLeft);changeLocalCopies_->hide();connect(changeLocalCopies_,&QPushButton::clicked,this,&HistoryWindow::localCopySettingsRequested);
 // A request a destination rule stopped that Other uploads can fix (image-only council 2026-12-08): the same flush text action.
 chooseOtherUploads_=new QPushButton(strings::history::window::choose_what_happens(),inspector);chooseOtherUploads_->setObjectName("historyChooseOtherUploads");chooseOtherUploads_->setToolTip(strings::history::window::choose_where_other_uploads_go());Ui::role(chooseOtherUploads_,"textAction");chooseOtherUploads_->setProperty("uiFlush",true);inspect->addWidget(chooseOtherUploads_,0,Qt::AlignLeft);chooseOtherUploads_->hide();
 connect(chooseOtherUploads_,&QPushButton::clicked,this,[this]{const auto id=chooseOtherUploads_->property("profileId").toString();if(!id.isEmpty())emit otherUploadsRequested(id);});
 // #2179: why this item can't go on a page, quietly under its actions; a page's items in order.
 pageReason_=new QLabel(inspector);pageReason_->setObjectName("historyPageUnavailable");pageReason_->setTextFormat(Qt::PlainText);pageReason_->setWordWrap(true);Ui::role(pageReason_,"muted");pageReason_->hide();inspect->insertWidget(inspect->indexOf(browserFeedback_),pageReason_);
 pageItems_=new QWidget(inspector);pageItems_->setObjectName("historyPageItems");pageItems_->setAccessibleName(strings::history::window::items_in_album());{auto* box=new QVBoxLayout(pageItems_);box->setContentsMargins(0,space(Space::xs),0,0);box->setSpacing(space(Space::s));}pageItems_->hide();inspect->addWidget(pageItems_);
 showAllPageItems_=new QPushButton(inspector);showAllPageItems_->setObjectName("historyShowAllPageItems");Ui::role(showAllPageItems_,"textAction");showAllPageItems_->setProperty("uiFlush",true);showAllPageItems_->hide();inspect->addWidget(showAllPageItems_,0,Qt::AlignLeft);connect(showAllPageItems_,&QPushButton::clicked,this,[this]{pageItemsExpanded_=true;showPageItems(currentDetail_);});
 auto* actionBreak=new QVBoxLayout;actionBreak->setContentsMargins(0,space(Space::xs),0,0);auto* actionRule=Ui::rule(inspector);actionRule->setObjectName("historyActionsRule");actionBreak->addWidget(actionRule);inspect->addLayout(actionBreak);
 summary_=new HistorySummary(this);summary_->setObjectName("historySummary");summary_->setAccessibleName(strings::history::window::file_size_pixel_dimensions_destination());inspect->addWidget(summary_);
 auto* receiptToggle=new QToolButton(this);receiptToggle->setObjectName("historyReceiptExpanded");receiptToggle->setText(strings::history::window::advanced_file_details());Ui::disclosure(receiptToggle);receiptToggle->setProperty("uiFlush",true);receiptToggle->setAccessibleName(strings::history::window::show_advanced_receipt_details());inspect->addWidget(receiptToggle,0,Qt::AlignLeft);details_=new QPlainTextEdit(this);details_->setObjectName("historyDetails");details_->setReadOnly(true);Ui::role(details_,"diagnostics");details_->setAccessibleName(strings::history::window::advanced_original_receipt_details());details_->setMaximumHeight(180);details_->hide();previousLink_=new QWidget(inspector);previousLink_->setObjectName("historyPreviousLinkDetails");auto* previousBox=new QVBoxLayout(previousLink_);previousBox->setContentsMargins(0,0,0,0);previousBox->setSpacing(space(Space::xs));auto* previousLabel=new QLabel(strings::history::window::previous_link_unavailable(),previousLink_);Ui::role(previousLabel,"meta");previousBox->addWidget(previousLabel);previousUrl_=new HistoryLink(previousLink_);previousUrl_->setObjectName("historyPreviousLink");previousUrl_->setReadOnly(true);previousUrl_->setAccessibleName(previousLabel->text());previousLabel->setBuddy(previousUrl_);previousBox->addWidget(previousUrl_);previousLink_->hide();inspect->addWidget(previousLink_);inspect->addWidget(details_);connect(receiptToggle,&QToolButton::toggled,details_,&QWidget::setVisible);connect(receiptToggle,&QToolButton::toggled,this,[this](bool on){previousLink_->setVisible(on&&!previousUrl_->text().isEmpty());});inspect->addStretch();
 remove_=new QPushButton(strings::history::window::delete_from_destination(),this);remove_->setObjectName("deleteHistoryRemote");Ui::role(remove_,"danger");remove_->hide();inspect->addWidget(remove_,0,Qt::AlignLeft);connect(remove_,&QPushButton::clicked,this,qOverload<>(&HistoryWindow::prepareDelete));
 inspectorScroll_->setWidget(inspector);split_->addWidget(inspectorScroll_);layout->addWidget(split_,1);inspectorScroll_->hide();
 // The header (title and close) sits above the preview, so Tab reaches the preview from close (#2240).
 static_cast<HistoryPreview*>(preview_)->tabAfter=detailsClose_;
 auto* footerBar=new QWidget(content);footerBar_=footerBar;footerBar->setObjectName("historyFooter");auto* footerBox=new QVBoxLayout(footerBar);footerBox->setContentsMargins(space(Space::l),space(Space::s),space(Space::l),space(Space::m));footerBox->setSpacing(space(Space::s));
 // The pager: one row under the list, a hairline above, grouped at the right inside the list's edges.
 footerRow_=new Ui::Surface("bg",Qt::TopEdge,footerBar);footerRow_->setObjectName("historyFooterRow");auto* footer=new QHBoxLayout(footerRow_);footer->setContentsMargins(space(Space::xxl),space(Space::s),space(Space::xl),space(Space::s));footer->setSpacing(space(Space::s));// Counts elide (full text in the tooltip) before they crowd the paging controls.
 footer->addStretch();pagePosition_=new QLabel(footerRow_);pagePosition_->setObjectName("historyPagePosition");pagePosition_->setTextFormat(Qt::RichText);pagePosition_->setWordWrap(true);pagePosition_->setAlignment(Qt::AlignRight|Qt::AlignVCenter);Ui::role(pagePosition_,"body");pagePosition_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Preferred);footer->addWidget(pagePosition_,1);
 auto* previous=new QPushButton(strings::history::window::previous(),this);previous->setObjectName("historyPrevious");previous->setIcon(Ui::chromeIcon("chevron-left"));previous->setToolTip(strings::history::window::previous_page_alt_left());auto* next=new QPushButton(strings::history::window::next(),this);next->setObjectName("historyNext");next->setIcon(Ui::chromeIcon("chevron-right"));next->setProperty("uiIconTrailing",true);next->setToolTip(strings::history::window::next_page_alt_right());for(auto* b:{previous,next})b->setIconSize(QSize(Ui::scaled(14),Ui::scaled(14)));// Paging appears only when there is another page.
 footer->addWidget(previous);footer->addWidget(next);connect(previous,&QPushButton::clicked,this,[this]{goToPage(model_->query().offset/qMax(1,model_->query().limit));});connect(next,&QPushButton::clicked,this,[this]{goToPage(model_->query().offset/qMax(1,model_->query().limit)+2);});
 for(const auto& [key,step]:{std::pair<int,int>{Qt::Key_Left,-1},{Qt::Key_Right,1}}){auto* page=new QAction(this);page->setObjectName(step<0?"historyPreviousPage":"historyNextPage");page->setShortcut(QKeySequence(Qt::ALT|key));page->setShortcutContext(Qt::WidgetWithChildrenShortcut);addAction(page);connect(page,&QAction::triggered,this,[this,step]{if(!footerRow_->isHidden())goToPage(model_->query().offset/qMax(1,model_->query().limit)+1+step);});}auto* managementToggle=new QToolButton(this);managementToggle->setObjectName("historyManagementExpanded");managementToggle->setText(strings::history::window::manage());managementToggle->setIcon(Ui::chromeIcon("more"));managementToggle->setToolButtonStyle(Qt::ToolButtonTextOnly);managementToggle->setProperty("visualRole","quiet");managementToggle->setAutoRaise(true);managementToggle->setProperty("uiDisclosure",true);managementToggle->setCheckable(true);managementToggle->setAccessibleName(strings::history::window::manage_history());managementToggle->setToolTip(strings::history::window::clear_history_temporary_files());header->addWidget(managementToggle,0,5);listColumnBox->addWidget(footerRow_);footerBox->addWidget(selectionBar_);

 // Errors stay accessible through Settings → Error log after dismissal (#1753).
 errorNotice_=new Ui::Banner(Ui::Banner::Tone::Error,{},this);errorNotice_->setObjectName("historyErrorNotice");errorNotice_->textLabel()->setObjectName("historyErrorNoticeText");errorNotice_->setAction(strings::history::window::open_error_log());errorNotice_->actionButton()->setObjectName("historyOpenErrorLog");errorNotice_->setDismissible(true,strings::history::window::dismiss_error());errorNotice_->dismissButton()->setObjectName("historyDismissErrorNotice");footerBox->addWidget(errorNotice_);errorNotice_->hide();errorNotice_->installEventFilter(this);
 errorNoticeTimer_=new QTimer(this);errorNoticeTimer_->setSingleShot(true);errorNoticeTimer_->setInterval(errorNoticeMs);connect(errorNoticeTimer_,&QTimer::timeout,this,&HistoryWindow::dismissNotice);
 connect(errorNotice_->actionButton(),&QPushButton::clicked,this,[this]{const auto target=errorNoticeTarget_;dismissNotice();emit errorLogRequested(target);});
 connect(errorNotice_->dismissButton(),&QToolButton::clicked,this,&HistoryWindow::dismissNotice);
 // Hovering or focusing the notice keeps it until it is left.
 errorNotice_->setAttribute(Qt::WA_Hover);
 savedCopy_=new Ui::Surface("surface",{},footerBar);savedCopy_->setObjectName("historySavedCopy");{auto* saved=new QHBoxLayout(savedCopy_);const int pad=Theme::silver()?space(Space::s):0;saved->setContentsMargins(pad,pad,pad,pad);saved->setSpacing(space(Space::s));savedLabel_=new Ui::ElidedLabel(savedCopy_);savedLabel_->setObjectName("historySavedLabel");Ui::role(savedLabel_,"success");saved->addWidget(savedLabel_,1);auto* show=new QPushButton(strings::history::window::show_in_folder(),savedCopy_);show->setObjectName("showHistorySavedCopy");show->setMinimumWidth(show->sizeHint().width());saved->addWidget(show);connect(show,&QPushButton::clicked,this,&HistoryWindow::showSavedCopy);auto* path=new QPushButton(strings::history::window::copy_path(),savedCopy_);path->setObjectName("copyHistorySavedPath");path->setMinimumWidth(path->sizeHint().width());saved->addWidget(path);connect(path,&QPushButton::clicked,this,&HistoryWindow::copySavedPath);auto* dismiss=Ui::toolButton({}, {},"quiet",savedCopy_);dismiss->setObjectName("dismissHistorySavedCopy");dismiss->setIcon(Ui::chromeIcon("close"));dismiss->setAccessibleName(strings::history::window::dismiss_saved_copy());dismiss->setToolTip(strings::history::window::dismiss());dismiss->setFixedSize(Ui::scaled(Ui::Metric::iconTarget),Ui::scaled(Ui::Metric::iconTarget));saved->addWidget(dismiss);connect(dismiss,&QToolButton::clicked,this,&HistoryWindow::dismissSavedCopy);}savedCopy_->hide();footerBox->addWidget(savedCopy_);
 if(Theme::silver()){
  status_=Ui::floatingFeedback(this,{errorNotice_,savedCopy_});
 }else{
  status_=new QLabel(statusNoteText_=strings::history::window::select_to_inspect(),this);
  statusNote_=StatusNote::Instruction;
  footerBox->insertWidget(1,status_);
 }
 status_->setTextFormat(Qt::PlainText);
 status_->setAccessibleName(strings::history::window::history_status());
 status_->setWordWrap(true);
 Ui::role(status_,Theme::silver()?"body":"status");
 status_->hide();
 auto* management=new QMenu(this);management->setObjectName("historyManagementMenu");managementToggle->setMenu(management);managementToggle->setPopupMode(QToolButton::DelayedPopup);auto* clear=management->addAction(strings::history::window::clear_history_records());auto* cache=management->addAction(strings::history::window::clear_temporary_files());connect(managementToggle,&QToolButton::toggled,this,[management,managementToggle](bool on){if(on)management->popup(managementToggle->mapToGlobal(QPoint(0,managementToggle->height())));else management->hide();});connect(management,&QMenu::aboutToHide,this,[managementToggle]{managementToggle->setChecked(false);});layout->addWidget(footerBar);
 sharingTimer_=new QTimer(this);sharingTimer_->setInterval(500);connect(sharingTimer_,&QTimer::timeout,this,&HistoryWindow::pollSharing);deletionTimer_=new QTimer(this);deletionTimer_->setInterval(500);connect(deletionTimer_,&QTimer::timeout,this,&HistoryWindow::pollDeletion);

 connect(clear,&QAction::triggered,this,[this]{if(!Ui::confirm(this,strings::history::window::clear_history_records_topic(),strings::history::window::clear_local_history_records_uploaded(),strings::history::window::clear_history_records_2(),true))return;session_.request("history.clear",{},this,[g=QPointer<HistoryWindow>(this)](Error e,QJsonObject){if(g){g->notify(e,strings::history::window::history_cleared());g->refresh();}});});connect(cache,&QAction::triggered,this,[this]{if(!Ui::confirm(this,strings::history::window::clear_temporary_files_topic(),strings::history::window::deletes_cached_previews_temporary_upload(),strings::history::window::clear_temporary_files_2(),true))return;session_.request("cache.clear",{},this,[g=QPointer<HistoryWindow>(this)](Error e,QJsonObject result){if(g){g->releasePreview();
  // An incomplete upload that couldn't be aborted keeps using storage (#146).
  const auto kept=result["incompleteUploads"].toArray();
  const auto notice=result["incompleteUploadNotice"].toObject()["message"].toString();
  const auto message=kept.isEmpty()?strings::history::window::temporary_files_cleared():!notice.isEmpty()?notice:strings::history::window::temporary_files_kept(kept.size(),kept[0].toObject()["error"].toObject()["message"].toString());
  if(e)g->notify(e);else if(!kept.isEmpty())g->notice(message);else Ui::feedback(g->status_,message);g->refresh();}});});
 connect(unlockLink,&QPushButton::clicked,this,[this,unlockLink]{
  const auto id=unlockLinkItemId_;if(id.isEmpty()||selectedRecord()["id"]!=id)return;
  unlockLink->setEnabled(false);session_.request("history.unlockLinkCredentials",{{"id",id}},this,[g=QPointer<HistoryWindow>(this),id,unlockLink](Error e,QJsonObject){
   if(!g||g->selectedRecord()["id"]!=id||g->unlockLinkItemId_!=id)return;
   unlockLink->setEnabled(true);if(!e)g->unlockLinkItemId_.clear();unlockLink->setVisible(bool(e));g->notify(e,g->unlockLinkFormat_=="markdown"?strings::history::window::credentials_unlocked_select_copy_as():strings::history::window::credentials_unlocked_select_refresh_copy());
  });
 });
 connect(copy_,&QPushButton::clicked,this,[this]{const auto record=selectedRecord();if(record.isEmpty())return;if(record["uploadStatus"]=="local_only"){operationAction("operation.copy");return;}copyHistoryLink(record);});connect(open_,&QPushButton::clicked,this,[this]{if(currentDetail_.value("linkAvailable").toBool())openBrowser(link_->text());});connect(retry_,&QPushButton::clicked,this,[this]{const auto rows=table_->selectionModel()->selectedRows();if(rows.size()!=1)return;const auto row=model_->record(rows.first().row());if(HistoryModel::pageRecoveryAction(row)==HistoryModel::RowAction::EditAlbum)editPage(row.value("id").toString());else if(HistoryModel::pageRecoveryAction(row)==HistoryModel::RowAction::RetryUpload||HistoryModel::retryUpload(row))operationAction("operation.retry");else if(HistoryModel::finishShareLink(row))finishShareLink();else operationAction("operation.retryLocalSave");});connect(cancel_,&QPushButton::clicked,this,[this]{operationAction("operation.cancel");});connect(copyImage_,&QPushButton::clicked,this,[this]{exportLocal(true);});connect(saveAs_,&QPushButton::clicked,this,[this]{exportLocal(false);});
 connect(table_->selectionModel(),&QItemSelectionModel::selectionChanged,this,[this]{if(!restoringSelection_){selectedItemId_.clear();selectionChanged();}});connect(model_,&QAbstractItemModel::modelAboutToBeReset,this,[this]{if(!restoringSelection_)restoreSelection_=selectedIds();restoringSelection_=true;});
 auto* filtering=new QWidget(list_);auto* filteringBox=new QVBoxLayout(filtering);filteringBox->addStretch();auto* busy=new QProgressBar(filtering);busy->setObjectName("historyFilteringProgress");busy->setRange(0,0);busy->setTextVisible(false);busy->setFixedSize(Ui::scaled(120),6);filteringBox->addWidget(busy,0,Qt::AlignHCenter);auto* filteringText=new QLabel(strings::history::window::filtering_history(),filtering);filteringText->setObjectName("historyFiltering");filteringText->setAccessibleName(filteringText->text());filteringText->setAlignment(Qt::AlignCenter);Ui::role(filteringText,"body");filteringBox->addWidget(filteringText);filteringBox->addStretch();list_->addWidget(filtering);
 connect(model_,&HistoryModel::activityChanged,this,&HistoryWindow::updateActivity);connect(model_,&HistoryModel::activityChanged,this,&HistoryWindow::activityChanged);connect(model_,&HistoryModel::countsChanged,this,[this]{updateCountNote();updateCategoryCounts();updatePager();table_->viewport()->update();});
 connect(model_,&HistoryModel::busyChanged,this,[this,filtering](bool busy){if(busy&&!dragNotice_.isEmpty()&&!status_->isHidden()&&statusShows(status_,dragNotice_)){Ui::feedback(status_,{});dragNotice_.clear();}table_->setEnabled(!busy);inspectorScroll_->setEnabled(!busy);table_->setAccessibleDescription(busy?strings::history::window::filtering_description():strings::history::window::press_enter_details_menu_actions_2());setProperty("busy",busy);updateCountNote();updatePager();
  if(busy){
   ++selectionRequest_;currentDetail_={};selectedDeletion_={};detailsOpen_=false;
   if(filmMode_){
    leaveStage();
    stage_->hide();strip_->hide();quickRow_->hide();
    findChild<QWidget*>("historyListColumn")->show();
   }
   selectionBar_->hide();inspectorScroll_->hide();list_->show();list_->setCurrentWidget(filtering);
   if(statusNote()==StatusNote::Instruction)Ui::feedback(status_,{});
  }else list_->setCurrentWidget(model_->rowCount()?table_->parentWidget():emptyState_);
  emit viewStateChanged();
 });
 connect(model_,&HistoryModel::loaded,this,[this]{retryLoading_->hide();findChild<QWidget*>("historyLoadActions")->hide();for(int row=0;row<model_->rowCount();++row){const auto r=model_->record(row);bool selected=restoreSelection_.contains("operation:"+r["operationId"].toString());for(auto v:r["records"].toArray())selected|=restoreSelection_.contains(v.toObject()["id"].toString());if(selected){table_->selectionModel()->select(model_->index(row),QItemSelectionModel::Select|QItemSelectionModel::Rows);if(!table_->currentIndex().isValid())table_->selectionModel()->setCurrentIndex(model_->index(row),QItemSelectionModel::NoUpdate);}}
 if(filmMode_&&model_->rowCount()&&!table_->selectionModel()->hasSelection()&&restoreSelection_.isEmpty())
  table_->selectionModel()->setCurrentIndex(model_->index(0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
 restoreSelection_.clear();restoringSelection_=false;{const auto& q=model_->query();const bool filtered=!(q.search.isEmpty()&&q.category.isEmpty()&&q.mime.isEmpty()&&q.profileId.isEmpty()&&q.uploadStatus.isEmpty()&&q.localStatus.isEmpty()&&q.remoteStatus.isEmpty()&&q.from.isEmpty()&&q.to.isEmpty());const bool onlyCategory=filtered&&(!q.category.isEmpty()||categories_->currentRow()==5)&&q.search.isEmpty()&&activeFilters().isEmpty();const auto category=categories_->currentItem()?categories_->currentItem()->text():QString{};
   empty_->setText(onlyCategory?strings::history::window::nothing_in(category):filtered?strings::history::window::no_matching_items():strings::history::window::no_items_yet());const bool searched=!q.search.isEmpty(),restricted=!activeFilters().isEmpty();const bool in=!q.category.isEmpty();
   emptyBody_->setText(onlyCategory?strings::history::window::kind_appears():searched&&restricted?(in?strings::history::window::matches_search_filters_in(category,q.search):strings::history::window::matches_search_filters(q.search))
  :searched?(in?strings::history::window::matches_search_in(category,q.search):strings::history::window::matches_search(q.search)):filtered?(in?strings::history::window::matches_filters_in(category):strings::history::window::matches_filters()):strings::history::window::capture_a_region_upload_your());
   resetView_->setText(onlyCategory?strings::history::window::show_all_items():searched&&!restricted&&q.category.isEmpty()?strings::history::window::clear_search():!searched&&restricted&&q.category.isEmpty()?strings::history::window::clear_filters():strings::history::window::show_all_items());resetView_->setAccessibleName(resetView_->text());resetView_->setVisible(filtered);}list_->setCurrentWidget(model_->rowCount()?table_->parentWidget():emptyState_);updateFilterSummary();
   // A deletion that empties the last page steps back to the new last page.
   {const auto& q=model_->query();if(!model_->filesReturned()&&!model_->rowCount()&&q.offset>0&&model_->total()>0){pagerTotal_=int(qMin<qint64>(model_->total(),INT_MAX));goToPage(pageCount());return;}}
   updatePager();updateCountNote();if(restoreDetailsOpen_){detailsOpen_=true;restoreDetailsOpen_=false;}selectionChanged();if(restoreScroll_){restoreScroll_=false;QTimer::singleShot(0,this,[this]{table_->doItemsLayout();table_->verticalScrollBar()->setValue(grid_->isChecked()?galleryScroll_:listScroll_);});}updateActivity();if(awaitingInitialization_){awaitingInitialization_=false;Ui::feedback(status_,{});}emit viewStateChanged();});connect(model_,&HistoryModel::error,this,[this](const QString& message){notice(message);if(!model_->busy()&&!model_->rowCount()){Ui::feedback(status_,{});empty_->setText(strings::history::window::couldnt_load_history());emptyBody_->setText(strings::history::window::couldnt_read_the_history_database());retryLoading_->show();findChild<QWidget*>("historyLoadActions")->show();resetView_->hide();list_->setCurrentWidget(emptyState_);count_->setText("—");count_->setToolTip(strings::history::window::history_unavailable());count_->setAccessibleName(strings::history::window::history_unavailable());}restoringSelection_=false;restoreSelection_.clear();emit viewStateChanged();});
 connect(&session_,&UiSession::operationsChanged,this,&HistoryWindow::refresh);connect(&session_,&UiSession::pageDraftChanged,this,&HistoryWindow::updatePageDraft);connect(&session_,&UiSession::initialized,this,&HistoryWindow::refresh);for(auto* e:findChildren<QLineEdit*>())if(!e->isReadOnly())connect(e,&QLineEdit::textChanged,this,&HistoryWindow::viewStateChanged);for(auto* t:{managementToggle,receiptToggle})connect(t,&QToolButton::toggled,this,&HistoryWindow::viewStateChanged);connect(allFilters_,&QAction::toggled,this,&HistoryWindow::viewStateChanged);connect(allFilters_,&QAction::toggled,this,&HistoryWindow::updateFilterSummary);connect(categories_,&QListWidget::currentRowChanged,this,&HistoryWindow::viewStateChanged);
 for(auto* b:findChildren<QPushButton*>())if(b->accessibleName().isEmpty())b->setAccessibleName(b->text());
 // Pixmaps and property values follow a scheme switch (#60).
 connect(&Theme::Notifier::instance(),&Theme::Notifier::changed,this,[this]{const auto rows=table_->selectionModel()->selectedRows();if(rows.size()==1){const auto shown=model_->record(rows.first().row());outcomeSaid_=HistoryModel::saidKeys(setHistoryOutcome(outcome_,shown),shown);}updateSummary();columns_->update();});
 connect(table_->verticalScrollBar(),&QScrollBar::valueChanged,this,[this]{if(grid_->isChecked()&&detailsOpen_)updateInspectorLayout();});split_->installEventFilter(this);status_->installEventFilter(this);savedCopy_->installEventFilter(this);setGridMode(false);refresh();
 // The scroll areas take no focus (#2248), so Tab from outside one into a control it holds would leave
 // that control scrolled out of sight: bring it into view on every focus move but a click.
 // #2261: it stays in sight while it keeps the focus and the pane is laid out again under it (the
 // details settle after opening): its moves and size changes, and those of the boxes holding it, follow it.
 auto* follower=new FocusFollower(this);
 connect(qApp,&QApplication::focusChanged,this,[this,follower](QWidget*,QWidget* now){
  follower->clear();if(!now||QGuiApplication::mouseButtons()!=Qt::NoButton)return;
  for(auto* scroll:{inspectorScroll_,findChild<QScrollArea*>("historyNavigationScroll")})if(scroll&&scroll->widget()&&scroll->widget()->isAncestorOf(now)){scroll->ensureWidgetVisible(now);follower->follow(scroll,now);}
 });
}
void HistoryWindow::applyFilters(){searchTimer_->stop();{const QSignalBlocker block(categories_);const bool failed=filterValue(this,"uploadStatus")=="failed";if(categories_->currentRow()==5)findChild<QLineEdit*>("historyFilteruploadStatus")->setText("failed");else if(categories_->currentRow()==0&&failed)categories_->setCurrentRow(5);}auto q=model_->query();q.offset=0;if(auto* item=categories_->currentItem())q.category=categories_->currentRow()==5?QString{}:item->data(Qt::UserRole).toString();q.search=findChild<QLineEdit*>("historySearch")->text();q.from=findChild<QLineEdit*>("historyFilterfrom")->text();q.to=findChild<QLineEdit*>("historyFilterto")->text();q.mime=findChild<QLineEdit*>("historyFiltermime")->text();q.profileId=findChild<QLineEdit*>("historyFilterprofileId")->text();q.uploadStatus=findChild<QLineEdit*>("historyFilteruploadStatus")->text();q.localStatus=findChild<QLineEdit*>("historyFilterlocalStatus")->text();q.remoteStatus=findChild<QLineEdit*>("historyFilterremoteStatus")->text();updateHeading();model_->setQuery(q);updateFilterSummary();emit viewStateChanged();}
// The heading names what the list shows: the category, and failed uploads
// when only those are shown (the sidebar toggle or the Upload state filter).
void HistoryWindow::updateHeading(){if(!heading_)return;auto* upload=findChild<QComboBox*>("historyChoiceuploadStatus");const bool locked=categories_->currentRow()==5;Ui::setLocked(upload,locked);upload->setEnabled(!locked);upload->setToolTip(locked?strings::history::window::locked_to_failed_failed_uploads():QString{});upload->setAccessibleDescription(upload->toolTip());const auto* item=categories_->currentItem();const auto category=item?item->text():strings::history::window::all_items();const bool failed=filterValue(this,"uploadStatus")=="failed";const auto text=!failed?category:categories_->currentRow()==0||categories_->currentRow()==5?strings::history::window::failed_uploads():strings::history::window::failed_in(category);if(const auto shown=heading_->text();shown!=text){heading_->setText(text);
 if(Theme::silver())findChild<QToolButton*>("historyCategoryMenu")->setText(text);
 updateFooterLayout();}}
// A wheel step defaults to the first item's height. Keep the list's, its first row
// under a day heading: a gallery tile would move about 2.4 times as far.
void HistoryWindow::chooseView(const QString& mode){
 setDetailsOpen(false);
 setGridMode(mode=="gallery",mode=="filmstrip");
 emit viewChosen(mode);
}
void HistoryWindow::setGridMode(bool grid,bool film){
 leaveStage();
 filmMode_=film;
 filmButton_->setChecked(film);
 if(film)filmButton_->show();
 findChild<QWidget*>("historySidebar")->setVisible(!film&&!Theme::silver());
 findChild<QToolButton*>("historyCategoryMenu")->setVisible(film||Theme::silver());
 // The controls belong to historyContent above the splitter. Changing the
 // browser or opening compact details never moves them between layouts.
 grid_->setChecked(grid);findChild<QToolButton*>("historyListMode")->setChecked(!grid&&!film);
 if(film&&!table_->selectionModel()->hasSelection()&&model_->rowCount())table_->setCurrentIndex(model_->index(0));
 if(table_->currentIndex().isValid())(film?static_cast<QListView*>(strip_):table_)->scrollTo(table_->currentIndex());
 table_->parentWidget()->layout()->setContentsMargins(space(Space::xxl)-(grid?1:2)*space(Space::s),0,space(Space::s),0);table_->setViewMode(grid?QListView::IconMode:QListView::ListMode);table_->setMovement(grid?QListView::Free:QListView::Static);table_->setDragEnabled(true);table_->setDragDropMode(QAbstractItemView::DragOnly);table_->setDefaultDropAction(Qt::CopyAction);table_->viewport()->setAcceptDrops(false);table_->setWrapping(grid);table_->setGridSize(QSize());table_->setUniformItemSizes(false);table_->verticalScrollBar()->setSingleStep(grid?rowContentHeight()+dayHeadingHeight():-1);table_->doItemsLayout();updateInspectorLayout();emit viewStateChanged();}
void HistoryWindow::updateInspectorLayout(){if(!split_)return;updateFooterLayout();
 // Side by side only while both panes get what they need at this text size:
 // the list a readable name beside its thumbnail and actions, the inspector
 // its preview and buttons. Below that the inspector opens over the list.
 const int selected=table_->selectionModel()->selectedRows().size();const bool single=selected==1,gallery=grid_->isChecked();
 int inspectorWidth=qMax(Ui::scaled(380),qMax(copy_->minimumWidth(),copy_->sizeHint().width())+open_->sizeHint().width()+editAgain_->sizeHint().width()+findChild<QToolButton*>("historyInspectorMore")->sizeHint().width()+3*space(Space::s)+2*space(Space::l));
 // #2179: a page's row holds Open, QR code, Edit as new page and ⋯. The pane is always wide enough for their
 // labels, so selecting a page never widens it.
 {const auto labeled=[](QPushButton* button){QStyleOptionButton option;option.initFrom(button);option.text=button->property("historyLabel").isValid()?button->property("historyLabel").toString():button->text();option.icon=button->icon();option.iconSize=button->iconSize();return button->style()->sizeFromContents(QStyle::CT_PushButton,&option,QSize(),button).width();};
  inspectorWidth=qMax(inspectorWidth,labeled(open_)+labeled(showQr_)+labeled(editAsNew_)+findChild<QToolButton*>("historyInspectorMore")->sizeHint().width()+3*space(Space::xs)+2*space(Space::l)+2);}compact_=split_->width()<Ui::scaled(420)+inspectorWidth;
 // A wide page gives the side-by-side pane its share of the width, so the preview and long facts
 // (a link's expiry, a destination path) use the room; the narrow switch above keeps its threshold.
 // The gallery's pane shows no preview, so there the share would only cost a column of tiles.
 const int paneWidth=compact_||gallery||filmMode_?inspectorWidth:qBound(inspectorWidth,split_->width()*Ui::Metric::historyDetailsShare/100,qMax(inspectorWidth,Ui::scaled(Ui::Metric::historyDetailsMaximum)));if((!compact_&&!detailsFromGallery_)||(!selected&&!restoringSelection_))detailsOpen_=false;
 const bool details=compact_&&detailsOpen_,back=detailsOpen_&&compact_;detailsClose_->setVisible(true);split_->setOrientation(Qt::Horizontal);
 inspectorScroll_->setMinimumWidth(compact_||details?0:paneWidth);inspectorScroll_->setMaximumWidth(compact_||details?QWIDGETSIZE_MAX:paneWidth);
 // The pane's width now follows the window, so give the splitter its new share: otherwise a window
 // made narrower keeps the wider slot, leaving a strip beside the pane and squeezing the list.
 if(!compact_&&!details&&!inspectorScroll_->isHidden()){const auto sizes=split_->sizes();const int at=split_->indexOf(inspectorScroll_);if(at>=0&&at<sizes.size()&&sizes[at]!=paneWidth){int other=0;for(int i=0;i<sizes.size();++i)if(i!=at)other+=sizes[i];auto updated=sizes;updated[at]=paneWidth;for(int i=0;i<updated.size();++i)if(i!=at)updated[i]=qMax(0,other+sizes[at]-paneWidth);split_->setSizes(updated);}}inspectorScroll_->setMaximumHeight(QWIDGETSIZE_MAX);
 // Spend the viewport left after the measured title, outcome and actions on the image.
 auto* inspect=singleInspector_->layout();
 const int margin=space(Theme::silver()?Space::xl:Space::l);
 const int gap=space(Theme::silver()&&filmMode_?Space::m:Space::s);
 inspect->setContentsMargins(margin,margin,margin,margin);
 inspect->setSpacing(gap);
 // The details' own scroll bar takes part of the pane when it shows: size the text and preview for the
 // room left beside it, so nothing is cut off (#2258).
 // (an overlay scroll bar that floats over the content takes no room).
 const int scrollBar=inspectorScroll_->style()->styleHint(QStyle::SH_ScrollBar_Transient,nullptr,inspectorScroll_->verticalScrollBar())?0:inspectorScroll_->style()->pixelMetric(QStyle::PM_ScrollBarExtent,nullptr,inspectorScroll_->verticalScrollBar());
 const int textWidth=qMax(1,(compact_?split_->width():paneWidth)-scrollBar-2*margin);int facts=2*margin,below=0;bool past=false;
 for(int i=0;i<inspect->count();++i){auto* item=inspect->itemAt(i);if(item->widget()==preview_||item->isEmpty())continue;const int height=(item->hasHeightForWidth()?item->heightForWidth(textWidth):item->sizeHint().height())+gap;(past?below:facts)+=height;if(item->layout()==actions_)past=true;}
 const int viewport=inspectorScroll_->isVisible()?inspectorScroll_->viewport()->height():split_->height(),previewHeight=qBound(48,viewport-facts,180);
 // A wider pane's preview grows with it, while the file's facts below still fit when the pane can hold
 // them. In Silver the actions and file details have priority over preview size.
 const int floor=Theme::silver()?112:180;
 const int previewCap=qMax(Theme::silver()?floor:260,qMin(textWidth*3/4,viewport-facts-below));const bool ready=!static_cast<HistoryPreview*>(preview_)->image.isNull();preview_->setMinimumHeight(compact_?previewHeight:floor);preview_->setMaximumHeight(compact_?previewHeight:previewCap);static_cast<HistoryPreview*>(preview_)->setThumbnail(compact_&&previewHeight<120);
 const auto* picture=static_cast<HistoryPreview*>(preview_);preview_->setMinimumWidth(0);preview_->setMaximumWidth(QWIDGETSIZE_MAX);inspect->setAlignment(preview_,{});if(ready&&!picture->thumbnail){const int inset=2*preview_->margin(),height=compact_?previewHeight:qBound(floor,viewport-facts,previewCap);const auto fitted=picture->image.size().scaled(QSize(qMax(1,textWidth-inset),height-inset),Qt::KeepAspectRatio).expandedTo(QSize(1,1));preview_->setFixedSize(fitted+QSize(inset,inset));inspect->setAlignment(preview_,Qt::AlignLeft);}
 // Centred at a natural size, but never taller than the viewport left after the title, outcome and actions.
 if(compact_&&ready&&!picture->thumbnail){const int inset=2*preview_->margin(),side=qMax(1,std::min({textWidth-inset,picture->image.width(),Ui::scaled(480)})),height=qMax(1,qMin(Ui::scaled(480),qMax(48,viewport-facts))-inset);const auto fitted=picture->image.size().scaled(QSize(side,height),Qt::KeepAspectRatio).expandedTo(QSize(1,1));preview_->setFixedSize(fitted+QSize(inset,inset));inspect->setAlignment(preview_,Qt::AlignHCenter);}
 const bool missing=previewErrors_.value(currentDetail_.value("id").toString()).code=="preview_source_missing",galleryCard=gallery&&detailsOpen_&&!compact_&&single&&table_->isVisibleTo(this)&&table_->viewport()->rect().intersects(table_->visualRect(table_->currentIndex()));
 static_cast<HistoryPreview*>(preview_)->updateExpand();preview_->setVisible(!filmMode_&&!missing&&!galleryCard&&!HistoryModel::isPage(currentDetail_)&&(ready||(!currentDetail_.isEmpty()&&(currentDetail_.value("category")=="images"||video(currentDetail_))))&&previewErrors_.value(currentDetail_.value("id").toString()).code!="preview_unsupported");
 // Hide the old navigation before showing its replacement; Qt otherwise grows the window briefly.
 split_->setStretchFactor(0,1);split_->setStretchFactor(1,0);detailsBack_->setText(detailsFromGallery_?strings::history::window::back_to_gallery():strings::history::window::back_to_list());detailsBack_->setToolTip(detailsFromGallery_?strings::history::window::back_to_gallery_esc():strings::history::window::back_to_list_esc());if(!back)detailsBack_->hide();if(back)detailsBack_->show();
 const bool showingFilm=filmMode_&&!model_->busy()&&model_->rowCount()>0;
 if(Theme::silver()&&(!showingFilm||details))status_->setProperty("feedbackArea",QRect{});
 const bool initialFocus=showingFilm&&strip_->isHidden()&&isVisible()&&!window()->focusWidget();
 list_->setVisible(!details&&!showingFilm);stage_->setVisible(showingFilm);strip_->setVisible(showingFilm);
 if(initialFocus)strip_->setFocus(Qt::OtherFocusReason);
 updateStage();
 auto* listColumn=findChild<QWidget*>("historyListColumn");
 const bool wasDetails=listColumn->isHidden();
 listColumn->setVisible(!details);
 // The wide list shows details whenever they are wanted and something is selected;
 // the gallery and the compact window open them on request.
 const bool shown=selected>0&&(compact_?details:gallery?detailsOpen_:detailsWanted_);
 inspectorScroll_->setVisible(shown);singleInspector_->setVisible(single);selectionInspector_->setVisible(selected>1);
 if(auto* escape=findChild<QAction*>("historyDetailsEscape"))escape->setEnabled((enlargedStage_&&!enlargedStage_->isHidden())||shown||selected>1||(expandedPreview_&&expandedPreview_->isVisible()));
 {const bool on=selected>0&&(gallery||compact_)?shown:detailsWanted_;const QSignalBlocker block(detailsToggle_);detailsToggle_->setChecked(on);
  const auto name=selected>0?QString(shown?strings::history::window::hide_details():strings::history::window::show_details()):QString(detailsWanted_?strings::history::window::details_open_when_you_select():strings::history::window::details_stay_closed());
  detailsToggle_->setAccessibleName(name);detailsToggle_->setToolTip(selected>0?(shown?strings::history::window::hide_details_esc():strings::history::window::show_details_enter()):name);}
 // Opened over the list, the inspector takes the whole width; the split's
 // inspector maximum bounds it again once both panes fit.
 if(details&&!wasDetails)split_->setSizes({0,qMax(1,split_->width())});else if(wasDetails&&!details)split_->setSizes({qMax(1,split_->width()-Ui::scaled(320)),Ui::scaled(320)});
 updateSelectionBar();static_cast<HistoryDelegate*>(table_->itemDelegate())->updateMore();table_->viewport()->update();}
void HistoryWindow::openSelectedDetails(){if(model_->busy())return;const bool gallery=grid_->isChecked();
 // In the wide list details are a standing choice: asking for them turns it back on.
 if(!gallery&&!compact_){setDetailsWanted(true);return;}
 if(detailsOpen_)return;if(!detailsOpen_){if(gallery)galleryScroll_=table_->verticalScrollBar()->value();else listScroll_=table_->verticalScrollBar()->value();}detailsFromGallery_=gallery;setDetailsOpen(true);}
void HistoryWindow::setDetailsOpen(bool open){
 const bool wasOpen=detailsOpen_,gallery=detailsFromGallery_;detailsOpen_=open&&(compact_||gallery)&&!table_->selectionModel()->selectedRows().isEmpty();
 if(!open)detailsFromGallery_=false;updateInspectorLayout();
 const auto closer=[this]{return compact_?static_cast<QWidget*>(detailsBack_):table_->selectionModel()->selectedRows().size()>1?static_cast<QWidget*>(selectionDetailsClose_):detailsClose_;};
 if(detailsOpen_){inspectorScroll_->verticalScrollBar()->setValue(0);closer()->setFocus(Qt::OtherFocusReason);QTimer::singleShot(0,this,[this,closer]{if(detailsOpen_)closer()->setFocus(Qt::OtherFocusReason);});}else if(wasOpen){table_->doItemsLayout();table_->verticalScrollBar()->setValue(gallery?galleryScroll_:listScroll_);(filmMode_?static_cast<QListView*>(strip_):table_)->setFocus(Qt::OtherFocusReason);QTimer::singleShot(0,this,[this,gallery]{table_->verticalScrollBar()->setValue(gallery?galleryScroll_:listScroll_);});}emit viewStateChanged();
}
void HistoryWindow::updateFooterLayout(){
 if(!footerRow_||!columns_)return;
 // All History tools remain in this toolbar at every size; only its own
 // rows reflow. The rail keeps navigation and the compact result count.
 const bool docked=filmMode_||Theme::silver();
 const bool dense=Ui::scaled(100)<=150&&height()<600;auto* header=findChild<QWidget*>("historyCompactControls");
 if(statusNote()==StatusNote::Instruction)status_->hide();
 auto* sidebar=findChild<QWidget*>("historySidebar");auto* rail=qobject_cast<QVBoxLayout*>(sidebar->layout());auto* box=qobject_cast<QVBoxLayout*>(footerBar_->layout());auto* tools=qobject_cast<QGridLayout*>(header->layout());
 setProperty("denseHistory",dense);categories_->setProperty("denseHistory",dense);rail->setContentsMargins(space(Space::l),dense?space(Space::s):space(Space::l),space(Space::l),space(Space::l));box->setContentsMargins(space(Space::l),space(Space::s),space(Space::l),space(Space::s));footerBar_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Maximum);
 tools->setContentsMargins(docked?space(Space::m):space(Space::xxl),docked?space(Space::s):Ui::pageHeaderTop(),space(Space::l),dense?(Ui::scaled(100)>125?0:space(Space::xs)):space(Space::s));tools->setHorizontalSpacing(space(docked?Space::s:Space::l));tools->setVerticalSpacing(dense&&Ui::scaled(100)>125?0:space(Space::xs));
 auto* search=findChild<QLineEdit*>("historySearch");auto* views=findChild<QWidget*>("historyViewMode");auto* management=findChild<QToolButton*>("historyManagementExpanded");views->setFixedWidth(views->sizeHint().width());
 // The search minimum is set once, after the fit: a transient 180 px floor would clamp
 // the search past its grid cell if the grid applied geometry during this pass.
 heading_->setMinimumWidth(0);int searchMinimum=180;
 const int gap=qMax(0,tools->horizontalSpacing()),available=header->width()-tools->contentsMargins().left()-tools->contentsMargins().right();
 // A narrow header (the compact window) takes the 20 px heading and drops Manage's word for ⋯.
 const bool narrow=header->width()<Ui::scaled(900);if(heading_->property("compactHeading").toBool()!=narrow){heading_->setProperty("compactHeading",narrow);Ui::role(heading_,"title");}
 {const bool words=!narrow;management->setToolButtonStyle(words?Qt::ToolButtonTextOnly:Qt::ToolButtonIconOnly);management->setProperty("noChevron",!words);management->setIconSize(QSize(Ui::scaled(Ui::Metric::icon),Ui::scaled(Ui::Metric::icon)));}
 QList<QWidget*> controls{filtersToggle_,views,detailsToggle_,management};
 const auto controlWidth=[&]{int width=0;for(auto* control:controls)width+=qMax(control->minimumWidth(),control->sizeHint().width());return width;};
 // Filter keeps its word while the heading still fits beside the tools; then it keeps its glyph and chevron.
 filtersToggle_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);count_->setMinimumWidth(0);
 const auto tight=[&]{return available<180+controlWidth()+int(controls.size())*gap+findChild<QWidget*>("historyHeadingGroup")->minimumSizeHint().width()+space(Space::l);};
 if(Theme::silver()){
  const auto failed=model_->categoryTotals()["failed"].toInteger();
  failedShortcut_->setText(strings::history::window::failed_shortcut(QLocale().toString(failed)));
  failedShortcut_->setVisible(failed>0&&categories_->currentRow()!=5&&available>Ui::scaled(740));
 }
 if(tight())filtersToggle_->setToolButtonStyle(Qt::ToolButtonIconOnly);
 // An extra shortcut must not push the whole toolbar onto a second line.
 if(Theme::silver()&&tight())failedShortcut_->hide();
 const int required=180+controlWidth()+int(controls.size())*gap;
 const bool details=compact_&&detailsOpen_,selecting=selectionHeader()&&!details,wrap=!selecting&&required>available;auto* heading=findChild<QWidget*>("historyHeadingGroup");
 // The count note gives way before the heading takes a row of its own: it elides in what is left, never below
 // an ellipsis, and the whole heading group carries its text as a tooltip.
 const int ellipsis=docked?0:heading->layout()->spacing()+count_->fontMetrics().horizontalAdvance(QChar(0x2026))+2;
 count_->setVisible(!docked||(available>Ui::scaled(760)&&failedShortcut_->isHidden()));
 const bool headingRow=!selecting&&available<required+(Theme::silver()?heading->minimumSizeHint().width():heading_->minimumSizeHint().width())+ellipsis+space(Space::l),noteElides=!headingRow&&available<required+heading->minimumSizeHint().width()+space(Space::l);if(noteElides&&!docked)count_->setMinimumWidth(ellipsis-heading->layout()->spacing());const int toolRow=headingRow&&!details?1:0;
 // A heading on its own row needs room for its text, rather than a control target.
 heading->setFixedHeight(headingRow?qMax(Ui::Metric::control,heading->layout()->totalMinimumSize().height()):Ui::scaled(Ui::Metric::control));
 while(auto* item=tools->takeAt(0))delete item;for(int i=0;i<7;++i)tools->setColumnStretch(i,0);
 heading->setVisible(!details&&!selecting);detailsBack_->setVisible(details);views->setVisible(!details);detailsToggle_->setVisible(!details);search->setVisible(!details&&!selecting);filtersToggle_->setVisible(!details&&!selecting);management->setVisible(!details&&!selecting);
 tools->setContentsMargins(space(docked?Space::m:details?Space::l:Space::xxl),docked?space(Space::m):Ui::pageHeaderTop(),space(Space::l),tools->contentsMargins().bottom());header->parentWidget()->setProperty("inspector",details);header->parentWidget()->update();
 if(filterChips_)filterChips_->setVisible(!details&&!selecting&&!filterEntries().isEmpty());
 int column=0;
 if(selecting){tools->addWidget(selectionBar_,0,column);tools->setColumnStretch(column++,1);for(auto* control:{views,static_cast<QWidget*>(detailsToggle_)})tools->addWidget(control,0,column++);}
 else{
 if(details)tools->addWidget(detailsBack_,0,column++,Qt::AlignLeft);else if(headingRow)tools->addWidget(heading,0,0,1,6);else tools->addWidget(heading,0,column++);
 if(wrap){int row=toolRow+1,used=0,columns=0;column=0;for(auto* control:controls){if(control->isHidden())continue;const int width=qMax(control->minimumWidth(),control->sizeHint().width()),before=column?gap:0;if(column&&used+before+width>available){++row;column=0;used=0;}tools->addWidget(control,row,column++,Qt::AlignLeft);columns=qMax(columns,column);used+=(used?gap:0)+width;}column=qMax(1,columns);tools->addWidget(search,toolRow,0,1,column);tools->setColumnStretch(column-1,1);}
 else{tools->addWidget(search,toolRow,column);tools->setColumnStretch(column++,1);int others=0;for(auto* control:controls)if(!control->isHidden()){tools->addWidget(control,toolRow,column++);others+=qMax(control->minimumWidth(),control->sizeHint().width());}
  // A heading beside search keeps its words: search gives way down to its placeholder first.
  if(!headingRow&&!details){const int full=heading_->sizeHint().width(),extra=noteElides?ellipsis:heading->sizeHint().width()-full,room=available-others-(column-1)*tools->horizontalSpacing()-extra;if(room-full<180){const int floor=qMin(180,search->fontMetrics().horizontalAdvance(search->placeholderText())+Ui::scaled(24));searchMinimum=qMax(floor,room-full);heading_->setMinimumWidth(qMax(0,qMin(full,room-searchMinimum)));}}}
 }
 search->setMinimumWidth(searchMinimum);
 // Empty spanned columns still consume spacing in QGridLayout.
 if(headingRow&&!details&&!selecting){tools->removeWidget(heading);tools->addWidget(heading,0,0,1,column);}header->show();header->setProperty("wrapped",wrap);
 columns_->hide();
 footerRow_->setVisible(pageCount()>1);
 auto* navigation=findChild<QWidget*>("historyNavigation");int categoryHeight=0;QStyleOptionViewItem option;option.initFrom(categories_);option.widget=categories_;option.rect=categories_->viewport()->rect();for(int i=0;i<categories_->count();++i)categoryHeight+=categories_->itemDelegate()->sizeHint(option,categories_->model()->index(i,0)).height();categories_->setFixedHeight(categoryHeight+4);categories_->doItemsLayout();
 navigation->layout()->invalidate();navigation->setMinimumHeight(navigation->layout()->minimumSize().height());
 footerBar_->setVisible((!Theme::silver()&&(!status_->isHidden()||!errorNotice_->isHidden()||!savedCopy_->isHidden()))||(selectionBar_->parentWidget()==footerBar_&&!selectionBar_->isHidden()));columns_->update();
}
// "236 items", "12 of 168 items" while a search or filter narrows the category,
// blank while the query loads; never 0 for a total that is not known.
QString HistoryWindow::countNote()const{
 if(model_->busy())return {};const auto& q=model_->query();const auto total=model_->total();
 // Include cancelled only shows rows; it narrows nothing the count counts (S13).
 const bool narrowed=!q.search.isEmpty()||activeFilters().size()>(showCancelled_&&showCancelled_->isChecked()?1:0);const auto items=[](qint64 count){return strings::history::window::items(count);};
 if(!narrowed)return items(total+model_->noFileRows());
 const int row=categories_->currentRow();const QString key=row==5?QString("failed"):row==1?QString("images"):row==2?QString("videos"):row==3?QString("text+other"):QString("all");
 const auto totals=model_->categoryTotals();if(!totals.contains(key))return strings::history::window::matching_items(total);
 return strings::history::window::count_of_total(QLocale().toString(total), items(totals[key].toInteger()));
}
void HistoryWindow::updateCountNote(){const auto note=countNote();count_->setText(note);count_->setToolTip(note);count_->parentWidget()->setToolTip(note);count_->setAccessibleName(note.isEmpty()?strings::history::window::counting_items():note);}
int HistoryWindow::pageCount()const{const int limit=qMax(1,model_->query().limit);return pagerTotal_>0?int((pagerTotal_+limit-1)/limit):0;}
// Page position from the query's offset and the files it returned, not from rows. Rows that stored no file sit on
// the first page above its files, so the item numbers and the total count them, as All items does; pages stay by files.
QJsonObject HistoryWindow::pageState()const{
 const auto& q=model_->query();const int limit=qMax(1,q.limit),files=model_->filesReturned();const qint64 extra=model_->noFileRows();
 const qint64 first=q.offset>0?q.offset+extra+1:(files+extra?1:0),last=q.offset+extra+files;
 return {{"page",q.offset/limit+1},{"pageCount",pageCount()},{"firstItem",double(first)},{"lastItem",double(last)},{"total",double((model_->busy()?pagerTotal_:model_->total())+extra)},{"limit",limit},{"offset",q.offset},{"loading",model_->busy()}};
}
void HistoryWindow::updatePager(){
 if(!footerRow_)return;if(!model_->busy())pagerTotal_=int(qMin<qint64>(model_->total(),INT_MAX));
 auto* previous=findChild<QPushButton*>("historyPrevious");auto* next=findChild<QPushButton*>("historyNext");const auto& q=model_->query();const int pages=pageCount(),page=q.offset/qMax(1,q.limit)+1;
 const bool loading=model_->busy();previous->setEnabled(!loading&&q.offset>0);next->setEnabled(!loading&&page<pages);
 // #2179: "Page N of M" read like a put.gd page; the pager says which items show.
 const auto position=pageState();
 const auto plain=loading||position["lastItem"].toInteger()<position["firstItem"].toInteger()||!position["firstItem"].toInteger()?QString{}:strings::history::window::page_range(QLocale().toString(position["firstItem"].toInteger()),QLocale().toString(position["lastItem"].toInteger()),QLocale().toString(position["total"].toInteger()));
 pagePosition_->setText(plain.toHtmlEscaped());
 pagePosition_->setAccessibleName(plain);pagePosition_->setToolTip(plain);footerRow_->setVisible(pages>1);
}
void HistoryWindow::goToPage(int page){
 if(model_->busy())return;auto q=model_->query();const int limit=qMax(1,q.limit),last=qMax(1,pageCount());page=qBound(1,page,last);if((page-1)*limit==q.offset)return;
 // Changing page starts at the top of the new page; the list keeps the keyboard.
 const bool focus=table_->hasFocus()||(QApplication::focusWidget()&&QApplication::focusWidget()->objectName().startsWith("historyPrevious"))||(QApplication::focusWidget()&&QApplication::focusWidget()->objectName()=="historyNext");
 q.offset=(page-1)*limit;listScroll_=galleryScroll_=0;model_->setQuery(q);table_->scrollToTop();if(focus)(filmMode_?static_cast<QListView*>(strip_):table_)->setFocus(Qt::OtherFocusReason);emit viewStateChanged();
}
// Unfiltered totals per category; Failed uploads in the error colour and only when there are some.
void HistoryWindow::updateCategoryCounts(){
 const auto totals=model_->categoryTotals();
 if(Theme::silver())updateFooterLayout();
 for(int row=0;row<categories_->count();++row){auto* item=categories_->item(row);if(item->flags()==Qt::NoItemFlags)continue;const auto category=row==5?QString("failed"):item->data(Qt::UserRole).toString().isEmpty()?QString("all"):item->data(Qt::UserRole).toString();
  const auto value=totals.value(category);const qint64 count=value.isDouble()?value.toInteger()+(category=="all"?model_->allNoFileRows():0):-1;const bool failed=row==5;
  item->setData(Ui::NavigationDelegate::TrailingRole,count<0||(failed&&count==0)?QString{}:QLocale().toString(count));item->setData(Ui::NavigationDelegate::TrailingDangerRole,failed);
  item->setData(Qt::AccessibleDescriptionRole,count<0?QString{}:strings::history::window::items(count));}
}
void HistoryWindow::setDetailsWanted(bool wanted){
 const bool changed=detailsWanted_!=wanted;detailsWanted_=wanted;updateInspectorLayout();
 // Closing keeps the selection and returns to the list where it was.
 if(!wanted&&changed){(filmMode_?static_cast<QListView*>(strip_):table_)->setFocus(Qt::OtherFocusReason);QTimer::singleShot(0,this,[this]{if(table_->currentIndex().isValid())(filmMode_?static_cast<QListView*>(strip_):table_)->scrollTo(table_->currentIndex());});}
 if(changed)emit viewStateChanged();
}
bool HistoryWindow::paneVisible()const{return inspectorScroll_&&!inspectorScroll_->isHidden();}
void HistoryWindow::closeDetails(){if(!grid_->isChecked()&&!compact_)setDetailsWanted(false);else setDetailsOpen(false);}
void HistoryWindow::toggleDetails(){
 const bool overlay=grid_->isChecked()||compact_;const bool selected=!table_->selectionModel()->selectedRows().isEmpty();
 if(overlay&&selected){if(paneVisible())setDetailsOpen(false);else openSelectedDetails();}else setDetailsWanted(!detailsWanted_);
}
bool HistoryWindow::selectionHeader()const{
 // A query hides the pane while it loads and restores the selection. The selection
 // bar never replaces search while the user types in it, or the field would be
 // hidden mid-word and later keys sent elsewhere; it waits until search gives up
 // the keyboard. In the wide list the pane's own rule decides, not its momentary
 // visibility, so the header does not flicker during that reload either.
 if(const auto* search=findChild<QLineEdit*>("historySearch");search&&search->hasFocus())return false;
 const bool pane=grid_->isChecked()||compact_?paneVisible():detailsWanted_;
 return table_->selectionModel()->selectedRows().size()>1&&!pane;
}
QList<HistoryWindow::FilterEntry> HistoryWindow::filterEntries()const{
 const auto& q=model_->query();QList<FilterEntry> entries;
 const auto choice=[this](const char* name,const QString& value){const auto* combo=findChild<QComboBox*>(name);const int index=combo?combo->findData(value):-1;return index>=0?combo->itemText(index):value;};
 const auto date=[](const QString& value){const auto day=value.contains('T')?QDateTime::fromString(value,Qt::ISODateWithMs).toLocalTime().date():QDate::fromString(value,Qt::ISODate);return day.isValid()?QLocale().toString(day,"MMMM d, yyyy"):value;};
 if(!q.from.isEmpty())entries.append({"from",strings::history::window::from(),date(q.from)});if(!q.to.isEmpty())entries.append({"to",strings::history::window::through(),date(q.to)});
 if(!q.profileId.isEmpty())entries.append({"profileId",strings::history::window::destination(),choice("historyChoiceprofileId",q.profileId)});
 if(!q.uploadStatus.isEmpty()&&!(categories_->currentRow()==5&&q.uploadStatus=="failed"))entries.append({"uploadStatus",strings::history::window::upload_state(),choice("historyChoiceuploadStatus",q.uploadStatus)});
 if(!q.localStatus.isEmpty())entries.append({"localStatus",strings::history::window::local_copy(),choice("historyChoicelocalStatus",q.localStatus)});
 if(!q.remoteStatus.isEmpty()){if(QStringList{"available","deleted","needs_attention"}.contains(q.remoteStatus))entries.append({"remoteStatus",strings::history::window::remote_file_state(),choice("historyRemoteState",q.remoteStatus)});else entries.append({"exactRemoteStatus",strings::history::window::exact_remote_state(),choice("historyChoiceremoteStatus",q.remoteStatus)});}
 if(!q.mime.isEmpty())entries.append({"mime",strings::history::window::file_type(),q.mime});
 if(showCancelled_->isChecked())entries.append(FilterEntry{"includeCanceled",strings::history::window::include_cancelled(),{}});
 return entries;
}
// An agent's or a chip's change to one filter, applied as its control would.
void HistoryWindow::setFilter(const QString& key,const QString& value){
 if(key=="includeCanceled"){showCancelled_->setChecked(!value.isEmpty()&&value!="false");return;}
 const auto field=key=="exactRemoteStatus"?QString("remoteStatus"):key;auto* raw=findChild<QLineEdit*>("historyFilter"+field);if(!raw)return;
 auto text=value;if((field=="from"||field=="to")&&QDate::fromString(value,Qt::ISODate).isValid()&&!value.contains('T'))text=QDateTime(QDate::fromString(value,Qt::ISODate),field=="to"?QTime(23,59,59,999):QTime(0,0)).toUTC().toString(Qt::ISODateWithMs);
 raw->setText(text);applyFilters();
}
void HistoryWindow::updateFilterChips(){
 auto* row=static_cast<HistoryChipRow*>(filterChips_);if(!row)return;const auto entries=filterEntries();
 QStringList signature;for(const auto& entry:entries)signature<<entry.key+'='+entry.value;if(row->property("chips").toStringList()==signature&&!entries.isEmpty()==!row->isHidden())return;row->setProperty("chips",signature);
 for(auto* child:row->children())if(auto* old=dynamic_cast<HistoryFilterChip*>(child)){old->hide();old->deleteLater();}
 auto* more=row->findChild<QToolButton*>("historyFilterChipsMore");if(!more){more=Ui::toolButton(strings::history::window::n1_more(),{},"secondary",row);more->setObjectName("historyFilterChipsMore");more->setToolTip(strings::history::window::show_all_filters());more->setFixedHeight(Ui::scaled(Ui::Metric::control));connect(more,&QToolButton::clicked,this,[this]{allFilters_->setChecked(true);});}
 if(clearFilters_->parentWidget()!=row){clearFilters_->setParent(row);clearFilters_->setFixedHeight(Ui::scaled(Ui::Metric::control));}
 QList<QWidget*> chips;
 for(const auto& entry:entries){auto* chip=new HistoryFilterChip(entry.label,entry.value,row);chip->setObjectName("historyFilterChip"+entry.key);chip->edit->setObjectName("historyFilterChipEdit"+entry.key);chip->remove->setObjectName("historyFilterChipRemove"+entry.key);
  chip->edit->setAccessibleName(entry.value.isEmpty()?strings::history::window::edit_filter(entry.label):strings::history::window::edit_filter_value(entry.label,entry.value));chip->edit->setToolTip(entry.key=="includeCanceled"?strings::history::window::show_all_filters():strings::history::window::change_filter());
  const auto name=filterName(entry.key);chip->remove->setAccessibleName(entry.value.isEmpty()?strings::history::window::remove_filter(name):strings::history::window::remove_filter_value(name,entry.value));chip->remove->setToolTip(chip->remove->accessibleName());
  connect(chip->edit,&QToolButton::clicked,this,[this,key=entry.key,chip]{if(key=="includeCanceled"||!editFilter_)allFilters_->setChecked(true);else editFilter_(key,chip);});
  connect(chip->remove,&QToolButton::clicked,this,[this,key=entry.key]{QTimer::singleShot(0,this,[this,key]{setFilter(key,{});if(clearFilters_->isVisible())clearFilters_->setFocus(Qt::OtherFocusReason);});});
  chip->show();chips.append(chip);}
 row->setItems(chips,more,entries.isEmpty()?nullptr:clearFilters_);clearFilters_->setVisible(!entries.isEmpty());row->setVisible(!entries.isEmpty()&&!selectionHeader());
}
void HistoryWindow::updateMultiSummary(){
 const auto rows=table_->selectionModel()->selectedRows();qint64 bytes=0;QStringList destinations;QMap<QString,int> states;const auto files=selectedFiles();
 for(const auto& file:files){bytes+=file["bytes"].toInteger();const auto destination=destinationLabel(file);if(!destinations.contains(destination))destinations.append(destination);++states[file["uploadStatus"].toString()];}
 for(const auto& index:rows){const auto group=model_->record(index.row());if(group["records"].toArray().isEmpty())++states[group["uploadStatus"].toString().isEmpty()?group["operation"].toObject()["phase"].toString():group["uploadStatus"].toString()];}
 destinations.sort();QStringList tally;QJsonObject counts;const auto* choices=findChild<QComboBox*>("historyChoiceuploadStatus");
 for(auto it=states.cbegin();it!=states.cend();++it){const int choice=choices->findData(it.key());const auto name=choice>=0?choices->itemText(choice):it.key().isEmpty()?strings::history::window::not_recorded():it.key();tally.append(strings::history::window::field(name,QString::number(it.value())));counts[it.key()]=it.value();}
 selectionSummaryState_={{"items",rows.size()},{"files",files.size()},{"bytes",double(bytes)},{"destinations",QJsonArray::fromStringList(destinations)},{"uploadStates",counts}};
 const bool same=rows.size()==files.size();findChild<QLabel*>("historySelectionTitle")->setText(same?strings::history::window::selected_files(files.size()):strings::history::window::selected_items_title());
 QList<std::pair<QString,QString>> fields;if(!same){fields.append({strings::history::window::items_field(),QString::number(rows.size())});fields.append({strings::history::window::files(),QString::number(files.size())});}fields.append({strings::history::window::total_size(),HistoryModel::fileSize(bytes)});fields.append({strings::history::window::destinations(),destinations.isEmpty()?strings::history::window::no_stored_files():destinations.join("\n")});fields.append({strings::history::window::upload_states(),tally.join("\n")});static_cast<HistorySummary*>(selectionSummary_)->setFields(fields);
}
void HistoryWindow::prepareCancelAll(){
 QStringList ids;for(const auto& value:model_->activeOperations()){const auto id=value.toObject()["id"].toString();if(!id.isEmpty()&&!ids.contains(id))ids.append(id);}confirmUploads(ids);
}
void HistoryWindow::showFailedUploads(){clearFilters(true);categories_->setCurrentRow(5);}
void HistoryWindow::confirmUploads(const QStringList& ids){
 if(cancelAllConfirmation_&&cancelAllConfirmation_->isVisible()){cancelAllConfirmation_->raise();return;}cancelAllIds_=ids;cancelAllIds_.removeAll(QString{});cancelAllIds_.removeDuplicates();if(cancelAllIds_.isEmpty())return;
 const auto count=cancelAllIds_.size();
 auto* dialog=Ui::confirm(this,strings::history::window::cancel_all_uploads_topic(),strings::history::window::cancel_count_active_uploads_stops(count),strings::history::window::cancel_count_uploads(count),strings::history::window::keep_uploading(),true);
 cancelAllConfirmation_=dialog;dialog->setAttribute(Qt::WA_DeleteOnClose);dialog->setObjectName("historyCancelAllConfirmation");
 auto* keep=dialog->button(QMessageBox::Cancel);keep->setObjectName("historyKeepUploading");dialog->button(QMessageBox::Yes)->setObjectName("historyConfirmCancelAll");
 // The uploads that were running when it opened; newer ones keep running.
 connect(dialog,&QDialog::finished,this,[this](int result){const auto ids=std::exchange(cancelAllIds_,{});if(result==QMessageBox::Yes&&!ids.isEmpty())cancelUploads(ids);emit viewStateChanged();});
 dialog->open();keep->setFocus();emit viewStateChanged();
}
void HistoryWindow::confirmCancelAll(){
 // Cancel N uploads, as a person presses it: the confirmation's finished handler cancels them.
 if(auto* box=qobject_cast<QMessageBox*>(cancelAllConfirmation_.data());box&&box->isVisible()&&!cancelAllIds_.isEmpty())box->button(QMessageBox::Yes)->click();
}
void HistoryWindow::cancelUploads(const QStringList& ids){
 // An upload that finished after the dialog opened answers operation_inactive: it is
 // not a failure, and History shows it finished. Only real cancellations are counted.
 auto remaining=std::make_shared<int>(ids.size());auto requested=std::make_shared<int>(0);auto failures=std::make_shared<QStringList>();auto recorded=std::make_shared<QString>();for(const auto& id:ids)session_.request("operation.cancel",{{"id",id}},this,[g=QPointer<HistoryWindow>(this),remaining,requested,failures,recorded](Error e,QJsonObject){if(!e)++*requested;else if(e.code!="operation_inactive"){failures->append(e.message);if(recorded->isEmpty())*recorded=e.details["errorLogId"].toString();}if(--*remaining||!g)return;if(!failures->isEmpty())g->showError(strings::history::window::cancel_some_failed(failures->join(" ")),recorded->isEmpty()?QJsonObject{}:QJsonObject{{"id",*recorded}});else Ui::feedback(g->status_,*requested==0?strings::history::window::those_uploads_had_already_finished():strings::history::window::cancel_requested(*requested));g->refresh();});
}
void HistoryWindow::updateSelectionBar(){if(!selectionBar_)return;
 const int rows=table_->selectionModel()->selectedRows().size();const bool several=rows>1;
 const auto files=selectedFiles();const auto links=selectedLinkIds();const int missing=int(files.size()-links.size());
 selectionCount_->setText(strings::history::window::rows_selected(rows));selectionCount_->setAccessibleName(rows==files.size()?strings::history::window::selected_files(rows):strings::history::window::selected_items_files(rows,strings::history::window::files_chip(files.size())));
 // What the selection holds, from the same tallies the details pane shows.
 {QStringList note;if(files.size()!=rows)note<<strings::history::window::files_chip(files.size());note<<HistoryModel::fileSize(selectionSummaryState_["bytes"].toInteger());const auto states=selectionSummaryState_["uploadStates"].toObject();
  if(states.size()==1&&states.contains("uploaded"))note<<strings::history::window::all_uploaded();else if(!states.isEmpty()){QString tally;for(auto it=states.begin();it!=states.end();++it){const auto phrase=uploadTally(it.key(),it.value().toInt());tally=tally.isEmpty()?phrase:strings::history::window::comma_list(tally,phrase);}note<<tally;}
  if(!model_->query().search.isEmpty())note<<strings::history::window::in_results(model_->query().search);selectionNote_->setText(note.join(" · "));selectionNote_->setToolTip(note.join(" · "));}
 findChild<QAction*>("historyShowDetails")->setEnabled(rows>=1);copyLinks_->setVisible(several&&!links.isEmpty());{auto* markdown=findChild<QAction*>("historySelectionCopyMarkdown");markdown->setVisible(several&&!links.isEmpty());markdown->setText(strings::history::window::copy_links_markdown(links.size()));}copyLinks_->setText(strings::history::window::copy_links_count(links.size()));copyLinks_->setAccessibleName(copyLinks_->text());
 selectionLinkHint_->setText(rows==files.size()?strings::history::window::missing_links_items(missing):strings::history::window::missing_links_files(missing));selectionLinkHint_->setVisible(several&&!links.isEmpty()&&missing>0);
 const auto deletable=several?deletableIds():QStringList{};const int fileCount=several?int(files.size()):0;deleteSelected_->setVisible(!deletable.isEmpty());sharePage_->setVisible(several);
 deleteSelected_->setToolTip(deletable.size()==fileCount?strings::history::window::delete_selected(fileCount):strings::history::window::delete_some_selected(deletable.size(),fileCount));
 const bool inInspector=several&&!inspectorScroll_->isHidden();auto* more=findChild<QToolButton*>("historySelectionMore");auto* selectionHeading=qobject_cast<QHBoxLayout*>(selectionInspector_->layout()->itemAt(0)->layout());auto* bar=static_cast<QBoxLayout*>(selectionBar_->layout());
 if(inInspector){if(more->parentWidget()!=selectionInspector_)selectionHeading->insertWidget(1,more);}else if(more->parentWidget()!=selectionBar_)bar->insertWidget(bar->indexOf(selectionClear_),more);more->setVisible(several);
 // With the pane closed the bar takes the header's place (P7); with it open, the pane's.
 auto* header=findChild<QWidget*>("historyCompactControls");auto* owner=inInspector?selectionInspector_:header;
 if(selectionBar_->parentWidget()!=owner){if(inInspector)static_cast<QVBoxLayout*>(owner->layout())->insertWidget(2,selectionBar_);else selectionBar_->setParent(owner);}
 bar->setDirection(inInspector?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight);bar->setContentsMargins(0,0,0,0);bar->setSpacing(inInspector?space(Space::s):space(Space::m));
 updatePageActions();
 for(auto* button:{copyLinks_,sharePage_,deleteSelected_}){button->ensurePolished();button->setMinimumWidth(0);button->setMaximumWidth(QWIDGETSIZE_MAX);if(inInspector)button->setFixedWidth(qMax(button->sizeHint().width(),Ui::scaled(240)));bar->setAlignment(button,inInspector?Qt::AlignLeft:Qt::Alignment{});}
 for(int i=0;i<bar->count();++i)if(auto* spacer=bar->itemAt(i)->spacerItem()){spacer->changeSize(0,0,inInspector?QSizePolicy::Fixed:QSizePolicy::Expanding,QSizePolicy::Fixed);bar->setStretch(i,inInspector?0:1);}
 selectionBar_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Maximum);for(auto* widget:std::initializer_list<QWidget*>{selectionCount_,selectionNote_,selectionClear_})widget->setVisible(several&&!inInspector);
 // Too narrow for the bar's buttons: Delete folds into ⋯ first; Copy links stays longest.
 auto* foldedDelete=findChild<QAction*>("historySelectionMenuDelete");auto* foldedCopy=findChild<QAction*>("historySelectionMenuCopyLinks");auto* foldedShare=findChild<QAction*>("historySelectionMenuSharePage");foldedDelete->setVisible(false);foldedCopy->setVisible(false);foldedShare->setVisible(false);
 if(several&&!inInspector){const int available=header->width()-space(Space::xxl)-space(Space::l)-findChild<QWidget*>("historyViewMode")->sizeHint().width()-detailsToggle_->width()-3*space(Space::l);
  auto natural=[&]{int width=0;for(auto* widget:std::initializer_list<QWidget*>{selectionCount_,copyLinks_,selectionLinkHint_,sharePage_,deleteSelected_,more,selectionClear_})if(!widget->isHidden())width+=widget->sizeHint().width()+bar->spacing();return width+Ui::scaled(120);};
  if(!deleteSelected_->isHidden()&&natural()>available){deleteSelected_->hide();foldedDelete->setVisible(true);}
  if(!selectionLinkHint_->isHidden()&&natural()>available)selectionLinkHint_->hide();
  if(!sharePage_->isHidden()&&natural()>available){sharePage_->hide();foldedShare->setVisible(true);}
  if(!copyLinks_->isHidden()&&natural()>available){copyLinks_->hide();foldedCopy->setText(copyLinks_->text());foldedCopy->setVisible(true);}}
 bar->invalidate();selectionBar_->setAccessibleDescription(heading_->text()+(count_->text().isEmpty()?QString{}:" · "+count_->text()));selectionBar_->setVisible(several&&(inInspector||selectionHeader()));updateFooterLayout();updateFilterChips();table_->viewport()->update();}
bool HistoryWindow::eventFilter(QObject* object,QEvent* event){
 if(object==stage_&&Theme::silver()&&status_&&(event->type()==QEvent::Move||event->type()==QEvent::Resize||event->type()==QEvent::Show)){
  status_->setProperty("feedbackArea",QRect(stage_->mapTo(this,QPoint()),stage_->size()));
 }
 if(event->type()==QEvent::Resize&&object->objectName()=="historyCompactControls"&&(filmMode_||Theme::silver())&&static_cast<QResizeEvent*>(event)->oldSize().width()!=static_cast<QResizeEvent*>(event)->size().width())
  QTimer::singleShot(0,this,&HistoryWindow::updateFooterLayout);
 // The selection bar takes the header once search gives up the keyboard. A window
 // switch or a popup of its own leaves search in use.
 if(event->type()==QEvent::FocusOut&&object->objectName()=="historySearch"){const auto reason=static_cast<QFocusEvent*>(event)->reason();if(reason!=Qt::ActiveWindowFocusReason&&reason!=Qt::PopupFocusReason)QTimer::singleShot(0,this,&HistoryWindow::updateSelectionBar);}
 if(object==errorNotice_&&(event->type()==QEvent::HoverEnter||event->type()==QEvent::FocusIn))errorNoticeTimer_->stop();
 if(object==errorNotice_&&event->type()==QEvent::HoverLeave&&!errorNotice_->isHidden()&&(!Theme::silver()||errorNotice_->tone()!=Ui::Banner::Tone::Error))errorNoticeTimer_->start();
 if((object==status_||object==errorNotice_||object==savedCopy_)&&(event->type()==QEvent::ShowToParent||event->type()==QEvent::HideToParent||event->type()==QEvent::LayoutRequest))QTimer::singleShot(0,this,&HistoryWindow::updateFooterLayout);if(object==split_&&event->type()==QEvent::Resize){QTimer::singleShot(0,this,&HistoryWindow::updateInspectorLayout);if(fitFilters_)QTimer::singleShot(0,this,fitFilters_);}if(object->objectName()=="historyFiltersScroll"&&event->type()==QEvent::Resize&&fitFilters_)QTimer::singleShot(0,this,fitFilters_);return RetainedWindow::eventFilter(object,event);}
void HistoryWindow::resizeEvent(QResizeEvent* event){RetainedWindow::resizeEvent(event);updateInspectorLayout();if(fitFilters_)QTimer::singleShot(0,this,fitFilters_);if(activeBanner_)updateActivityLayout();}
// A journal whose recovery failed (a full disk, an I/O error) says so: the resident keeps retrying, and the window loads once it succeeds (#1576).
void HistoryWindow::refresh(){if(!session_.ready()){awaitingInitialization_=true;const auto error=session_.journalError();if(!error||error.code=="initializing")Ui::feedback(status_,strings::history::window::waiting_put_gd_to_finish());else Ui::feedback(status_,strings::history::window::couldnt_read_history(error.message,error.code),true);return;}model_->refresh();}
QList<QJsonObject> HistoryWindow::dragRows(int pressed)const{
 if(model_->busy())return {};auto rows=table_->selectionModel()->selectedRows();std::sort(rows.begin(),rows.end(),[](const QModelIndex& a,const QModelIndex& b){return a.row()<b.row();});
 if(pressed<0){const auto current=table_->currentIndex();pressed=current.isValid()&&rows.contains(current.siblingAtColumn(0))?current.row():rows.isEmpty()?-1:rows.first().row();}
 QList<QJsonObject> records;if(pressed<0||!rows.contains(model_->index(pressed)))return records;records.append(model_->record(pressed));for(const auto& index:std::as_const(rows))if(index.row()!=pressed)records.append(model_->record(index.row()));return records;
}
void HistoryWindow::dragOut(const QModelIndex& pressed){
 // A notice from the previous drag doesn't outlive the next one.
 if(!dragNotice_.isEmpty()&&!status_->isHidden()&&statusShows(status_,dragNotice_))Ui::feedback(status_,{});dragNotice_.clear();
 const auto payload=historydrag::build(dragRows(pressed.row()));
 // The row offered something when History loaded it; its local copy or link has gone since.
 if(payload.empty()){if(payload.reason=="nothing_to_drag")Ui::feedback(status_,dragNotice_=strings::history::window::nothing_to_drag_item_has());return;}
 auto* drag=new QDrag(table_);drag->setMimeData(historydrag::mimeData(payload,historydrag::portalAvailable()));
 const auto picture=historydrag::pixmap(payload,pressed.data(HistoryModel::ThumbnailRole).value<QImage>(),table_->devicePixelRatioF());
 drag->setPixmap(picture);drag->setHotSpot(historydrag::pixmapHotSpot());
 // Copy only: History's own file and link stay where they are whatever the target does.
 if(drag->exec(Qt::CopyAction,Qt::CopyAction)==Qt::IgnoreAction||!payload.leftOut)return;
 // Selected files that could not go the same way as the pressed one were left out: say which and why.
 Ui::feedback(status_,dragNotice_=historydrag::leftOutNotice(payload));
}
QStringList HistoryWindow::selectedIds()const{QStringList ids;for(auto index:table_->selectionModel()->selectedRows()){auto r=model_->record(index.row());const auto records=r["records"].toArray();if(records.isEmpty())ids.append("operation:"+r["operationId"].toString());else for(auto v:records)ids.append(v.toObject()["id"].toString());}return ids;}
QJsonObject HistoryWindow::selectedRecord()const{if(model_->busy())return {};const auto rows=table_->selectionModel()->selectedRows();if(rows.size()!=1)return {};const auto group=model_->record(rows.first().row());for(const auto& v:group["records"].toArray())if(v.toObject()["id"]==items_->currentData().toString())return v.toObject();return group["records"].toArray().isEmpty()?QJsonObject{}:group["records"].toArray().first().toObject();}
QList<QJsonObject> HistoryWindow::selectedFiles()const{if(model_->busy())return {};QList<QJsonObject> files;auto rows=table_->selectionModel()->selectedRows();std::sort(rows.begin(),rows.end(),[](const QModelIndex& a,const QModelIndex& b){return a.row()<b.row();});for(const auto& index:std::as_const(rows))for(const auto& v:model_->record(index.row())["records"].toArray())files.append(v.toObject());return files;}
QStringList HistoryWindow::deletableIds()const{QStringList ids;for(const auto& file:selectedFiles())if(HistoryModel::remoteDeletable(file))ids.append(file["id"].toString());return ids;}
QStringList HistoryWindow::selectedLinkIds()const{QStringList ids;for(const auto& file:selectedFiles())if(file["linkAvailable"].toBool()||file["linkRefreshable"].toBool())ids.append(file["id"].toString());return ids;}
bool HistoryWindow::selectionHasLinks()const{return !selectedLinkIds().isEmpty();}
void HistoryWindow::copySelectedLinks(const QString& format){
 const auto ids=selectedLinkIds();if(ids.isEmpty())return;
 const bool markdown=format=="markdown";
 session_.request("history.copyLinks",{{"ids",QJsonArray::fromStringList(ids)},{"format",format}},this,[g=QPointer<HistoryWindow>(this),count=ids.size(),markdown](Error e,QJsonObject){if(g)g->notify(e,markdown?strings::history::window::links_copied_markdown(count):strings::history::window::links_copied(count));});
}
// The applied query's advanced restrictions, by their field labels.
QStringList HistoryWindow::activeFilters()const{
 const auto& q=model_->query();QStringList active;
 struct Active{QString key,value,label;};
 for(const auto& [key,value,label]:QList<Active>{{"from",q.from,strings::history::window::from_date()},{"to",q.to,strings::history::window::to_date()},{"mime",q.mime,strings::history::window::file_type()},{"profileId",q.profileId,strings::history::window::destination()},{"uploadStatus",q.uploadStatus,strings::history::window::upload_state()},{"localStatus",q.localStatus,strings::history::window::local_copy_state()},{"remoteStatus",q.remoteStatus,strings::history::window::remote_deletion_state()}})
  if(!value.isEmpty()&&!(key=="uploadStatus"&&categories_->currentRow()==5&&value=="failed")){QString text=value;
   if(QStringList{"profileId","uploadStatus","localStatus","remoteStatus"}.contains(key)){const auto* combo=key=="remoteStatus"&&QStringList{"available","deleted","needs_attention"}.contains(value)?findChild<QComboBox*>("historyRemoteState"):findChild<QComboBox*>("historyChoice"+key);const int index=combo->findData(value);if(index>=0)text=combo->itemText(index);}
   else if(key=="from"||key=="to"){const auto date=value.contains('T')?QDateTime::fromString(value,Qt::ISODateWithMs).toLocalTime().date():QDate::fromString(value,Qt::ISODate);if(date.isValid())text=QLocale().toString(date,QLocale::LongFormat);}
   active.append(strings::history::window::active_filter(label,text));}
 if(showCancelled_->isChecked())active.append(strings::history::window::include_cancelled_active());
 return active;
}
void HistoryWindow::updateFilterSummary(){if(!filtersToggle_)return;
 const auto active=activeFilters();const auto state=allFilters_&&allFilters_->isChecked()?strings::history::window::every_filter_shown():strings::history::window::filter_menu();
 QString listed;for(const auto& filter:active)listed=listed.isEmpty()?filter:strings::history::window::comma_list(listed,filter);
 filtersToggle_->setAccessibleDescription(active.isEmpty()?strings::history::window::no_active_filters(state):strings::history::window::active_filters_named(state,active.size(),listed));filtersToggle_->setToolTip(active.isEmpty()?strings::history::window::add_a_filter():strings::history::window::active_filters_tip(active.join("\n")));
 clearFilters_->setVisible(!active.isEmpty());clearFilters_->setAccessibleDescription(putgd::strings::list(active,putgd::strings::Conjunction::None));updateFilterChips();if(model_&&!model_->busy())updateCountNote();updateFooterLayout();
}
// Clear filters empties the advanced fields; the empty state's reset (all)
// also clears the search and shows every category.
void HistoryWindow::clearFilters(bool all){
 showCancelled_->setChecked(false);
 for(const auto& key:QStringList{"from","to","mime","profileId","uploadStatus","localStatus","remoteStatus"})findChild<QLineEdit*>("historyFilter"+key)->clear();
 for(auto* cell:findChild<QWidget*>("historyFiltersPanel")->findChildren<QWidget*>())if(cell->property("filterKey").isValid())cell->setProperty("filterRevealed",false);if(fitFilters_)fitFilters_();
 if(!all&&categories_->currentRow()==5)findChild<QLineEdit*>("historyFilteruploadStatus")->setText("failed");
 if(all){findChild<QLineEdit*>("historySearch")->clear();restoringCategory_=true;categories_->setCurrentRow(0);restoringCategory_=false;}
 const bool focus=clearFilters_->hasFocus()||resetView_->hasFocus();applyFilters();if(focus)(all?static_cast<QWidget*>(table_):filtersToggle_)->setFocus(Qt::OtherFocusReason);
}
QString HistoryWindow::destinationLabel(const QJsonObject& r)const{
 if(r["uploadStatus"]=="local_only")return strings::history::window::device();
 auto destination=r["receipt"].toObject()["destination"].toObject();if(destination["providerId"].toString().isEmpty())destination=r["operation"].toObject()["destination"].toObject();
 const auto profiles=session_.document()["profiles"].toArray();if(destination["providerId"].toString().isEmpty())for(const auto& value:profiles){const auto profile=value.toObject();if(profile["id"]==r["profileId"]){destination={{"providerId",profile["provider"]},{"profileId",profile["id"]},{"settings",profile["settings"]}};break;}}
 if(destination["providerId"].toString().isEmpty())return strings::history::window::original_destination();return originalDestination({{"destination",destination}},profiles);
}
// #1361: shown while the selected upload's outcome is unknown at a destination that cannot be
// asked whether it arrived; cleared when that stops being true of the selection.
static const QString& resendNotice(){static const QString text=strings::history::window::resend_notice();return text;}
void HistoryWindow::selectionChanged(){emit viewStateChanged();const auto rows=table_->selectionModel()->selectedRows();
 // The instruction shows only while it applies; feedback stays until replaced.
 {if(!rows.isEmpty()||!model_->rowCount()){if(statusNote()==StatusNote::Instruction)Ui::feedback(status_,{});}else if(!Theme::silver()&&status_->text().isEmpty()&&Ui::scaled(100)<=125)setStatus(strings::history::window::select_to_inspect(),StatusNote::Instruction);}{QSignalBlocker block(items_);items_->clear();if(rows.size()==1){const auto group=model_->record(rows.first().row());for(auto v:group["records"].toArray()){auto r=v.toObject();items_->addItem(r["name"].toString(),r["id"].toString());}const auto itemIndex=items_->findData(selectedItemId_);if(itemIndex>=0)items_->setCurrentIndex(itemIndex);items_->setVisible(items_->count()>1);}}loadSelectedItem();updateInspectorLayout();}
void HistoryWindow::loadSelectedItem(){
 if(auto next=std::exchange(afterDetail_,{}))next(false);
 // History reloads the selection whenever the resident reports a change.
 // The item it already shows keeps its preview and size until the reload
 // brings a different preview, so the inspector never flashes empty.
 const auto next=selectedRecord()["id"].toString();const bool keepPreview=!next.isEmpty()&&next==shownItemId_;
 if(!keepPreview){if(previewCancelled_)previewCancelled_->store(true);shownItemId_.clear();shownPreviewPath_.clear();pixelDimensions_.clear();static_cast<HistoryPreview*>(preview_)->clearImage();if(next.isEmpty()||!filmMode_)leaveStage();else if(enlargedStage_)enlargedStage_->showImage({}, {}, false);if(expandedPreview_)expandedPreview_->close();}
 pendingPreviewPath_.clear();const auto seq=++selectionRequest_;currentDetail_={};if(unlockLinkItemId_!=next){unlockLinkItemId_.clear();if(auto* unlock=findChild<QPushButton*>("historyUnlockLinkCredentials")){unlock->hide();unlock->setEnabled(true);}}updateStage();previewStatus_->hide();retryPreview_->hide();details_->clear();static_cast<HistorySummary*>(summary_)->setFields({});capabilityHint_->hide();changeLocalCopies_->hide();title_->clear();outcome_->clear();outcome_->show();link_->clear();link_->hide();link_->parentWidget()->hide();previousUrl_->clear();previousLink_->hide();browserFeedback_->clear();browserFeedback_->hide();linkExpiry_->clear();linkExpiry_->hide();Ui::role(copy_,"primary");for(auto* b:{copy_,open_,copyImage_,saveAs_,editAgain_,copyText_,showQr_,editAsNew_}){b->setEnabled(false);b->hide();}for(auto* b:{share_,revoke_,inspectLink_,retry_,cancel_,saveDiagnostics_})b->hide();
 // #2179: a page's items belong to the page shown; Show all stays expanded only for it.
 if(pageItemsFor_!=next){pageItemsExpanded_=false;pageItemsFor_=next;}pageItems_->hide();showAllPageItems_->hide();pageReason_->hide();pageItemsShown_={};forgetKey_->setVisible(false);
 const auto rows=table_->selectionModel()->selectedRows();remove_->hide();deletionStatus_->hide();deletionRetry_->hide();deletionCancel_->hide();deletionForget_->hide();deletionUnlock_->hide();deletionDestination_->hide();selectedDeletion_={};updateActions();if(rows.size()!=1){if(statusShows(status_,resendNotice()))Ui::feedback(status_,{});updateMultiSummary();return;}const auto group=model_->record(rows.first().row());title_->setText(rows.first().data().toString());setHistoryOutcome(outcome_,group);// #2179: a failed page recovers with Edit page or Retry upload; one shared again as a new page with neither.
 const auto pageRecovery=HistoryModel::pageRecovery(group);const bool pageRow=HistoryModel::isPage(group);
 retry_->setText(!pageRecovery.isEmpty()?pageRecovery:HistoryModel::retryUpload(group)?HistoryModel::retryUploadLabel(group):HistoryModel::finishShareLink(group)?HistoryModel::finishShareLabel(group):strings::history::window::retry_local_save());retry_->setAccessibleName(retry_->text());
 // #2287: a Retry that sends other files of the same upload names them.
 {const auto scope=HistoryModel::pageRecoveryAction(group)==HistoryModel::RowAction::EditAlbum?editAlbumTip():pageRecovery.isEmpty()&&HistoryModel::retryUpload(group)?HistoryModel::retryScope(group):QString();retry_->setToolTip(scope);retry_->setAccessibleDescription(scope);}saveDiagnostics_->setVisible(diagnosticsAvailable(rows.first().row()));retry_->setVisible(pageRow?!pageRecovery.isEmpty():HistoryModel::retryUpload(group)||HistoryModel::finishShareLink(group)||HistoryModel::retryLocalSave(group));cancel_->setVisible(model_->data(rows.first(),HistoryModel::ActiveRole).toBool());cancel_->setText(HistoryModel::cancelLabel(group,false));cancel_->setAccessibleName(cancel_->text());
 updateActions();const auto record=selectedRecord();chooseOtherUploads_->hide();if(record.isEmpty()){
  // A request a destination rule stopped has no file to describe: its state and "Choose what happens" while that destination is saved.
  const auto selected=table_->selectionModel()->selectedRows();const auto row=selected.size()==1?model_->record(selected.first().row()):QJsonObject{};
  if(HistoryModel::refusedByRule(row)){static_cast<HistorySummary*>(summary_)->setFields({});const auto id=HistoryModel::refusalProfile(row);bool saved=false;for(const auto& value:session_.document()["profiles"].toArray())saved|=!id.isEmpty()&&value.toObject()["id"].toString()==id;chooseOtherUploads_->setProperty("profileId",id);chooseOtherUploads_->setVisible(saved);return;}
  static_cast<HistorySummary*>(summary_)->setFields({{strings::history::window::capture(),strings::history::window::file_details_appear_after_acquisition()}});return;}selectedItemId_=record["id"].toString();
 session_.request("history.detail",{{"id",record["id"]}},this,[g=QPointer<HistoryWindow>(this),seq,file=record["id"].toString()](Error e,QJsonObject data){if(!g||g->selectionRequest_!=seq)return;if(e){g->localError("history",e.code,e.message,file);if(auto next=std::exchange(g->afterDetail_,{}))next(false);return;}g->currentDetail_=data;
  g->updateStage();
  g->deletionNames_[data["id"].toString()]=data["name"].toString();const auto url=data["receipt"].toObject()["directUrl"].toString();const bool available=data["linkAvailable"].toBool();g->previousUrl_->setText(!available?url:QString{});g->previousUrl_->setCursorPosition(0);g->previousUrl_->setToolTip(g->previousUrl_->text());g->previousLink_->setVisible(!g->previousUrl_->text().isEmpty()&&g->findChild<QToolButton*>("historyReceiptExpanded")->isChecked());g->details_->setPlainText(QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Indented)));g->title_->setText(g->items_->count()>1?HistoryModel::shownName(data):g->table_->currentIndex().data().toString());g->title_->setToolTip(HistoryModel::shownName(data));g->title_->setAccessibleName(HistoryModel::shownName(data));g->link_->setText(data["link"].toString().isEmpty()?data["receipt"].toObject()["directUrl"].toString():data["link"].toString());g->link_->setCursorPosition(0);g->link_->setToolTip(g->link_->text());g->linkExpiry_->setText(linkExpiry(data));g->linkExpiry_->setVisible(!g->linkExpiry_->text().isEmpty());auto local=data["local"].toObject();const auto localPath=local["path"].toString();const bool localAvailable=local["status"]=="saved"&&QFileInfo(localPath).isFile();if(g->items_->count()==1){auto observed=data;{const auto shown=g->model_->record(g->table_->currentIndex().row());observed["operation"]=shown["operation"];if(shown.value("item").isObject())observed["item"]=shown["item"];}g->outcomeSaid_=HistoryModel::saidKeys(setHistoryOutcome(g->outcome_,observed),observed);}g->saveAs_->setEnabled(localAvailable&&g->copyJob_["status"]!="saving");g->copyImage_->setEnabled(localAvailable&&data["mime"].toString().startsWith("image/")&&data["bytes"].toInteger()<=32*1024*1024);g->saveAs_->setToolTip(localAvailable?strings::history::window::save_a_copy_of_the():strings::history::window::needs_a_saved_local_copy());g->copyImage_->setToolTip(g->copyImage_->isEnabled()?strings::history::window::copy_the_local_original_image():strings::history::window::needs_a_saved_local_image());g->editAgain_->setEnabled(editable(data));g->editAgain_->setToolTip(g->editAgain_->isEnabled()?strings::history::window::edit_the_saved_copy_earlier():data["mime"]=="image/png"||data["mime"]=="image/jpeg"?strings::history::window::needs_a_local_copy_turn():strings::history::window::only_png_jpeg_images_can());if(auto next=std::exchange(g->afterDetail_,{}))next(true);
 const bool sharing=data["capabilities"].toObject()["sharing"].toBool();for(auto* b:{g->share_,g->revoke_,g->inspectLink_})b->setVisible(sharing);if(data["linkFinishable"].toBool()){const auto rows=g->table_->selectionModel()->selectedRows();if(rows.size()==1){const auto row=g->model_->record(rows.first().row());if(HistoryModel::finishShareLink(row)||HistoryModel::settling(row)||data["settling"].toBool())g->share_->hide();}}const auto linkState=data["shareStatus"].toString();const bool stopped=g->sharingStopped_&&g->sharingId_==data["shareOperationId"].toString();const bool busy=g->sharingAccepting_||g->sharingTimer_->isActive()||(linkState=="pending"&&!stopped);g->share_->setEnabled(!busy&&linkState!="pending"&&linkState!="unknown"&&linkState!="changed");g->revoke_->setEnabled(!busy&&!g->revokeReading_&&canRevokeHistoryLink(data));g->inspectLink_->setEnabled(!busy);const bool localResult=data["uploadStatus"]=="local_only"&&localAvailable;g->copy_->setText(localResult?HistoryModel::copyResultLabel(g->model_->record(g->table_->currentIndex().row())):data["linkRefreshable"].toBool()?strings::history::window::refresh_copy_link():strings::history::window::copy_link());g->copy_->setAccessibleName(g->copy_->text());g->copy_->setEnabled(data["linkAvailable"].toBool()||data["linkRefreshable"].toBool()||localResult);g->open_->setEnabled(data["linkAvailable"].toBool());
 // Actions come from capabilities and retained bytes: one that cannot apply
 // to this item is not shown, and a local-only result has no link field.
 for(auto* b:{g->copy_,g->open_,g->editAgain_})b->setVisible(b->isEnabled());
 // Copy text and Show QR code stay in view when they cannot apply, disabled with the reason.
 {const auto noText=copyTextUnavailable(data),noQr=qrUnavailable(data);const bool image=data["mime"].toString().startsWith("image/");const bool uploaded=data["uploadStatus"]=="uploaded";
  g->copyText_->setVisible(image);g->copyText_->setEnabled(noText.isEmpty()&&!g->textPoll_->isActive());g->copyText_->setToolTip(noText.isEmpty()?strings::history::window::copy_text_from_image_2():noText);
  g->showQr_->setVisible(uploaded&&(!Theme::silver()||data["linkAvailable"].toBool()));g->showQr_->setEnabled(noQr.isEmpty());g->showQr_->setToolTip(noQr.isEmpty()?strings::history::window::show_the_link_as_a():noQr);}auto observed=data;{const auto shown=g->model_->record(g->table_->currentIndex().row());observed["operation"]=shown["operation"];if(shown.value("item").isObject())observed["item"]=shown["item"];}{QSet<QString> says,pageSays;const auto hint=missingLocalCopyHint(observed,false,&says);g->capabilityHint_->setProperty("baseText",hint);g->capabilityHint_->setProperty("pageBaseText",missingLocalCopyHint(observed,true,&pageSays));g->capabilityHint_->setText(hint);
   g->capabilityHint_->setProperty("baseSays",QStringList(says.cbegin(),says.cend()));g->capabilityHint_->setProperty("pageBaseSays",QStringList(pageSays.cbegin(),pageSays.cend()));g->capabilityHint_->setProperty("says",g->capabilityHint_->property("baseSays"));}g->outcome_->setVisible(localAvailable);g->capabilityHint_->setVisible(!localAvailable);g->changeLocalCopies_->setVisible(!localAvailable);g->link_->parentWidget()->setVisible(g->copy_->isEnabled()||data["linkAvailable"].toBool());
  // #2179: a page has no image actions and no local copy; it lists its items and starts a new page from them.
  if(HistoryModel::isPage(data)){
   for(auto* b:{g->copyImage_,g->saveAs_,g->editAgain_,g->copyText_}){b->setEnabled(false);b->hide();}g->capabilityHint_->hide();g->changeLocalCopies_->hide();g->outcome_->show();g->previewStatus_->hide();
   const auto group=g->model_->record(g->table_->currentIndex().row());const bool shared=HistoryModel::pageEditableAsNew(group);
   const bool missing=HistoryModel::page(data).value("missingCopies").toBool()||HistoryModel::page(group).value("missingCopies").toBool();
   g->editAsNew_->setVisible(shared);g->editAsNew_->setEnabled(shared);g->editAsNew_->setToolTip(missing?strings::history::window::no_copy_left()+' '+editAsNewTip():editAsNewTip());g->editAsNew_->setAccessibleDescription(g->editAsNew_->toolTip());
   g->forgetKey_->setVisible(data["encrypted"].toBool()&&!data["encrypt"].toObject()["keyForgotten"].toBool());
   g->showPageItems(data);
  }
  g->updatePageActions();g->updateSummary();g->inspectSelectedDeletion();g->updateActions();
 // Remote deletion needs a settled confirmed upload and a provider that can delete exactly that target.
 {const auto caps=data["capabilities"].toObject();
  // #1759: a removed destination opens the same confirmation, which offers Remove from History only, whatever the service could delete.
  const bool removed=data["destinationRemoved"].toBool();g->remove_->setText(removed?strings::history::window::remove_from_history_only():strings::history::window::delete_from_destination());g->remove_->setToolTip(removed?strings::history::window::remove_only_the_history_record():QString());Ui::role(g->remove_,removed?"secondary":"danger");
  g->remove_->setVisible(removed||(HistoryModel::remoteDeletable(data)&&caps["delete"].toBool()&&(caps["referenceDelete"].toBool()||(caps["stat"].toBool()&&(caps["conditionalDelete"].toBool()||caps["versionAddressing"].toBool())))&&!caps["deletionEffect"].toString().isEmpty()));
  // #1361: an upload that came back without a deletion URL says why it cannot be deleted here.
  if(HistoryModel::remoteDeletable(data)&&!caps["delete"].toBool()&&!caps["removeUnavailable"].toString().isEmpty()){g->deletionStatus_->setText(caps["removeUnavailable"].toString());g->deletionStatus_->show();}}
 if(data["superseded"].toBool()||data["remoteStatus"]=="superseded")Ui::feedback(g->status_,strings::history::window::a_newer_upload_replaced_file(),true);
 // #1361: a server that names its own uploads cannot be asked whether one arrived.
 else if(data["uploadStatus"]=="unknown"&&data["capabilities"].toObject()["serverNamesObjects"].toBool())Ui::feedback(g->status_,resendNotice(),true);else{if(statusShows(g->status_,resendNotice()))Ui::feedback(g->status_,{});if(!g->sharingFeedback_.isEmpty())Ui::feedback(g->status_,g->sharingFeedback_,g->sharingFeedbackError_);}const auto previewPath=data["previewPath"].toString();
  // Cache replies use artifacts/../previews; older detail snapshots can use previews.
  // Equivalent spellings must not clear the image while a redundant read is queued.
  if(g->shownItemId_!=data["id"].toString()||QDir::cleanPath(g->shownPreviewPath_)!=QDir::cleanPath(previewPath)||!QFileInfo(previewPath).isFile()){g->shownItemId_.clear();g->shownPreviewPath_.clear();g->updatePreviewState();g->pendingPreviewPath_=previewPath;g->startPreview();}
  // History reloads the same selection whenever the resident reports a change;
  // only a different item restarts the wait.
  if(g->previewMissing(data)&&(!g->previewRequestTimer_->isActive()||g->previewCandidate_!=data["id"].toString())){g->previewCandidate_=data["id"].toString();g->previewRequestTimer_->start();}});
}
void HistoryWindow::updateActivityLayout(){
 auto* grid=static_cast<QGridLayout*>(activeBanner_->layout());auto* more=activeBanner_->findChild<QPushButton*>("historyMoreActive");auto* cancel=activeBanner_->findChild<QPushButton*>("cancelBannerOperation");auto* all=activeBanner_->findChild<QPushButton*>("cancelAllBannerOperations");const int buttons=cancel->sizeHint().width()+(all->isHidden()?0:all->sizeHint().width()+10),others=buttons+(more->isHidden()?0:more->sizeHint().width()+10)+qMin(180,progress_->sizeHint().width())+40;const int available=qMax(0,activeBanner_->width()-34);const bool narrow=available<others+Ui::scaled(180),stacked=available<buttons+(more->isHidden()?0:more->sizeHint().width()+20);
 while(auto* item=grid->takeAt(0))delete item;
 if(!narrow){grid->addWidget(activeLabel_,0,0);grid->addWidget(progress_,0,1);grid->addWidget(more,0,2);grid->addWidget(cancel,0,3);grid->addWidget(all,0,4);}
 else{grid->addWidget(activeLabel_,0,0,1,4);grid->addWidget(progress_,0,4);grid->addWidget(more,1,0,1,stacked?5:3,Qt::AlignLeft);grid->addWidget(cancel,stacked?2:1,3);grid->addWidget(all,stacked?2:1,4);}
}
void HistoryWindow::updateActivity(){
 activeId_.clear();QStringList labels;int firstPercent=-1;
 for(const auto& value:model_->activeOperations()){const auto op=value.toObject();const auto items=op["items"].toArray();QString name=items.isEmpty()?strings::history::window::capture_name(HistoryModel::friendlyAction(op["action"].toString())):items.first().toObject()["artifact"].toObject()["name"].toString();if(items.size()>1)name=strings::history::window::name_more(name,items.size()-1);const int percent=HistoryModel::operationProgress(op);
  // The progress joins the status unless the status already gives it (its percent fact).
  const auto facts=HistoryModel::statusFacts({{"operation",op}});auto state=HistoryModel::joined(facts);if(percent>=0&&std::none_of(facts.cbegin(),facts.cend(),[](const Fact& fact){return fact.key==QLatin1String("percent");}))state=strings::history::window::with_percent(state,percent);labels<<strings::history::window::banner_line(name,state);if(activeId_.isEmpty()){activeId_=op["id"].toString();firstPercent=percent;}}
 activeLabel_->setText(labels.value(0));activeLabel_->setToolTip(labels.value(0));activeLabel_->setAccessibleDescription(labels.value(0));progress_->setRange(0,firstPercent<0?0:100);progress_->setValue(qMax(0,firstPercent));progress_->setAccessibleDescription(labels.value(0));auto* cancel=activeBanner_->findChild<QPushButton*>("cancelBannerOperation");cancel->setText(strings::history::window::cancel_upload());cancel->setToolTip(strings::history::window::cancel_named(labels.value(0)));cancel->setAccessibleName(strings::history::window::cancel_this_named(labels.value(0)));auto* more=activeBanner_->findChild<QPushButton*>("historyMoreActive");more->setText(strings::history::window::size_more_active(qMax(0,labels.size()-1)));more->setVisible(labels.size()>1);more->setAccessibleDescription(strings::history::window::show_all_active_uploads_in());auto* all=activeBanner_->findChild<QPushButton*>("cancelAllBannerOperations");all->setText(strings::history::window::cancel_all_size(labels.size()));all->setAccessibleName(all->text());all->setVisible(labels.size()>1);activeBanner_->setVisible(!activeId_.isEmpty());updateActivityLayout();
}
void HistoryWindow::updateActions(){
 while(auto* item=actions_->takeAt(0))delete item;
 // While a selection loads every action is hidden. Keep the flush edge until
 // one shows: the inspector's width sums these hints, and the list beside it
 // would otherwise reflow twice on every selection change (#1064).
 // #2179: once an item's detail arrives the more menu holds Share as one page (or Add to page draft) too, and
 // #2180 Copy as Markdown when it has a link.
 // #2179: ⋯ shows only with something in it: a page has no Share as one page, and a failed page has no link.
 auto* more=findChild<QToolButton*>("historyInspectorMore");more->setVisible(copyImage_->isEnabled()||saveAs_->isEnabled()||(!currentDetail_.isEmpty()&&!HistoryModel::isPage(currentDetail_))||forgetKey_->isVisible()||currentDetail_.value("linkAvailable").toBool()||currentDetail_.value("linkRefreshable").toBool());
 QList<QWidget*> row{open_,showQr_,editAsNew_,editAgain_,copyText_,saveDiagnostics_};
 if(!Theme::silver())row.append(more); // Silver keeps More in the inspector header.
 const bool shown=std::any_of(row.begin(),row.end(),[](const QWidget* widget){return !widget->isHidden();});
 if(Theme::silver()){
  auto* grid=static_cast<QGridLayout*>(browserAction_->layout());
  while(auto* item=grid->takeAt(0))delete item;
  int cell=0;
  for(auto* button:{open_,showQr_,editAsNew_,editAgain_,copyText_,saveDiagnostics_}){
   if(button->isHidden())continue;
   button->setProperty("silverFirstColumn",cell%2==0);
   grid->addWidget(button,cell/2,cell%2,1,button==saveDiagnostics_&&cell%2==0?2:1,Qt::AlignLeft);++cell;
  }
 }
 bool first=true;for(auto* widget:row){const bool flush=Theme::silver()?widget->property("silverFirstColumn").toBool():first&&!widget->isHidden();if(shown&&widget->property("uiFlush").toBool()!=flush){widget->setProperty("uiFlush",flush);QEvent changed(QEvent::StyleChange);QCoreApplication::sendEvent(widget,&changed);widget->updateGeometry();widget->update();}if(!widget->isHidden())first=false;}browserAction_->setVisible(!first);QCoreApplication::postEvent(browserAction_,new QEvent(QEvent::LayoutRequest));int position=0;if(!browserAction_->isHidden())actions_->addWidget(browserAction_,position++,0);
 for(auto* button:{share_,revoke_,inspectLink_,cancel_})if(!button->isHidden())actions_->addWidget(button,position++,0,Qt::AlignLeft);
 updateInspectorLayout();
}
void HistoryWindow::openBrowser(const QString& url){
 browserFeedback_->hide();const auto selection=selectionRequest_;host::openLink(QUrl(url),[g=QPointer<HistoryWindow>(this),selection](const QJsonObject& result){if(!g||g->selectionRequest_!=selection)return;if(!result["opened"].toBool()){g->browserFeedback_->setText(strings::history::window::couldnt_open_the_browser_copy());g->browserFeedback_->show();if(g->inspectorScroll_->isHidden())g->localError("share_link","browser_unavailable",g->browserFeedback_->text(),g->currentDetail_.value("id").toString());}});
}
void HistoryWindow::operationAction(const QString& method,const QJsonObject& extra){if(model_->busy())return;const auto rows=table_->selectionModel()->selectedRows();if(rows.size()!=1)return;const auto selected=model_->record(rows.first().row());const auto id=selected["operationId"].toString();if(id.isEmpty())return;auto params=extra;params["id"]=id;
 // #2287: Cancel on one file of a running batch stops only that file; the others go on.
 if(method=="operation.cancel"&&selected.value("item").isObject())params["itemId"]=selected["id"].toString();
 const bool oneFile=params.contains("itemId");const bool links=extra["scope"]=="sharing";session_.request(method,params,this,[g=QPointer<HistoryWindow>(this),method,links,id,oneFile](Error e,QJsonObject result){if(g&&method=="operation.cancel"&&e.code=="operation_inactive"){Ui::feedback(g->status_,strings::history::window::that_upload_had_already_finished(),false);g->refresh();return;}if(g){const auto message=method=="operation.cancel"?HistoryModel::cancelFeedback(oneFile):method=="operation.retry"&&links?strings::history::window::finish_link_requested():method=="operation.retry"?strings::history::window::upload_retry_requested():method=="operation.retryLocalSave"?strings::history::window::local_save_retry_requested():result["copyStatus"]=="copied"?strings::history::window::copied_to_clipboard():strings::history::window::nothing_was_copied_to_the();const bool copyFailed=method=="operation.copy"&&result["copyStatus"]!="copied";const auto reason=result["error"].toObject()["message"].toString();const auto copyFailure=reason.isEmpty()?strings::history::window::nothing_was_copied():strings::history::window::nothing_was_copied_because(reason);if(e)g->notify(e);else if(copyFailed&&QStringList{"failed","partial"}.contains(result["copyStatus"].toString()))g->showError(copyFailure,QJsonObject{{"operationId",id},{"kind","copy"}});else if(copyFailed)g->notice(copyFailure);else if(!Theme::silver()||method=="operation.copy")Ui::feedback(g->status_,message);
 // Retry and cancellation are requests. The row and inspector own their outcome.
 g->refresh();}});}
// #1496: the link-only retry. The resident refuses it if any file still needs its upload.
bool HistoryWindow::finishShareLink(){if(sharingAccepting_||sharingTimer_->isActive()){notice(strings::history::window::wait_the_current_share_link());return false;}operationAction("operation.retry",{{"scope","sharing"}});return true;}
QStringList HistoryWindow::finishableIds()const{QStringList ids;for(int row=0;row<model_->rowCount();++row){const auto r=model_->record(row);if(!HistoryModel::finishShareLink(r))continue;auto files=r["records"].toArray();if(files.isEmpty())files.append(r);for(const auto& v:std::as_const(files))if(v.toObject()["linkFinishable"].toBool())ids.append(v.toObject()["id"].toString());}return ids;}
void HistoryWindow::copyHistoryLink(const QJsonObject& record,const QString& format){
 // A row owns its copy request even while its inspector detail is still loading.
 const auto id=record["id"].toString();if(id.isEmpty())return;
 const bool keychain=record["receipt"].toObject()["destination"].toObject()["credentials"].toObject()["mode"]=="keychain";
 session_.request("history.copyLink",{{"id",id},{"format",format}},this,[g=QPointer<HistoryWindow>(this),id,keychain,markdown=format=="markdown"](Error e,QJsonObject result){
  if(!g||g->selectedRecord()["id"]!=id)return;
  const bool needsUnlock=e.code=="credential_setup_required"&&keychain;
  g->unlockLinkItemId_=needsUnlock?id:QString{};g->unlockLinkFormat_=markdown?QStringLiteral("markdown"):QString{};
  if(auto* unlock=g->findChild<QPushButton*>("historyUnlockLinkCredentials")){unlock->setEnabled(true);unlock->setVisible(needsUnlock);}
  const bool copied=result["copied"].toBool();
  const auto message=!copied?strings::history::window::the_link_was_not_copied():markdown?strings::history::window::link_copied_as_markdown():strings::history::window::stored_link_copied();
  if(Theme::silver()&&copied&&!e)Ui::success(g->status_,message);
  else g->notify(e,message);
  if(needsUnlock)g->openSelectedDetails();else if(!e)g->loadSelectedItem();
 });
}
void HistoryWindow::primaryAction(const QModelIndex& i){if(model_->busy())return;table_->selectionModel()->select(i,QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);table_->setCurrentIndex(i);
 // Dispatch by the row's action kind (PrimaryKindRole), never by the button's words.
 switch(HistoryModel::RowAction(i.data(HistoryModel::PrimaryKindRole).toInt())){
  case HistoryModel::RowAction::None:return;
  case HistoryModel::RowAction::RetryUpload:operationAction("operation.retry");return;
  case HistoryModel::RowAction::FinishShareLink:finishShareLink();return;
  case HistoryModel::RowAction::RetryLocalSave:operationAction("operation.retryLocalSave");return;
  case HistoryModel::RowAction::EditAlbum:editPage(model_->record(i.row()).value("id").toString());return;
  case HistoryModel::RowAction::RetryDeletion:{const auto id=model_->record(i.row())["deleteOperationId"].toString();session_.request("delete.retry",{{"id",id}},this,[g=QPointer<HistoryWindow>(this),id](Error e,QJsonObject){if(!g)return;g->notify(e,strings::history::window::deletion_retry_requested(),StatusNote::DeletionAccepted);if(!e){g->deletionId_=id;g->deletionAnnounce_=true;g->deletionTimer_->start();}g->refresh();});return;}
  case HistoryModel::RowAction::CopyResult:operationAction("operation.copy");return;
  case HistoryModel::RowAction::CopyLink:{const auto group=model_->record(i.row());if(group["records"].toArray().size()>1&&!group["operation"].toObject().isEmpty())copySelectedLinks();else {const auto files=group["records"].toArray();if(files.isEmpty())return;copyHistoryLink(files.first().toObject());}return;}
 }
}
bool HistoryWindow::editable(const QJsonObject& record){
 const auto local=record["local"].toObject();
 // A batch row holds several files; its inspector picks one to edit.
 if(record["records"].toArray().size()>1)return false;
 return (record["mime"]=="image/png"||record["mime"]=="image/jpeg")&&local["status"]=="saved"&&QFileInfo(local["path"].toString()).isFile();
}
QString HistoryWindow::copyTextUnavailable(const QJsonObject& record){
 if(record["mime"]!="image/png"&&record["mime"]!="image/jpeg")return strings::history::window::copy_text_only_works_on();
 // The same rule as Edit again: put.gd never downloads an upload to read it.
 if(!editable(record))return strings::history::window::copy_text_needs_the_local();
 return {};
}
QString HistoryWindow::qrUnavailable(const QJsonObject& record){return qr::offered(record)?QString():qr::unavailable(record).message;}
void HistoryWindow::copyText(const QJsonObject& record){
 if(const auto reason=copyTextUnavailable(record);!reason.isEmpty()){notice(reason);return;}
 if(textPoll_->isActive()){notice(strings::history::window::text_recognition_is_still_running());return;}
 copyText_->setEnabled(false);Ui::feedback(status_,strings::history::window::reading_text());
 session_.request("history.copyText",{{"id",record["id"]},{"person",session_.personToken()}},this,[g=QPointer<HistoryWindow>(this)](Error e,QJsonObject result){
  if(!g)return;
  if(e){if(e.code=="text_busy")g->notice(strings::history::window::text_recognition_is_still_running());else g->notify(e);g->copyText_->setEnabled(copyTextUnavailable(g->currentDetail_).isEmpty());return;}
  g->textOperation_=result["operationId"].toString();g->textPoll_->start();
 });
}
// The outcome in the status line, from text.inspect's record: counts and the
// copy outcome only, never the text (the resident's notification says the same).
void HistoryWindow::pollText(){
 if(textOperation_.isEmpty()){textPoll_->stop();return;}
 session_.request("text.inspect",{{"id",textOperation_}},this,[g=QPointer<HistoryWindow>(this),id=textOperation_](Error e,QJsonObject record){
  if(!g||g->textOperation_!=id)return;
  const auto state=record["state"].toString();
  if(!e&&!QStringList{"completed","cancelled","failed","interrupted"}.contains(state))return;
  g->textPoll_->stop();g->textOperation_.clear();g->copyText_->setEnabled(copyTextUnavailable(g->currentDetail_).isEmpty());
  if(e){g->notify(e);return;}
  if(state=="cancelled"){Ui::feedback(g->status_,strings::history::window::text_recognition_was_cancelled());return;}
  if(state!="completed"){g->showError(record["error"].toObject()["message"].toString(strings::history::window::text_recognition_failed()),QJsonObject{{"operationId",record["id"].toString(record["operationId"].toString())},{"kind","text_recognition"}});return;}
  const auto characters=record["characterCount"].toInt(),codes=record["codeCount"].toInt();const auto copied=record["copyStatus"].toString();
  if(characters==0&&codes==0){Ui::feedback(g->status_,strings::history::window::no_text_found());return;}
  if(copied=="suppressed"){g->notice(strings::history::window::text_not_copied_clipboard_changed());return;}
  if(copied!="copied"){g->localError("text_recognition","text_copy_failed",strings::history::window::couldnt_copy_the_text(),g->currentDetail_.value("id").toString());return;}
  const auto what=characters&&codes?strings::list({strings::history::window::characters(characters),strings::history::window::codes(codes)},strings::Conjunction::And):characters?strings::history::window::characters(characters):strings::history::window::codes(codes);
  Ui::feedback(g->status_,record["truncated"].toBool()?strings::history::window::copied_text_cut(what):strings::history::window::copied_text(what));
 });
}
void HistoryWindow::requestQrCode(const QJsonObject& record){
 if(const auto reason=qrUnavailable(record);!reason.isEmpty()){notice(reason);return;}
 // The resident refreshes an expired link first, as Refresh and copy link does,
 // then opens the window through showQrCode.
 showQr_->setEnabled(false);
 session_.request("history.qr",{{"id",record["id"]},{"mode","show"}},this,[g=QPointer<HistoryWindow>(this)](Error e,QJsonObject){
  if(!g)return;g->showQr_->setEnabled(qrUnavailable(g->currentDetail_).isEmpty());
  if(e)g->notify(e);
 });
}
void HistoryWindow::showQrCode(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply){
 const auto id=params["historyId"].toString(),url=params["url"].toString();
 if(id.isEmpty()||url.isEmpty()){reply({"invalid_request",strings::history::window::a_qr_code_needs_the(),{}},{});return;}
 if(qrWindow_)qrWindow_->close();
 QString name=currentDetail_.value("id")==id?currentDetail_.value("name").toString():QString();if(name.isEmpty())name=strings::history::window::link();
 QrCodeWindow::Actions actions;
 actions.copy=[g=QPointer<HistoryWindow>(this),id](QrCodeWindow::Reply done){if(g)g->session_.request("history.qr",{{"id",id},{"mode","copy"}},g,done);};
 actions.save=[g=QPointer<HistoryWindow>(this),id](const QString& path,bool overwrite,QrCodeWindow::Reply done){if(g)g->session_.request("history.qr",{{"id",id},{"mode","save"},{"path",path},{"overwrite",overwrite}},g,done);};
 auto* window=new QrCodeWindow(id,name,url,std::move(actions),this);qrWindow_=window;window->setWindowModality(Qt::NonModal);
 window->show();window->raise();window->activateWindow();
 reply({},window->state());
}
void HistoryWindow::editAgain(const QJsonObject& record){
 if(!editable(record)){notice(strings::history::window::editing_needs_a_saved_local());return;}
 // #1893: a styled capture is edited from the original kept beside it, with the style on again, so frames never
 // stack. Without that original (no local copy of it), the styled copy opens with the style off.
 const auto original=record["style"].toObject()["original"].toString();
 if(!original.isEmpty()&&QFileInfo(original).isFile()){emit editRequested("file",original,true);return;}
 emit editRequested("file",record["local"].toObject()["path"].toString());
}
// The row menu offers what this row can do now, from the same state and
// receipts as its inline action and the inspector; nothing it would refuse.
// Opening it on a row of a multi-selection keeps the selection and offers
// the batch actions.
void HistoryWindow::showRowMenu(const QModelIndex& i,const QPoint& point,bool overflow,bool collective){
 // A real Menu key arrives twice on xcb and Wayland: a keyboard context-menu
 // event, then the key press matching the row shortcut while the menu is open (#835).
 if(model_->busy()||rowMenuOpen_)return;
 QScopedValueRollback open(rowMenuOpen_,true);
 auto* selection=table_->selectionModel();
 if((collective||!overflow)&&selection->selectedRows().size()>1&&selection->isSelected(i)){
  selection->setCurrentIndex(i,QItemSelectionModel::NoUpdate);QMenu menu(this);menu.setObjectName("historyRowMenu");menu.addSection(strings::history::window::size_selected(selection->selectedRows().size()));
  if(!overflow&&selectionHasLinks())menu.addAction(copyLinks_->text(),this,[this]{copySelectedLinks();});
  if(selectionHasLinks())menu.addAction(strings::history::window::as_markdown(copyLinks_->text()),this,[this]{copySelectedLinks("markdown");});
  // #2179: disabled with its reason when nothing selected can go on a page.
  if(const auto page=pageAction();!overflow&&page.visible){auto* share=menu.addAction(page.label,this,[this]{sharePage();});share->setObjectName("historyRowMenuSharePage");share->setEnabled(page.enabled);share->setToolTip(page.tooltip);menu.setToolTipsVisible(true);}
  if(const auto ids=deletableIds();!overflow&&!ids.isEmpty())menu.addAction(ids.size()==selectedFiles().size()?strings::history::window::delete_from_destination():strings::history::window::delete_count_from_destination(ids.size()),this,[this]{const auto ids=deletableIds();prepareDelete(ids,int(selectedFiles().size())-int(ids.size()));});
  if(!overflow){menu.addSeparator();menu.addAction(strings::history::window::clear_selection(),this,[this]{table_->clearSelection();});}menu.addAction(strings::history::window::copy_details(),this,[this]{QJsonArray details;for(const auto& row:table_->selectionModel()->selectedRows())details.append(model_->record(row.row()));QApplication::clipboard()->setText(QString::fromUtf8(QJsonDocument(details).toJson(QJsonDocument::Indented)));Ui::feedback(status_,strings::history::window::selected_item_details_copied());});menu.exec(point);return;
 }
 selection->select(i,QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);table_->setCurrentIndex(i);const auto row=model_->record(i.row());const auto files=row["records"].toArray();
 QMenu menu(this);menu.setObjectName("historyRowMenu");
 const bool inspector=!inspectorScroll_->isHidden();using enum HistoryModel::RowAction;const auto primary=HistoryModel::RowAction(i.data(HistoryModel::PrimaryKindRole).toInt());auto remaining=[&](HistoryModel::RowAction action){return !overflow||action!=primary;};
 // A running row has no primary action, so its Cancel is always in the menu.
 if(i.data(HistoryModel::ActiveRole).toBool())menu.addAction(HistoryModel::cancelLabel(row,true),this,[this]{operationAction("operation.cancel");});
 // #2179: a failed page offers Edit page beside Retry upload (Retry builds again from the same sources) and a
 // cancelled one Edit page; a page shared again as a new page offers neither, and only an uploaded page starts a
 // new one with Edit as new page.
 const bool page=HistoryModel::isPage(row),sharedAgain=page&&HistoryModel::page(row).value("sharedAgain").toBool();
 if(remaining(EditAlbum)&&HistoryModel::pageRecoveryAction(row)!=None)menu.addAction(Ui::icon("page-stack"),strings::history::window::edit_album(),this,[this,id=row.value("id").toString()]{editPage(id);})->setToolTip(editAlbumTip());
 {const auto retry=HistoryModel::actionLabel(RetryUpload,row);
  if(remaining(RetryUpload)&&(HistoryModel::retryUpload(row)||HistoryModel::pageRecoveryAction(row)==RetryUpload)&&!sharedAgain){auto* action=menu.addAction(retry,this,[this]{operationAction("operation.retry");});action->setToolTip(HistoryModel::retryScope(row));}}
 if(HistoryModel::pageEditableAsNew(row)){auto* again=menu.addAction(Ui::icon("page-stack"),strings::history::window::edit_as_new_album(),this,[this,id=row.value("id").toString()]{editPage(id);});again->setToolTip(HistoryModel::page(row).value("missingCopies").toBool()?strings::history::window::no_copy_left()+' '+editAsNewTip():editAsNewTip());menu.setToolTipsVisible(true);}
 if(const auto finish=HistoryModel::finishShareLabel(row);!finish.isEmpty()&&remaining(FinishShareLink))menu.addAction(finish,this,[this]{finishShareLink();});
 if(remaining(RetryLocalSave)&&HistoryModel::retryLocalSave(row))menu.addAction(strings::history::window::retry_local_save(),this,[this]{operationAction("operation.retryLocalSave");});
 // A batch's links are its result, offered when any of its files has one (as the selection's Copy links does);
 // one file's link is the stored link.
 const bool hasLink=row["linkAvailable"].toBool()||row["linkRefreshable"].toBool()||(files.size()>1&&!row["operationId"].toString().isEmpty()&&std::any_of(files.cbegin(),files.cend(),[](const QJsonValue& v){return v.toObject()["linkAvailable"].toBool()||v.toObject()["linkRefreshable"].toBool();}));
 if(remaining(CopyLink)&&hasLink)menu.addAction(Ui::icon("copy"),files.size()>1?strings::history::window::copy_links():strings::history::window::copy_link(),this,[this,row,files]{if(files.size()>1&&!row["operationId"].toString().isEmpty()){copySelectedLinks();return;}copyHistoryLink(files.first().toObject());});
 // #2180: the same link(s) written as Markdown: a picture for an image a browser shows, otherwise a named link.
 if(hasLink)menu.addAction(files.size()>1?strings::history::window::copy_links_as_markdown():strings::history::window::copy_as_markdown(),this,[this,row,files]{if(files.size()>1&&!row["operationId"].toString().isEmpty()){copySelectedLinks("markdown");return;}copyHistoryLink(files.first().toObject(),"markdown");});
 // #1871: an SFTP upload without a Link address has no link; where it went on the server instead.
 if(files.size()==1&&!row["linkAvailable"].toBool()&&files.first().toObject()["uploadStatus"]=="uploaded"){const auto receipt=files.first().toObject()["receipt"].toObject();const auto place=receipt["objectReference"].toObject()["location"].toString();if(receipt["destination"].toObject()["providerId"]=="sftp"&&!place.isEmpty())menu.addAction(Ui::icon("copy"),strings::history::window::copy_path(),this,[this,place]{QGuiApplication::clipboard()->setText(place);notify({},strings::history::window::path_copied(place));});}
 if(const auto copy=HistoryModel::copyResultLabel(row);remaining(CopyResult)&&HistoryModel::copyLocalResult(row))menu.addAction(copy,this,[this]{operationAction("operation.copy");});
 // #2079: Forget key leaves the file at the destination and no way to open it.
 // In a batch it is the file chosen in the inspector (the first until another is chosen), named.
 if(const auto keyFile=files.size()==1?files.first().toObject():selectedRecord();keyFile["encrypted"].toBool()&&!keyFile["encrypt"].toObject()["keyForgotten"].toBool()&&!i.data(HistoryModel::ActiveRole).toBool())
  menu.addAction(Ui::icon("lock"),files.size()>1?strings::history::window::forget_key_for(keyFile["name"].toString().replace(QLatin1Char('&'),QStringLiteral("&&"))):strings::history::window::forget_key(),this,[this,id=keyFile["id"].toString()]{forgetEncryptKey(id);});
 if(files.size()==1&&row["linkAvailable"].toBool())menu.addAction(strings::history::window::open_in_browser(),this,[this,url=files.first().toObject()["link"].toString()]{openBrowser(url);});
 if(editable(row)){auto* edit=menu.addAction(strings::history::window::edit_image(),this,[this,row]{editAgain(row);});edit->setToolTip(strings::history::window::edit_the_saved_copy_earlier());}
 // #1428: one file only; disabled with the reason when it cannot apply.
 if(files.size()==1){const auto file=files.first().toObject();
  if(!page&&file["category"]=="images"){
   namespace labels=strings::history::window;
   const auto path=file["previewPath"].toString();
   const bool missing=path.isEmpty()||!QFileInfo::exists(path);
   QImageReader thumbnail(path,"png");thumbnail.setAutoDetectImageFormat(false);
   const auto size=missing?QSize{}:thumbnail.size();
   const bool detailed=qMax(size.width(),size.height())==preview::lowEdge&&session_.document()["preferences"].toObject()["historyPreviewQuality"]!="low"&&
    !QFileInfo::exists(QFileInfo(path).path()+"/detail/"+QFileInfo(path).fileName());
   auto* action=menu.addAction(missing?labels::restore_preview():detailed?labels::load_detail():labels::refresh_preview(),
    this,[this,id=file["id"].toString()]{refreshPreview(id);});
   action->setObjectName("refreshHistoryPreview");
  }
  if(file["mime"].toString().startsWith("image/")){const auto reason=copyTextUnavailable(file);auto* text=menu.addAction(Ui::icon("copy-text"),strings::history::window::copy_text(),this,[this,file]{copyText(file);});text->setEnabled(reason.isEmpty()&&!textPoll_->isActive());text->setToolTip(reason.isEmpty()?strings::history::window::copy_text_from_image_2():reason);}
  if(file["uploadStatus"]=="uploaded"){const auto reason=qrUnavailable(file);auto* qr=menu.addAction(Ui::icon("qr-code"),strings::history::window::show_qr_code(),this,[this,file]{requestQrCode(file);});qr->setEnabled(reason.isEmpty());qr->setToolTip(reason.isEmpty()?strings::history::window::show_the_link_as_a():reason);}
  menu.setToolTipsVisible(true);}
 if(!page){const auto share=pageAction();auto* action=menu.addAction(share.label,this,[this]{sharePage();});action->setObjectName("historyRowMenuSharePage");action->setEnabled(share.enabled);action->setToolTip(share.tooltip);menu.setToolTipsVisible(true);}
 if(!inspector)menu.addAction(findChild<QAction*>("historyShowDetails"));
 menu.addSeparator();
 if((!overflow||!inspector||saveDiagnostics_->isHidden())&&diagnosticsAvailable(i.row()))menu.addAction(strings::history::window::save_diagnostics_upload(),this,[this,row]{saveDiagnostics(row["operationId"].toString());});
 menu.addAction(strings::history::window::copy_details(),this,[this,row]{QJsonObject detail=row;if(currentDetail_.value("operationId")==row["operationId"])detail["selectedFile"]=currentDetail_;QApplication::clipboard()->setText(QString::fromUtf8(QJsonDocument(detail).toJson(QJsonDocument::Indented)));Ui::feedback(status_,strings::history::window::item_details_copied());});
 QStringList deletable;bool removedOnly=true;for(const auto& v:files)if(HistoryModel::remoteDeletable(v.toObject())){deletable.append(v.toObject()["id"].toString());removedOnly=removedOnly&&v.toObject()["destinationRemoved"].toBool();}
 // #1759: named as the details pane names it when every file's destination was removed.
 const QString removeLabel=removedOnly?strings::history::window::remove_from_history_only():strings::history::window::delete_from_destination();
 if(!deletable.isEmpty()){menu.addSeparator();menu.addAction(removeLabel,this,[this,deletable,count=int(files.size())]{prepareDelete(deletable,count-int(deletable.size()));});}
 menu.exec(point);
}
void HistoryWindow::updateSummary(){
 if(currentDetail_.isEmpty())return;
 const auto data=currentDetail_;
 const QHash<QString,QString> copies{{"saved",strings::history::window::saved()},{"disabled",strings::history::window::no_local_copy_requested()},{"failed",strings::history::window::local_save_failed()},{"pending",strings::history::window::waiting_local_save()}};
 const QHash<QString,QString> sharing{{"shared",strings::history::window::link_created()},{"not_requested",strings::history::window::no_share_link_requested()},{"private",strings::history::window::private_upload()},{"pending",strings::history::window::creating_share_link()},{"revoked",strings::history::window::link_revoked()},{"failed",strings::history::window::sharing_failed()},{"unknown",strings::history::window::share_link_status_unknown()},{"changed",strings::history::window::share_link_changed()}};
 const QHash<QString,QString> remote{{"present",strings::history::window::available()},{"not_requested",strings::history::window::remote_deletion_not_requested()},{"removed",strings::history::window::deleted_from_destination()},{"already_missing",strings::history::window::already_missing()},{"unknown",strings::history::window::remote_status_unknown()},{"failed",strings::history::window::choice_deletion_failed()},{"pending",strings::history::window::waiting_deletion()},{"deleting",strings::history::window::deleting_from_destination()},{"changed",strings::history::window::remote_file_changed()},{"superseded",strings::history::window::replaced_by_newer_upload()},{"hidden_version_retained",strings::history::window::hidden_old_version_still_stored()},{"version_retained",strings::history::window::old_version_still_stored()},{"unsupported_safe_removal",strings::history::window::safe_delete_unavailable()}};
 const auto size=HistoryModel::fileSize(data["bytes"].toInteger())+(pixelDimensions_.isEmpty()?QString{}:" · "+pixelDimensions_);const auto local=data["local"].toObject();
 // Label / value rows: type, output, created, size, file, then the recorded outcomes.
 const auto mime=data["mime"].toString();const auto category=data["category"].toString();
 const bool page=HistoryModel::isPage(data);
 // #2179: an encrypted page says so in its type, as an encrypted row's lock does.
 const QString type=page?(data["encrypted"].toBool()?strings::history::window::encrypted_put_gd_album():strings::history::window::album_type()):category=="images"?strings::history::window::image_type(mime.mid(6).toUpper()):category=="videos"?strings::history::window::recording_type(mime.mid(6).toUpper()):category=="text"?strings::history::window::text_3():mime.isEmpty()?strings::history::window::file_type_row():strings::history::window::file_type_mime(mime);
 auto created=QDateTime::fromString(data["created"].toString(),Qt::ISODateWithMs);if(!created.isValid())created=QDateTime::fromString(data["created"].toString(),Qt::ISODate);
 const auto when=HistoryModel::longTimestamp(created);
 QList<std::pair<QString,QString>> rows;int fileRow=-1;auto row=[&](const QString& label,const QString& value){if(!value.isEmpty())rows.append({label,value});};
 row(strings::history::window::type(),type);row(strings::history::window::destination(),destinationLabel(data));row(strings::history::window::created(),when);row(strings::history::window::size(),size);
 // #2179: a page's size is its content; what the destination stores is about a third more, as text. Its items
 // are listed above, so they need no count.
 if(page){const auto pageBytes=HistoryModel::page(data).value("pageBytes").toInteger();if(pageBytes>0&&data["uploadStatus"]=="uploaded"&&!QStringList{"removed","already_missing"}.contains(data["remoteStatus"].toString()))row(strings::history::window::stored_at_the_destination(),strings::history::window::stored_as_text(HistoryModel::fileSize(pageBytes)));}
 // #2179: what may be at the destination besides the copy put.gd knows, which deleting the page doesn't remove.
 if(page){const auto held=HistoryModel::page(data);
  if(held.value("secondCopy").toBool())row(strings::history::window::second_copy(),strings::history::window::an_earlier_attempt_may_have());
  // #2179 Sol CR-04: an item the check covered whose covered copy couldn't be saved has no copy on this page.
  QStringList lost;for(const auto& value:held.value("items").toArray())if(value.toObject().value("sha256").toString()==QLatin1String("covered-copy-lost"))lost<<"“"+value.toObject().value("name").toString()+"”";
  if(!lost.isEmpty())row(strings::history::window::covered_copy(),strings::history::window::covered_lost(putgd::strings::list(lost,putgd::strings::Conjunction::None)));
  QStringList partials;for(const auto& value:held.value("partials").toArray())partials<<value.toString();
  if(!partials.isEmpty())row(strings::history::window::partial_copies(),partials.size()==1?strings::history::window::partial_copy_at(putgd::strings::list(partials,putgd::strings::Conjunction::None)):strings::history::window::partial_copies_at(putgd::strings::list(partials,putgd::strings::Conjunction::None)));}
 if(const auto name=HistoryModel::shownName(data);name!=title_->text()&&QFileInfo(name).completeBaseName()!=title_->text()){fileRow=int(rows.size());row(strings::history::window::file_field(),name);}
 // The recorded outcomes use the same grid; the type row already
 // names the format. The upload state is a row too unless the line under
 // the title already says it for this file: a batch's line describes the
 // whole capture, and a single file's line can lead with another outcome
 // ("Saved locally" after an interrupted upload).
 // Which rows repeat what the outcome line and the shown no-local-copy note already say is read from their facts'
 // keys (HistoryModel::inspectorRowSaid), never from their words.
 auto said=outcomeSaid_;if(!capabilityHint_->isHidden())for(const auto& key:capabilityHint_->property("says").toStringList())said.insert(key);
 using Row=HistoryModel::InspectorRow;const auto rowSaid=[&](Row which){return HistoryModel::inspectorRowSaid(which,data,said,HistoryModel::inspectorLink(data));};
 const QHash<QString,QString> uploads{{"uploaded",strings::history::window::upload_uploaded()},{"local_only",strings::history::window::local_capture()},{"pending",strings::history::window::waiting_to_upload()},{"uploading",strings::history::window::uploading_2()},{"failed",strings::history::window::upload_failed()},{"unknown",strings::history::window::upload_status_unknown()},{"not_requested",strings::history::window::no_upload_requested()}};
 // #2179: a page that was never built had no upload and no link; its headline already says "Page not shared".
 const bool notShared=page&&HistoryModel::failed(data)&&HistoryModel::failure(data)==HistoryModel::Failure::AlbumNotShared;
 {const auto upload=uploads.value(data["uploadStatus"].toString(),strings::history::window::not_recorded());if(!notShared&&(items_->count()>1||(data["uploadStatus"]!="local_only"&&!data["linkAvailable"].toBool()&&!rowSaid(Row::Upload)&&HistoryModel::remoteStateText(data).isEmpty())))row(strings::history::window::upload_2(),upload);}
 const auto copy=HistoryModel::localCopyUnavailable(data)?strings::history::window::local_file_unavailable():copies.value(local["status"].toString(),strings::history::window::not_recorded()),link=data["uploadStatus"]=="failed"&&data["receipt"].toObject()["objectReference"].toObject().isEmpty()?strings::history::window::not_created_upload_failed():data["linkRefreshable"].toBool()?strings::history::window::expired_refreshes_on_copy():data["linkAvailable"].toBool()?strings::history::window::link_created():data["uploadStatus"]=="uploaded"&&data["error"].toObject()["code"]=="page_link_insecure"?strings::history::window::not_given_out_plain_http():data["linkFinishable"].toBool()?strings::history::window::share_link_not_finished():sharing.value(data["shareStatus"].toString(),strings::history::window::not_recorded());
 if(!page&&(items_->count()>1||(!HistoryModel::localCopyUnavailable(data)&&capabilityHint_->isHidden()&&!rowSaid(Row::LocalCopy))))row(strings::history::window::local_copy(),copy);if(!notShared&&data["uploadStatus"]!="local_only"&&!data["linkAvailable"].toBool()&&(items_->count()>1||!rowSaid(Row::Link)))row(strings::history::window::link(),link);const auto remoteState=data["remoteStatus"].toString();if(!QStringList{"present","not_requested"}.contains(remoteState)&&(items_->count()>1||!rowSaid(Row::Remote)))row(strings::history::window::remote_file(),remote.value(remoteState,strings::history::window::not_recorded()));
 if(!page&&category!="images"&&category!="videos"&&!mime.isEmpty()&&!type.contains(mime))row(strings::history::window::content_type(),mime);
 static_cast<HistorySummary*>(summary_)->setFields(rows,fileRow);summary_->setAccessibleDescription(strings::history::window::details_text(summary_->accessibleDescription(),data["name"].toString(),uploads.value(data["uploadStatus"].toString(),strings::history::window::not_recorded()),copy,link));
}
void HistoryWindow::updatePreviewState(){
 static_cast<HistoryPreview*>(preview_)->clearImage();expandPreview_->hide();
 const auto id=currentDetail_.value("id").toString();const bool supported=currentDetail_.value("category")=="images"||video(currentDetail_);preview_->setVisible(!filmMode_&&supported);previewStatus_->setVisible(!supported&&capabilityHint_->isHidden()&&!HistoryModel::isPage(currentDetail_));previewStatus_->setText(supported?QString{}:strings::history::window::no_preview_file_type());retryPreview_->hide();
 if(supported){if(previewErrors_.contains(id))previewFailure(previewErrors_.value(id));else preview_->setText(strings::history::window::making_a_preview());}updateStage();
}
void HistoryWindow::previewFailure(const Error& error){
 static_cast<HistoryPreview*>(preview_)->clearImage();expandPreview_->hide();
 const auto id=currentDetail_.value("id").toString();previewErrors_.insert(id,error);const bool unsupported=error.code=="preview_unsupported",missing=error.code=="preview_source_missing";preview_->setVisible(!filmMode_&&!unsupported&&!missing);previewStatus_->setVisible(unsupported&&capabilityHint_->isHidden()&&!HistoryModel::isPage(currentDetail_));previewStatus_->setText(strings::history::window::no_preview_file_type());
 if(!unsupported)preview_->setText(missing?strings::history::window::local_original_unavailable():error.code=="previews_disabled"?strings::history::window::previews_are_turned_off():error.message.isEmpty()?strings::history::window::preview_failed():strings::history::window::preview_failed_because(error.message));retryPreview_->setVisible(!unsupported&&!missing&&error.code!="previews_disabled");retryPreview_->setEnabled(previewRequestId_.isEmpty());
 updateStage();
}
void HistoryWindow::updateStage(){
 if(!stage_||!consequence_)return;
 namespace labels=strings::history::window;
 const auto& data=currentDetail_;
 const auto encrypted=data.value("encrypt").toObject();
 QString message;
 if(data.value("uploadStatus")=="local_only")message=labels::link_local();
 else if(data.value("linkAvailable").toBool()){
  if(data.value("encrypted").toBool())message=encrypted["passphrase"].toBool()?labels::link_password():labels::link_key();
 }else if(encrypted["keyForgotten"].toBool())message=labels::link_key_missing();
 else if(data.value("shareStatus")=="private"&&data.value("uploadStatus")=="uploaded")message=labels::link_private();
 else if(data.value("uploadStatus")=="uploaded")message=labels::link_missing();
 const bool silver=Theme::silver()||filmMode_;
 const bool secret=silver&&data.value("encrypted").toBool();
 findChild<QWidget*>("historyPrivacy")->setVisible(secret);
 const bool standalone=silver&&(secret||data.value("uploadStatus")=="local_only");
 auto* linkBar=link_->parentWidget();
 linkBar->layout()->setContentsMargins(standalone?0:space(Space::s),0,0,0);
 linkBar->setProperty("standalone",standalone);copy_->setProperty("standalone",standalone);
 if(!data.isEmpty())link_->setVisible(!secret&&data.value("linkAvailable").toBool());
 consequence_->setText(message);
 consequence_->setVisible(silver&&!message.isEmpty());
 findChild<QWidget*>("historyLinkRule")->setVisible(!linkBar->isHidden()||!consequence_->isHidden()||secret);
 const int count=table_->selectionModel()->selectedRows().size();
 const auto* picture=static_cast<HistoryPreview*>(preview_);
 const auto hint=!count?labels::stage_empty():count>1?labels::stage_selection():
  !picture->image.isNull()?labels::stage_help():!picture->text().isEmpty()?picture->text():labels::stage_unavailable();
 const auto image=filmMode_&&count==1?picture->image:QImage{};
 stage_->showImage(image,hint,storedPreview_);
 if(enlargedStage_&&!enlargedStage_->isHidden())
  enlargedStage_->showImage(image,image.isNull()?hint:labels::expanded_preview_of(data["name"].toString()),storedPreview_);
 quickRow_->setVisible(filmMode_&&!model_->busy()&&compact_&&count==1&&!detailsOpen_);
 if(!quickRow_->isHidden()){
  auto* target=retry_->isHidden()?copy_:retry_;
  const auto name=data["name"].toString(selectedRecord()["name"].toString());
  quickTitle_->setText(message.isEmpty()?name:name+QStringLiteral("  ·  ")+message);
  quickTitle_->setToolTip(quickTitle_->text());
  quickAction_->setVisible(!data.isEmpty()&&!target->isHidden());
  quickAction_->setEnabled(target->isEnabled());
  quickAction_->setText(target->text());
  quickAction_->setToolTip(target->toolTip());
  quickAction_->setAccessibleDescription(message);
 }
}
void HistoryWindow::startPreview(){
 if(pendingPreviewPath_.isEmpty()||!isVisible()||previewLoading_)return;
 const auto path=std::exchange(pendingPreviewPath_,{});const auto original=currentDetail_.value("local").toObject()["status"]=="saved"?currentDetail_.value("local").toObject()["path"].toString():QString{};const auto seq=selectionRequest_;const auto itemId=currentDetail_.value("id").toString();const bool isVideo=video(currentDetail_);previewLoading_=true;auto image=std::make_shared<QImage>();previewCancelled_=std::make_shared<std::atomic_bool>(false);auto cancelled=previewCancelled_;
 // Verify the exact bytes we decode. A saved pathname can now name a
 // replacement file, and a persistent thumbnail is not proof of its identity.
 const auto hash=currentDetail_.value("sha256").toString().toLatin1();
 const bool full=currentDetail_.value("category")=="images"&&!isVideo&&hash.size()==64&&!original.isEmpty();
 session_.background([path,original,image,cancelled,full,hash,isVideo](Error&){
  if(full&&!cancelled->load()){
   constexpr int limit=32*1024*1024;
   QFile file(original);
   const QFileInfo info(file);
   if(info.isFile()&&!info.isSymLink()&&info.size()<=limit&&file.open(QIODevice::ReadOnly)){
    auto bytes=file.read(limit+1);
    if(bytes.size()<=limit&&QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex()==hash){
     QBuffer source(&bytes);source.open(QIODevice::ReadOnly);
     const auto format=bytes.startsWith("\x89PNG")?"png":bytes.startsWith("\xff\xd8")?"jpeg":"";
     QImageReader reader(&source,format);reader.setAutoDetectImageFormat(false);reader.setAutoTransform(true);
     const auto size=reader.size();
     if(*format&&size.isValid()&&qint64(size.width())*size.height()<=16000000&&!cancelled->load()){
      if(size.width()>2560||size.height()>1600)reader.setScaledSize(size.scaled(2560,1600,Qt::KeepAspectRatio).expandedTo(QSize(1,1)));
      *image=reader.read();
      if(!image->isNull())return QJsonObject{{"width",size.width()},{"height",size.height()},{"original",true}};
     }
    }
   }
  }
  if(cancelled->load())return QJsonObject{};
  const QFileInfo entry(path);
  if(!isVideo&&entry.dir().dirName()=="previews"&&!QFileInfo(entry.path()).isSymLink()){
   const QFileInfo detail(entry.path()+"/detail/"+entry.fileName());
   if(detail.isFile()&&!detail.isSymLink()&&!QFileInfo(detail.path()).isSymLink()&&detail.size()<=preview::maxBytes){
    QImageReader detailed(detail.filePath(),"png");detailed.setAutoDetectImageFormat(false);
    const auto size=detailed.size();
    if(size.isValid()&&qMax(size.width(),size.height())<=preview::highEdge){
     *image=detailed.read();if(!image->isNull())return QJsonObject{};
    }
   }
  }
  QFileInfo f(path);if(!f.isFile()||f.size()>preview::maxBytes)return QJsonObject{};QImageReader reader(path);preparePreviewReader(reader,path);auto s=reader.size();if(!s.isValid()||qint64(s.width())*s.height()>16000000)return QJsonObject{};
  // Keep the existing presentation size for old thumbnails and video posters.
  // Preserve larger image previews for Filmstrip and the expanded viewer.
  const bool thumbnail=qMax(s.width(),s.height())==preview::lowEdge;
  const auto target=isVideo||thumbnail?s.scaled(900,540,Qt::KeepAspectRatio).expandedTo(QSize(1,1)):preview::target(s,preview::highEdge);
  if(target!=s)reader.setScaledSize(target);
  const auto length=reader.text(HistoryModel::durationKey);*image=reader.read();if(!length.isEmpty())image->setText(HistoryModel::durationKey,length);
  QJsonObject metadata;if(!original.isEmpty()&&QFileInfo(original).isFile()&&QFileInfo(original).size()<=32*1024*1024){QImageReader originalReader(original);preparePreviewReader(originalReader,original);const auto size=originalReader.size();if(size.isValid()){metadata["width"]=size.width();metadata["height"]=size.height();}}return metadata;
 },this,[g=QPointer<HistoryWindow>(this),seq,image,path,itemId,isVideo,cancelled](Error,QJsonObject metadata){if(!g)return;g->previewLoading_=false;
  if(cancelled->load()){g->startPreview();return;}
  // A reload of the same item while the file was read still wants it.
  if(g->isVisible()&&(seq==g->selectionRequest_||(!itemId.isEmpty()&&itemId==g->selectedItemId_))){if(image->isNull())g->previewFailure({"preview_failed",strings::history::window::the_stored_preview_couldnt_be(),{}});else{g->storedPreview_=!metadata["original"].toBool();
   g->previewErrors_.remove(itemId);g->retryPreview_->hide();g->preview_->setVisible(!g->filmMode_);static_cast<HistoryPreview*>(g->preview_)->setImage(*image,isVideo);const auto length=HistoryModel::duration(image->text(HistoryModel::durationKey).toLongLong());if(isVideo&&!length.isEmpty()){g->pixelDimensions_=length;g->updateSummary();g->inspectSelectedDeletion();}g->updateInspectorLayout();g->shownItemId_=itemId;g->shownPreviewPath_=path;}if(metadata["width"].toInt()>0){g->pixelDimensions_=strings::history::window::pixel_size(metadata["width"].toInt(),metadata["height"].toInt());g->updateSummary();g->inspectSelectedDeletion();}}g->startPreview();});
}
bool HistoryWindow::previewMissing(const QJsonObject& detail)const{
 const auto category=detail["category"].toString(),id=detail["id"].toString(),path=detail["previewPath"].toString();
 return !id.isEmpty()&&(category=="images"||category=="videos")&&!previewRefused_.contains(id)&&(path.isEmpty()||!QFileInfo(path).isFile());
}
void HistoryWindow::refreshPreview(const QString& id,bool remote,const QString& job){
 namespace labels=strings::history::window;
 QJsonObject params{{"action","status"}};
 if(job.isEmpty()){
  notice(labels::preview_work());
  params={{"action","refresh"},{"id",id},{"allowRemote",remote}};
 }
 session_.request("history.previews",params,this,[this,id,remote,job](Error error,QJsonObject result){
  if(error){notice(error.message);return;}
  const auto ticket=result["jobId"].toString();
  if(ticket.isEmpty()||(!job.isEmpty()&&ticket!=job))return;
  if(result["state"]=="running"){
   QTimer::singleShot(300,this,[this,id,remote,ticket]{refreshPreview(id,remote,ticket);});return;
  }
  if(!remote&&result["remote"].toInt()){
   if(!isVisible()||selectedItemId_!=id){dismissNotice();return;}
   if(Ui::confirm(this,labels::download_preview(),labels::download_notice(),labels::download_once()))refreshPreview(id,true);
   else dismissNotice();
   return;
  }
  if(!result["restored"].toInt()){notice(result["message"].toString(labels::the_stored_preview_couldnt_be()));return;}
  previewRefused_.remove(id);previewErrors_.remove(id);model_->releaseThumbnails();
  shownItemId_.clear();refresh();notice(labels::preview_restored());
 });
}
void HistoryWindow::requestPreview(){
 const auto id=currentDetail_.value("id").toString();if(!isVisible()||!previewRequestId_.isEmpty()||(!previewRetry_&&!previewMissing(currentDetail_)))return;
 previewRequestId_=id;retryPreview_->hide();preview_->setText(strings::history::window::making_a_preview());
 QJsonObject previewParams{{"id",id}};if(std::exchange(previewRetry_,false))previewParams["retry"]=true;
 session_.request("history.preview",previewParams,this,[g=QPointer<HistoryWindow>(this),id](Error e,QJsonObject result){
  if(!g)return;
  g->previewRequestId_.clear();const bool current=g->currentDetail_.value("id")==id;
  if(e){
   // Fail-soft: no status message. A refused item is not asked for again in
   // this window; a busy queue or a running upload may change.
   if(!QStringList{"preview_busy","preview_paused","operation_active","client_timeout","initializing"}.contains(e.code)){g->previewRefused_.insert(id);g->previewErrors_.insert(id,e);}
   if(current&&g->preview_->pixmap().isNull())g->previewFailure(e);
  }else{
   const auto path=result["previewPath"].toString();g->model_->reloadThumbnail(path);
   if(current){g->pendingPreviewPath_=path;g->startPreview();}
  }
  // The selection moved on while this one was being made.
  if(!current&&g->previewMissing(g->currentDetail_))g->previewRequestTimer_->start();
 });
}
void HistoryWindow::releasePreview(){previewRequestTimer_->stop();if(previewCancelled_)previewCancelled_->store(true);pendingPreviewPath_.clear();shownItemId_.clear();shownPreviewPath_.clear();++selectionRequest_;static_cast<HistoryPreview*>(preview_)->clearImage();stage_->showImage({},{},false);expandPreview_->hide();leaveStage();if(expandedPreview_)expandedPreview_->close();model_->releaseThumbnails();}
void HistoryWindow::leaveStage(){
 if(!enlargedStage_||enlargedStage_->isHidden())return;
 enlargedStage_->hide();
 enlargedStage_->showImage({}, {}, false);
 findChild<QWidget*>("historyContent")->show();
 updateInspectorLayout();
 if(isVisible()){
  auto* target=previewReturn_&&previewReturn_->isVisible()?previewReturn_.data():strip_;
  target->setFocus(Qt::OtherFocusReason);
 }
 previewReturn_.clear();
 emit viewStateChanged();
}
bool HistoryWindow::expandPreview(){
 const auto* source=static_cast<HistoryPreview*>(preview_);if(source->image.isNull())return false;
 if(expandedPreview_&&expandedPreview_->isVisible()){expandedPreview_->raise();expandedPreview_->activateWindow();return true;}
 if(filmMode_){
  if(!enlargedStage_){
   enlargedStage_=new HistoryStage(this);
   enlargedStage_->setObjectName("historyEnlargedStage");
   enlargedStage_->setProperty("expanded",true);
   enlargedStage_->step=[this](int delta){
    const auto target=model_->index(strip_->currentIndex().row()+delta);
    if(target.isValid()){
     strip_->setCurrentIndex(target);
     strip_->scrollTo(target);
    }
   };
   enlargedStage_->setAccessibleName(strings::history::window::close_preview());
   enlargedStage_->setToolTip(strings::history::window::stage_return());
   layout()->addWidget(enlargedStage_);
   connect(enlargedStage_,&QPushButton::clicked,this,&HistoryWindow::leaveStage);
  }else if(!enlargedStage_->isHidden())return true;
  previewReturn_=focusWidget();
  findChild<QWidget*>("historyContent")->hide();
  enlargedStage_->showImage(source->image,strings::history::window::expanded_preview_of(currentDetail_["name"].toString()),storedPreview_);
  enlargedStage_->show();
  enlargedStage_->setFocus(Qt::OtherFocusReason);
  findChild<QAction*>("historyDetailsEscape")->setEnabled(true);
  emit viewStateChanged();
  return true;
 }
 auto* dialog=new Ui::ViewerDialog(this,strings::history::window::preview_title(currentDetail_["name"].toString()));
 expandedPreview_=dialog;
 dialog->setObjectName("historyExpandedPreview");
 dialog->setAttribute(Qt::WA_DeleteOnClose);
 dialog->setWindowModality(Qt::WindowModal);
 auto* header=dialog->header();
 auto* box=dialog->contentLayout();
 auto* picture=new HistoryPreview(dialog);picture->setObjectName("historyExpandedImage");picture->setAccessibleName(strings::history::window::expanded_preview_of(currentDetail_.value("name").toString()));picture->setAlignment(Qt::AlignCenter);picture->setMinimumSize(120,120);picture->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);Ui::role(picture,"well");picture->setImage(source->image,source->recording);box->addWidget(picture,1);
 auto* close=new QPushButton(strings::history::window::close_preview(),dialog);close->setObjectName("closeHistoryPreview");close->setVisible(!Ui::WindowHeader::customFrame());close->setDefault(!close->isHidden());box->addWidget(close,0,Qt::AlignRight);connect(close,&QPushButton::clicked,dialog,&QDialog::accept);
 const QPointer<QWidget> returnFocus=preview_;connect(dialog,&QDialog::finished,this,[this,returnFocus]{QTimer::singleShot(0,this,[this,returnFocus]{if(!isVisible())return;auto* target=returnFocus&&returnFocus->isVisible()?returnFocus.data():preview_;if(target->isVisible()){window()->activateWindow();target->setFocus(Qt::OtherFocusReason);}});emit viewStateChanged();});
 const int overhead=2*space(Space::l)+header->compactHeight()+(close->isHidden()?2:space(Space::m)+close->sizeHint().height());const auto plan=Ui::planExpandedPreview(source->image.size(),screen()?screen()->availableGeometry().size():QSize(),screen()?screen()->geometry().size():QSize(),2*space(Space::l),overhead,Ui::scaled(900),Ui::scaled(640));picture->setMinimumSize(qMin(120,plan.picture.width()),qMin(120,plan.picture.height()));box->setAlignment(picture,{});dialog->resize(plan.dialog);dialog->show();if(close->isVisible())close->setFocus(Qt::OtherFocusReason);else picture->setFocus(Qt::OtherFocusReason);emit viewStateChanged();return true;
}
void HistoryWindow::dismissSavedCopy(){savedCopyDismissed_=true;updateSavedCopy();emit viewStateChanged();}
void HistoryWindow::updateSavedCopy(){savedCopy_->setVisible(!savedPath_.isEmpty()&&!savedCopyDismissed_);savedLabel_->setText(strings::history::window::saved_named(QFileInfo(savedPath_).fileName()));savedLabel_->setToolTip(savedPath_);savedLabel_->setAccessibleDescription(savedPath_);}
void HistoryWindow::copySavedPath(){if(savedPath_.isEmpty())return;QApplication::clipboard()->setText(savedPath_);Ui::feedback(status_,strings::history::window::saved_copy_path_copied());}
void HistoryWindow::showSavedCopy(){
 if(savedPath_.isEmpty())return;const auto path=savedPath_;host::showInFolder(path,[g=QPointer<HistoryWindow>(this),path](const QJsonObject& result){if(!g||g->savedPath_!=path)return;g->savedFolderResult_=result;if(!result["opened"].toBool())g->localError("history","folder_unavailable",strings::history::window::couldnt_open_the_saved_copys());emit g->viewStateChanged();});
}
void HistoryWindow::hideEvent(QHideEvent* event){dismissNotice();if(auto* menu=findChild<QMenu*>("historyManagementMenu"))menu->close();releasePreview();RetainedWindow::hideEvent(event);}
void HistoryWindow::showEvent(QShowEvent* event){
 RetainedWindow::showEvent(event);selectionChanged();table_->viewport()->update();
 if(filmMode_&&strip_->isVisible())strip_->setFocus(Qt::OtherFocusReason);
}
void HistoryWindow::exportLocal(bool image){
 if(image){const auto record=selectedRecord();if(record.isEmpty())return;session_.request("history.copyImage",{{"id",record["id"]}},this,[g=QPointer<HistoryWindow>(this)](Error e,QJsonObject){if(g)g->notify(e,strings::history::window::original_image_copied());});return;}

 if(copyJob_["status"]=="saving"||chooser_->isOpen())return;
 const auto historyId=currentDetail_.value("id").toString();const auto local=currentDetail_.value("local").toObject();const auto path=local["path"].toString();if(local["status"]!="saved"||!QFileInfo(path).isFile())return;
 chooser_->open({FileDialog::Mode::Save,putgd::strings::core::window::title(strings::history::window::save_original_file_as_topic()),{},currentDetail_.value("name").toString(),{}},[this,path,historyId](const FileDialog::Result& result){
  if(result.failed()){localError("history","file_dialog_failed",result.error);return;}
  if(!result.chosen())return;const auto destination=result.path;if(QFileInfo(destination).absoluteFilePath()==QFileInfo(path).absoluteFilePath()){Ui::feedback(status_,strings::history::window::is_already_the_saved_local());return;}
  const auto filename=QFileInfo(destination).fileName();const auto job=QUuid::createUuid().toString(QUuid::WithoutBraces);copyJob_={{"id",job},{"historyId",historyId},{"filename",filename},{"path",QFileInfo(destination).absoluteFilePath()},{"status","saving"}};saveAs_->setEnabled(false);Ui::feedback(status_,strings::history::window::saving_named(filename));emit viewStateChanged();
  session_.background([path,destination](Error& e){QFile source(path);QSaveFile target(destination);if(!source.open(QIODevice::ReadOnly)||!target.open(QIODevice::WriteOnly)){e={"file_copy",strings::history::window::couldnt_open_the_original_selected(),{}};return QJsonObject{};}while(!source.atEnd()){const auto bytes=source.read(1024*1024);if(bytes.isEmpty()&&source.error()!=QFileDevice::NoError){e={"file_copy",strings::history::window::couldnt_read_the_saved_original(),{}};return QJsonObject{};}if(target.write(bytes)!=bytes.size()){e={"file_copy",strings::history::window::couldnt_write_the_selected_destination(),{}};return QJsonObject{};}}if(!target.commit())e={"file_copy",strings::history::window::couldnt_finish_saving_the_original(),{}};return QJsonObject{};},this,[g=QPointer<HistoryWindow>(this),destination,filename,job](Error e,QJsonObject){if(!g||g->copyJob_["id"]!=job)return;g->copyJob_["status"]=e?"failed":"saved";g->copyJob_["error"]=e?QJsonObject{{"code",e.code},{"message",e.message}}:QJsonObject{};g->saveAs_->setEnabled(g->currentDetail_.value("local").toObject()["status"]=="saved"&&QFileInfo(g->currentDetail_.value("local").toObject()["path"].toString()).isFile());if(e)g->localError("history",e.code,strings::history::window::couldnt_save_copy(filename,e.message),g->copyJob_["historyId"].toString());else Ui::feedback(g->status_,{});if(!e){g->savedPath_=QFileInfo(destination).absoluteFilePath();g->savedCopyDismissed_=false;g->savedFolderResult_={};g->updateSavedCopy();}emit g->viewStateChanged();});
 });
}
void HistoryWindow::saveAsDialogCommand(const QString& action,const QString& id,std::function<void(Error,QJsonObject)> reply){
 if(action=="inspect"){reply({},chooser_->state());return;}
 if(action=="cancel"){chooser_->cancel();reply({},chooser_->state());return;}
 if(copyJob_["status"]=="saving"){reply({"history_copy_pending",strings::history::window::wait_the_current_copy_to(),{}},historyState());return;}
 if(chooser_->isOpen()){reply({"file_dialog_open",strings::history::window::save_as_is_already_open(),{}},chooser_->state());return;}
 auto click=[this,reply](bool loaded){
  if(!loaded||!saveAs_->isEnabled()){reply({"history_save_unavailable",strings::history::window::save_as_needs_a_selected(),{}},{});return;}
  exportLocal(false);reply({},chooser_->state());
 };
 if(id.isEmpty()){click(!currentDetail_.isEmpty());return;}
 for(int row=0;row<model_->rowCount();++row){
  const auto group=model_->record(row);bool match=group["operationId"]==id;
  for(const auto& v:group["records"].toArray())match|=v.toObject()["id"]==id;
  if(!match)continue;
  const bool selected=table_->selectionModel()->selectedRows()==QModelIndexList{model_->index(row)};
  if(selected&&!currentDetail_.isEmpty()){click(true);return;}
  // Selecting starts the detail request; Save as is clicked once it arrives.
  table_->selectionModel()->select(model_->index(row),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);table_->setCurrentIndex(model_->index(row));
  afterDetail_=click;return;
 }
 reply({"history_row_not_found",strings::history::window::that_file_not_on_page(),{{"id",id}}},{});
}
void HistoryWindow::changeSharing(const QString& action){
 const auto file=selectedRecord();if(file.isEmpty()||sharingAccepting_||sharingTimer_->isActive()||revokeReading_)return;
 const auto historyId=file["id"].toString();
 // #2179: Revoke link… names the live pages that keep a copy of this item, read fresh before it asks. It stays
 // disabled while that read runs, and a failed read reports its error instead of asking without the line.
 if(action=="revoke"){
  revokeReading_=true;revoke_->setEnabled(false);emit viewStateChanged();
  session_.request("history.detail",{{"id",historyId}},this,[g=QPointer<HistoryWindow>(this),file,historyId](Error e,QJsonObject data){
   if(!g)return;g->revokeReading_=false;emit g->viewStateChanged();
   const auto restore=[g]{g->revoke_->setEnabled(!g->sharingAccepting_&&!g->sharingTimer_->isActive()&&canRevokeHistoryLink(g->currentDetail_));};
   if(e){g->notify(e);restore();return;}
   if(g->selectedRecord().value("id")!=historyId){restore();return;}
   const auto pages=pagesLine({data.value("onPages").toArray()},1).join(" ");
   if(!Ui::confirm(g,strings::history::window::revoke_share_link_topic(),strings::history::window::revoke_confirm(file["name"].toString(),g->destinationLabel(file))+(pages.isEmpty()?QString():"\n"+pages),strings::history::window::revoke_link_button(),true)){restore();return;}
   g->startSharing("revoke",historyId);
  });
  return;
 }
 startSharing(action,historyId);
}
void HistoryWindow::startSharing(const QString& action,const QString& historyId){
 if(sharingAccepting_||sharingTimer_->isActive())return;
 sharingAccepting_=true;emit viewStateChanged();for(auto* button:{share_,revoke_,inspectLink_})button->setEnabled(false);
 const auto method=action=="create"?"history.share":action=="revoke"?"history.revokeLink":"history.inspectLink";
 session_.request(method,{{"id",historyId}},this,[g=QPointer<HistoryWindow>(this)](Error e,QJsonObject data){
  if(!g)return;
  g->sharingAccepting_=false;emit g->viewStateChanged();
  if(e){g->notify(e);g->selectionChanged();return;}
  g->sharingId_=data["shareOperationId"].toString();g->sharingStopped_=false;g->sharingFeedback_.clear();g->sharingAnnounce_=true;emit g->viewStateChanged();g->sharingTimer_->start();g->pollSharing();
 });
}
void HistoryWindow::pollSharing(){
 if(sharingPollActive_)return;
 if(sharingId_.isEmpty()){sharingTimer_->stop();return;}sharingPollActive_=true;const auto id=sharingId_;
 session_.request("share.inspect",{{"id",id}},this,[g=QPointer<HistoryWindow>(this),id](Error e,QJsonObject data){
  if(!g)return;
  g->sharingPollActive_=false;if(id!=g->sharingId_)return;
  if(e){g->sharingFeedback_.clear();g->sharingFeedbackError_=false;if(std::exchange(g->sharingAnnounce_,false))g->notify(e);g->sharingId_.clear();g->sharingTimer_->stop();emit g->viewStateChanged();g->refresh();return;}
  const auto state=data["state"].toString();g->sharingStopped_=state=="interrupted";
  // Seen running here: its outcome is news when it ends, even after History reopened.
  if(state=="running"||state=="accepted"){g->sharingAnnounce_=true;return;}
  g->sharingTimer_->stop();const auto error=data["error"].toObject();
  // A failed link change shows briefly, with its entry in the error log (#1753); it is not kept
  // with the item, so reopening History never shows it again. A finished one stays as the link's status.
  if(!error["code"].toString().isEmpty()){g->sharingFeedback_.clear();g->sharingFeedbackError_=false;if(std::exchange(g->sharingAnnounce_,false))g->showError(strings::history::window::link_state(error["message"].toString(data["status"].toString())),QJsonObject{{"historyId",data["historyId"]},{"kind","share_link"}});}
  else{g->sharingAnnounce_=false;g->sharingFeedback_=linkStateFeedback(data["status"].toString());g->sharingFeedbackError_=false;Ui::feedback(g->status_,g->sharingFeedback_);}
  // Its outcome is known: a reopened History doesn't look it up again.
  if(!g->sharingStopped_){g->sharingId_.clear();emit g->viewStateChanged();}
  g->refresh();
 });
}
void HistoryWindow::prepareDelete(){const auto file=selectedRecord();if(!file.isEmpty())prepareDelete({file["id"].toString()},0);}
// Exact IDs go to delete.prepare; the confirmation shows its targets and
// confirms with that preparation's own acknowledgement.
void HistoryWindow::prepareDelete(const QStringList& ids,int skipped){
 if(ids.isEmpty())return;QHash<QString,QString> names;QSet<QString> pages;for(int row=0;row<model_->rowCount();++row)for(const auto& v:model_->record(row)["records"].toArray())if(ids.contains(v.toObject()["id"].toString())){names[v.toObject()["id"].toString()]=v.toObject()["name"].toString();if(HistoryModel::isPage(v.toObject()))pages.insert(v.toObject()["id"].toString());}
 session_.request("delete.prepare",{{"ids",QJsonArray::fromStringList(ids)}},this,[g=QPointer<HistoryWindow>(this),ids,names,skipped,pages](Error e,QJsonObject preview){
  if(!g)return;if(e){const auto name=names.value(e.details["historyId"].toString());g->showError(name.isEmpty()?e.message:strings::history::window::named_failure(name,e.message),errorTarget(e,e.details["historyId"].toString(),"deletion"));return;}
  g->deletionNames_=names;QPointer<QDialog> dialog=deletionConfirmation(g,preview,names,g->session_.document()["profiles"].toArray(),skipped,pages);const int result=dialog->exec();if(!g)return;const auto forgetIds=dialog?dialog->property("forgetIds").toJsonArray():QJsonArray{};delete dialog.data();
  // #1759: Remove from History only, for files whose destination was removed.
  if(result==forgetResult){g->session_.request("history.forget",{{"ids",forgetIds}},g,[g,count=forgetIds.size()](Error e,QJsonObject r){if(!g)return;if(e)g->notify(e);else if(r["removed"].toInt()==count)Ui::feedback(g->status_,count==1?strings::history::window::forgot_one():strings::history::window::removed_from_history_the_files());else g->notice(strings::history::window::forgot_some(r["removed"].toInt(),count));g->refresh();});return;}
  const bool accepted=result==QDialog::Accepted;if(!accepted)return;
  g->deleteAccepting_=true;emit g->viewStateChanged();g->session_.request("delete.confirm",{{"ids",QJsonArray::fromStringList(ids)},{"acknowledgement",preview["acknowledgement"]}},g,[g](Error failure,QJsonObject data){if(!g)return;g->deleteAccepting_=false;emit g->viewStateChanged();g->notify(failure,strings::history::window::deletion_started_results_will_update(),StatusNote::DeletionAccepted);if(!failure){g->deletionId_=data["deleteOperationId"].toString();g->deletionAnnounce_=true;emit g->viewStateChanged();g->deletionTimer_->start();}});
 });
}
namespace {
// Where a receipt's original target lives: the destination's name now, its
// service and the bucket or folder recorded at upload.
QString originalDestination(const QJsonObject& receipt,const QJsonArray& profiles){
 const auto d=receipt["destination"].toObject();const auto provider=d["providerId"].toString();const auto settings=d["settings"].toObject();
 const QString service=provider=="s3"?"S3":provider=="backblaze-b2"?"Backblaze B2":provider=="cloudflare-r2"?"Cloudflare R2":provider=="proton-drive"?"Proton Drive":provider=="custom-http"?strings::history::window::custom_uploader():provider=="nextcloud"?"Nextcloud":provider=="webdav"?"WebDAV":provider=="sftp"?"SFTP":provider=="gcs"?"Google Cloud Storage":provider=="google-drive"?"Google Drive":provider=="dropbox"?"Dropbox":provider=="uguu"?"Uguu":provider=="catbox"?"Catbox":provider=="litterbox"?"Litterbox":provider=="imgur"?"Imgur":provider;QString label;
 for(const auto& v:profiles)if(v.toObject()["id"]==d["profileId"]&&!d["profileId"].toString().isEmpty())label=v.toObject()["label"].toString();
 QStringList parts{label.isEmpty()?service:label};
 if(!settings["bucket"].toString().isEmpty())parts<<settings["bucket"].toString();if(!settings["folderName"].toString().isEmpty())parts<<settings["folderName"].toString();
 return parts.join(" · ");
}
}
QDialog* HistoryWindow::deletionConfirmation(QWidget* parent,const QJsonObject& preparation,const QHash<QString,QString>& names,const QJsonArray& profiles,int skipped,const QSet<QString>& pages){
 
 auto* dialog=new QDialog(parent);dialog->setObjectName("confirmAction");dialog->setWindowTitle(putgd::strings::core::window::title(strings::history::deletion::title()));dialog->setModal(true);Ui::frameDialog(dialog);
 auto* box=new QVBoxLayout(dialog);box->setContentsMargins(space(Space::xl),space(Space::l)+space(Space::xs),space(Space::xl),space(Space::l));box->setSpacing(space(Space::m));const auto targets=preparation["targets"].toArray();
 const auto first=names.value(targets.first().toObject()["historyId"].toString(),strings::history::deletion::this_file());
 auto* heading=new QLabel(targets.size()==1?strings::history::deletion::heading_one(first):strings::history::deletion::heading_files(targets.size()),dialog);heading->setObjectName("deleteConfirmationHeading");heading->setTextFormat(Qt::PlainText);heading->setWordWrap(true);Ui::role(heading,"sectionTitle");box->addWidget(heading);
 const bool proton=std::any_of(targets.begin(),targets.end(),[](const QJsonValue& value){return value.toObject()["receipt"].toObject()["destination"].toObject()["providerId"]=="proton-drive";});
 if(proton){heading->setText(targets.size()==1?strings::history::deletion::heading_proton_one():strings::history::deletion::heading_proton_many());dialog->setWindowTitle(putgd::strings::core::window::title(strings::history::deletion::title_proton()));}
 // #1759: a destination removed from Destinations can't be reached; the file stays where it went.
 QStringList removed,forgettable;int sharing=0;for(const auto& value:targets)if(value.toObject()["destinationRemoved"].toBool()){removed<<value.toObject()["historyId"].toString();if(value.toObject()["forgettable"].toBool())forgettable<<value.toObject()["historyId"].toString();else if(value.toObject()["retainedBy"]=="sharing")++sharing;}
 if(!removed.isEmpty()){heading->setText(removed.size()==1?strings::history::deletion::heading_removed_one(names.value(removed.first(),strings::history::deletion::this_file_start())):strings::history::deletion::heading_removed_many(removed.size()));dialog->setWindowTitle(putgd::strings::core::window::title(strings::history::deletion::title_removed()));}
 // #2179: deleting a page leaves its items alone, and an item on a live page stays on that page.
 QSet<QString> pageTargets;int pageCount=0;
 QStringList pageNames;
 for(const auto& value:targets){const auto target=value.toObject();const auto id=target.value("historyId").toString();if(pages.contains(id)||target.value("mime").toString()==QLatin1String(HistoryModel::pageMime)||target.value("page").isObject()){pageTargets.insert(id);++pageCount;pageNames.append(names.value(id,target.value("name").toString()).trimmed());}}
 // One page is a page, not "each file below"; a batch of pages and files deletes "each item below".
 const bool onePage=targets.size()==1&&pageCount==1;
 // Paragraphs, one per line.
 QStringList consequence{proton?strings::history::deletion::proton():onePage?strings::history::deletion::one_album():!pageCount?strings::history::deletion::each_file():pageCount==targets.size()?strings::history::deletion::each_album():strings::history::deletion::each_item()};
 if(!removed.isEmpty()){
  consequence={removed.size()==1?strings::history::deletion::removed_one():strings::history::deletion::removed_many()};
  if(removed.size()<targets.size())consequence<<strings::history::deletion::others_separately(targets.size()-removed.size());
  // Each record kept says why: an earlier deletion that may have reached the destination, or a link change not settled yet.
  if(removed.size()-forgettable.size()-sharing>0)consequence<<strings::history::deletion::kept_earlier(removed.size()-forgettable.size()-sharing);
  if(sharing>0)consequence<<strings::history::deletion::kept_sharing(sharing);
 }
 if(skipped>0)consequence<<strings::history::deletion::skipped(skipped);
 auto* text=new QLabel(consequence.join('\n'),dialog);text->setObjectName("deleteConfirmationText");text->setTextFormat(Qt::PlainText);text->setWordWrap(true);box->addWidget(text);
 bool unsupported=!removed.isEmpty();QStringList effects;QMap<QString,int> providerCounts;for(const auto& value:targets)++providerCounts[value.toObject()["receipt"].toObject()["destination"].toObject()["providerId"].toString()];
 for(auto it=providerCounts.cbegin();it!=providerCounts.cend();++it){const bool plural=it.value()>1;QString effect;using Effect=QString(*)();const auto said=[plural](Effect one,Effect many){return plural?many():one();};
  if(!removed.isEmpty())break;
  if(it.key()=="proton-drive"){unsupported=true;effect=said([](){return strings::history::deletion::effect_proton_one();},[](){return strings::history::deletion::effect_proton_many();});}
  else if(it.key()=="cloudflare-r2")effect=said([](){return strings::history::deletion::effect_r2_one();},[](){return strings::history::deletion::effect_r2_many();});
  else if(it.key()=="s3"){bool versioned=true;for(const auto& value:targets){const auto receipt=value.toObject()["receipt"].toObject();if(receipt["destination"].toObject()["providerId"]==it.key()&&receipt["objectReference"].toObject()["versionId"].toString().isEmpty())versioned=false;}effect=versioned?said([](){return strings::history::deletion::effect_s3_versions_one();},[](){return strings::history::deletion::effect_s3_versions_many();}):said([](){return strings::history::deletion::effect_s3_one();},[](){return strings::history::deletion::effect_s3_many();});}
  else if(it.key()=="sftp")effect=said([](){return strings::history::deletion::effect_sftp_one();},[](){return strings::history::deletion::effect_sftp_many();});
  else if(it.key()=="backblaze-b2")effect=said([](){return strings::history::deletion::effect_b2_one();},[](){return strings::history::deletion::effect_b2_many();});
  else if(it.key()=="gcs")effect=said([](){return strings::history::deletion::effect_gcs_one();},[](){return strings::history::deletion::effect_gcs_many();});
  else if(it.key()=="google-drive")effect=said([](){return strings::history::deletion::effect_google_drive_one();},[](){return strings::history::deletion::effect_google_drive_many();});
  else if(it.key()=="dropbox")effect=said([](){return strings::history::deletion::effect_dropbox_one();},[](){return strings::history::deletion::effect_dropbox_many();});
  else for(const auto& value:targets){const auto target=value.toObject();if(target["receipt"].toObject()["destination"].toObject()["providerId"]==it.key()&&!target["effect"].toString().isEmpty()&&!effects.contains(target["effect"].toString()))effects.append(target["effect"].toString());}
  if(!effect.isEmpty())effects.append(effect);
 }if(!effects.isEmpty()){auto* effect=new QLabel(effects.join("\n"),dialog);effect->setObjectName("deleteConfirmationEffect");effect->setTextFormat(Qt::PlainText);effect->setWordWrap(true);Ui::role(effect,"secondary");box->addWidget(effect);}
 if(pageCount&&targets.size()>1&&removed.isEmpty()&&!proton)heading->setText(strings::history::deletion::heading_items(targets.size()));
 // A page in this deletion gets its own sentence after the pages that keep their copies, since its own
 // deletion can fail; this goes right after what the deletion does, before the provider's mechanics.
 {QStringList lines;QList<QJsonArray> onPages;int items=0;bool alsoItems=false;
  QStringList itemNames;
  for(const auto& value:targets){const auto target=value.toObject();if(pageTargets.contains(target.value("historyId").toString()))continue;++items;const auto on=target.value("onPages").toArray();onPages.append(on);itemNames.append(names.value(target.value("historyId").toString()));for(const auto& page:on){const auto o=page.toObject();if(pageTargets.contains(o.value("historyId").toString())){alsoItems=true;if(pageNames.isEmpty()||pageNames.first().isEmpty())pageNames=QStringList{o.value("title").toString().trimmed()};}}}
  // Name the page being deleted: "this page" is ambiguous when an item's other pages are named next.
  if(pageCount)lines<<(alsoItems?(pageCount==1&&!pageNames.value(0).isEmpty()?strings::history::deletion::items_in_named(strings::history::deletion::quoted(pageNames.value(0))):pageCount==1?strings::history::deletion::items_in_that():strings::history::deletion::items_in_those())
                               :pageCount==1?strings::history::deletion::items_keep_one():strings::history::deletion::items_keep_many());
  lines+=pagesLine(onPages,items,pageTargets,targets.size()>1?itemNames:QStringList{});
  // #2179: a selected page that may have a second or partial copy keeps it even when its deletion succeeds.
  {QStringList left;bool seconds=false,partials=false;
   for(const auto& value:targets){const auto target=value.toObject();const auto id=target.value("historyId").toString();if(!pageTargets.contains(id))continue;
    const bool second=target.value("secondCopy").toBool(),partial=target.value("partialCopy").toBool();if(!second&&!partial)continue;
    seconds|=second;partials|=partial;const auto title=names.value(id).trimmed();left<<(title.isEmpty()?strings::history::deletion::an_untitled_album():strings::history::deletion::quoted(title));}
   if(left.size()==1)lines<<(seconds&&partials?strings::history::deletion::left_both(left.first()):seconds?strings::history::deletion::left_second(left.first()):strings::history::deletion::left_partial(left.first()));
   else if(!left.isEmpty())lines<<(seconds&&partials?strings::history::deletion::left_both_many(left.size()):seconds?strings::history::deletion::left_seconds_many(left.size()):strings::history::deletion::left_partials_many(left.size()));}
  // One label per paragraph, closer to each other than to the rest of the dialog.
  if(!lines.isEmpty()){auto* note=new QWidget(dialog);note->setObjectName("deleteConfirmationPages");auto* paragraphs=new QVBoxLayout(note);paragraphs->setContentsMargins(0,0,0,0);paragraphs->setSpacing(space(Space::s));
   for(const auto& line:std::as_const(lines)){auto* label=new QLabel(line,note);label->setObjectName("deleteConfirmationPagesLine");label->setTextFormat(Qt::PlainText);label->setWordWrap(true);paragraphs->addWidget(label);}
   note->setAccessibleName(lines.join(" "));box->insertWidget(box->indexOf(text)+1,note);}}
 // Every exact target, scrollable so a large selection keeps the dialog bounded.
 auto* list=new QWidget;auto* rows=new QVBoxLayout(list);rows->setContentsMargins(0,space(Space::m),0,space(Space::m));rows->setSpacing(space(Space::m));rows->setAlignment(Qt::AlignTop);
 for(int index=0;index<targets.size();++index){
  const auto target=targets[index].toObject();const auto receipt=target["receipt"].toObject();const auto reference=receipt["objectReference"].toObject();
  if(index)rows->addWidget(Ui::rule(list));auto* grid=new QGridLayout;grid->setHorizontalSpacing(space(Space::m));grid->setVerticalSpacing(space(Space::xs));grid->setColumnStretch(1,1);
  auto* name=new QLabel(names.value(target["historyId"].toString(),target["historyId"].toString()),list);name->setTextFormat(Qt::PlainText);name->setWordWrap(true);Ui::role(name,"strong");grid->addWidget(name,0,0,1,2);
  // Each field says whether its value is technical (monospace); the label's words never decide.
  struct Field {QString label,value;bool mono=true;};
  QList<Field> fields{{strings::history::window::destination(),originalDestination(receipt,profiles),false}};
  if(receipt["destination"].toObject()["providerId"]!="proton-drive"){if(!reference["key"].toString().isEmpty())fields.append({strings::history::deletion::field_key(),reference["key"].toString(),true});
  for(const auto& [key,label]:QList<std::pair<QString,QString>>{{"versionId",strings::history::deletion::field_version()},{"fileId",strings::history::deletion::field_file_version()},{"revisionUid",strings::history::deletion::field_revision()},{"nodeUid",strings::history::deletion::field_node()}})if(!reference[key].toString().isEmpty())fields.append({label,reference[key].toString(),true});
  if(reference["key"].toString().isEmpty()&&fields.size()==1)fields.append({strings::history::deletion::field_target(),receipt["directUrl"].toString().isEmpty()?strings::history::deletion::recorded_target():receipt["directUrl"].toString(),true});
  }
  int line=1;for(const auto& field:fields){auto* l=new QLabel(field.label,list);Ui::role(l,"meta");auto* v=new QLabel(field.value,list);v->setTextFormat(Qt::PlainText);v->setWordWrap(true);v->setTextInteractionFlags(Qt::TextSelectableByMouse);if(field.mono)Ui::role(v,"mono");grid->addWidget(l,line,0,Qt::AlignTop);grid->addWidget(v,line,1);++line;}
  rows->addLayout(grid);
 }
 auto* scroll=new QScrollArea(dialog);scroll->setObjectName("deleteConfirmationTargets");scroll->setAccessibleName(strings::history::deletion::targets_name());scroll->setWidget(list);scroll->setWidgetResizable(true);scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);scroll->setFrameShape(QFrame::NoFrame);Ui::transparentView(scroll);
 scroll->setMinimumHeight(0);box->addWidget(Ui::rule(dialog));box->addWidget(scroll,1);box->addWidget(Ui::rule(dialog));
 auto* toggle=new QToolButton(dialog);toggle->setObjectName("deleteConfirmationDetailsExpanded");toggle->setText(strings::history::deletion::technical());Ui::disclosure(toggle);toggle->setProperty("uiFlush",true);toggle->setAccessibleName(strings::history::deletion::technical_name());box->addWidget(toggle,0,Qt::AlignLeft);
 auto* detailsDialog=new Ui::ViewerDialog(dialog,strings::history::deletion::technical_title());
 auto* detailsBox=detailsDialog->contentLayout();
 auto* details=new QPlainTextEdit(QString::fromUtf8(QJsonDocument(preparation).toJson(QJsonDocument::Indented)),detailsDialog);details->setObjectName("deleteConfirmationDetails");details->setReadOnly(true);details->setLineWrapMode(QPlainTextEdit::NoWrap);Ui::role(details,"diagnostics");details->setAccessibleName(strings::history::deletion::receipt_name());detailsBox->addWidget(details);auto* copyDetails=new QPushButton(strings::history::deletion::copy_technical(),detailsDialog);copyDetails->setObjectName("copyDeletionTechnicalDetails");detailsBox->addWidget(copyDetails);QObject::connect(copyDetails,&QPushButton::clicked,details,[details]{QApplication::clipboard()->setText(details->toPlainText());});detailsDialog->resize(Ui::scaled(520),Ui::scaled(320));
 QObject::connect(toggle,&QToolButton::toggled,detailsDialog,[detailsDialog](bool on){detailsDialog->setVisible(on);});QObject::connect(detailsDialog,&QDialog::finished,toggle,[toggle]{
  toggle->setChecked(false);
  QTimer::singleShot(0,toggle,[toggle]{
   if(!toggle->isVisible())return;
   toggle->window()->activateWindow();
   toggle->setFocus(Qt::OtherFocusReason);
  });
 });
 auto* buttons=new QHBoxLayout;buttons->setSpacing(space(Space::s));buttons->addStretch();auto* cancel=new QPushButton(unsupported?strings::history::deletion::close():strings::history::deletion::cancel(),dialog);cancel->setObjectName("confirmCancel");cancel->setAutoDefault(true);cancel->setDefault(true);buttons->addWidget(cancel);QPushButton* action=nullptr;if(!unsupported){action=new QPushButton(pageCount&&targets.size()==1?strings::history::deletion::delete_album():pageCount?strings::history::deletion::delete_items(targets.size()):strings::history::deletion::delete_files(targets.size()),dialog);action->setObjectName("confirmActionButton");action->setAccessibleName(action->text());action->setAutoDefault(false);Ui::role(action,"danger");buttons->addWidget(action);}box->addLayout(buttons);
 QObject::connect(cancel,&QPushButton::clicked,dialog,&QDialog::reject);if(action)QObject::connect(action,&QPushButton::clicked,dialog,&QDialog::accept);
 if(!forgettable.isEmpty()){
  // Remove from History only: the dialog ends with forgetResult and keeps the IDs to forget.
  auto* forget=new QPushButton(forgettable.size()==1?strings::history::deletion::forget_one():strings::history::deletion::forget_many(forgettable.size()),dialog);forget->setObjectName("forgetHistoryRecords");forget->setAccessibleName(forget->text());forget->setAutoDefault(false);
  buttons->addWidget(forget);dialog->setProperty("forgetIds",QJsonArray::fromStringList(forgettable));QObject::connect(forget,&QPushButton::clicked,dialog,[dialog]{dialog->done(forgetResult);});
 }
 const auto available=(parent?parent->screen():QGuiApplication::primaryScreen())->availableGeometry();const int height=qMax(1,qMin(available.height(),parent?parent->window()->height():available.height())-40),width=qMin(Ui::scaled(560),available.width()-40);box->setSizeConstraint(QLayout::SetNoConstraint);dialog->setMaximumSize(qMin(Ui::scaled(720),available.width()-40),height);// #2179: page lines make the text above the targets taller; the budget keeps every target whole up to the window's height.
dialog->resize(width,qMin(height,Ui::scaled(720)));box->activate();const int targetsHeight=rows->totalHeightForWidth(width-2*space(Space::xl));dialog->resize(width,std::min({height,Ui::scaled(720),dialog->height()-scroll->height()+targetsHeight}));cancel->setFocus(Qt::OtherFocusReason);
 return dialog;
}
void HistoryWindow::inspectSelectedDeletion(){
 const auto id=currentDetail_.value("deleteOperationId").toString(),file=currentDetail_.value("id").toString();if(id.isEmpty()||model_->busy())return;
 session_.request("delete.inspect",{{"id",id}},this,[g=QPointer<HistoryWindow>(this),id,file](Error e,QJsonObject data){if(!g||e||g->model_->busy()||g->currentDetail_.value("id")!=file||g->currentDetail_.value("deleteOperationId")!=id)return;
  QJsonObject item;for(const auto& v:data["items"].toArray())if(v.toObject()["historyId"]==file)item=v.toObject();if(item.isEmpty())return;
  const bool running=data["state"]=="running"||data["state"]=="accepted";const auto state=item["status"].toString();const bool activeTarget=running&&QStringList{"pending","deleting"}.contains(state);const bool retryable=!running&&QStringList{"pending","deleting","failed","unknown","hidden_version_retained","version_retained","unsupported_safe_removal"}.contains(state);
  g->selectedDeletion_=data;auto advanced=g->currentDetail_;advanced["deletion"]=data;g->details_->setPlainText(QString::fromUtf8(QJsonDocument(advanced).toJson(QJsonDocument::Indented)));g->deletionRetry_->setVisible(retryable);g->deletionCancel_->setVisible(activeTarget);g->deletionCancel_->setEnabled(activeTarget);g->deletionCancel_->setToolTip(activeTarget?strings::history::window::cancel_deletion_requests_not_sent():strings::history::window::deletion_has_stopped_requests_already());Ui::role(g->copy_,retryable||activeTarget?"secondary":"primary");g->deletionStatus_->setVisible(activeTarget||retryable);
  const auto name=g->currentDetail_.value("name").toString();const auto reason=item["error"].toObject()["message"].toString();g->deletionStatus_->setText(data["items"].toArray().size()>1?QStringList{reason,strings::history::window::deletion_includes(data["items"].toArray().size())}.join(' '):reason);g->deletionStatus_->setVisible(!g->deletionStatus_->text().isEmpty()&&(activeTarget||retryable));
  g->deletionForget_->setVisible(!running&&!g->currentDetail_.value("destinationRemoved").toBool()&&(state=="unsupported_safe_removal"||state=="version_retained"));g->deletionForget_->setAccessibleName(strings::history::window::forget_named(name));
  g->deletionRetry_->setAccessibleName(strings::history::window::retry_deletion_of(name));g->deletionCancel_->setAccessibleName(strings::history::window::cancel_deletion_of(name));
  const bool locked=retryable&&item["error"].toObject()["code"]=="credential_setup_required";
  // Destination::toJson names the reference "credentials".
  const bool keychain=item["receipt"].toObject()["destination"].toObject()["credentials"].toObject()["mode"]=="keychain";
  g->deletionUnlock_->setVisible(locked&&keychain);g->deletionUnlock_->setAccessibleName(strings::history::window::unlock_for(name));g->deletionDestination_->setVisible(locked&&!keychain);
  Ui::role(g->deletionRetry_,locked?"secondary":"primary");Ui::role(g->deletionUnlock_,"primary");
  if(running){g->deletionId_=id;g->deletionTimer_->start();}emit g->viewStateChanged();
 });
}
// Remove from History only for a deletion that ended without removing the file (#1763): it says first that
// the file may still be there and that put.gd stops tracking it; the record and its saved progress go.
void HistoryWindow::forgetSelectedDeletion(){
 const auto file=currentDetail_.value("id").toString();if(model_->busy()||file.isEmpty()||selectedDeletion_.isEmpty())return;
 QString state;for(const auto& v:selectedDeletion_["items"].toArray())if(v.toObject()["historyId"]==file)state=v.toObject()["status"].toString();
 const auto name="“"+currentDetail_.value("name").toString()+"”";
 const auto why=state=="version_retained"?strings::history::window::its_deletion_left_an_earlier():strings::history::window::not_safely_deleted();
 if(!Ui::confirm(this,strings::history::window::remove_from_history_only_topic(),strings::history::window::forget_confirm(name,why),strings::history::deletion::forget_one(),true))return;
 deletionForget_->setEnabled(false);
 session_.request("history.forget",{{"ids",QJsonArray{file}}},this,[g=QPointer<HistoryWindow>(this)](Error e,QJsonObject r){if(!g)return;g->deletionForget_->setEnabled(true);
  if(e)g->notify(e);else if(r["removed"].toInt()==1)Ui::feedback(g->status_,strings::history::window::removed_from_history_put_gd());else g->notice(strings::history::window::cant_remove_file_from_history());g->refresh();});
}
void HistoryWindow::deletionAction(const QString& method){
 if(model_->busy()||selectedDeletion_.isEmpty()||selectedDeletion_["id"]!=currentDetail_.value("deleteOperationId"))return;
 const auto id=selectedDeletion_["id"].toString();deletionRetry_->setEnabled(false);deletionCancel_->setEnabled(false);
 session_.request(method,{{"id",id}},this,[g=QPointer<HistoryWindow>(this),id](Error e,QJsonObject){if(!g)return;g->deletionRetry_->setEnabled(true);g->deletionCancel_->setEnabled(true);g->notify(e,strings::history::window::deletion_updated_requests_already_sent(),StatusNote::DeletionAccepted);if(!e){g->deletionId_=id;g->deletionAnnounce_=true;g->deletionTimer_->start();}g->refresh();});
}
void HistoryWindow::pollDeletion(){
 if(deletionPollActive_)return;if(deletionId_.isEmpty()){deletionTimer_->stop();return;}
 deletionPollActive_=true;const auto id=deletionId_;
 session_.request("delete.inspect",{{"id",id}},this,[g=QPointer<HistoryWindow>(this),id](Error e,QJsonObject data){
  if(!g)return;g->deletionPollActive_=false;if(g->deletionId_!=id)return;
  if(e){g->deletionTimer_->stop();g->deletionId_.clear();if(std::exchange(g->deletionAnnounce_,false))g->notify(e);emit g->viewStateChanged();return;}
  const bool running=data["state"]=="running"||data["state"]=="accepted";
  // Each item names its file from the journal (#1753), and its destination from its receipt.
  const auto profiles=g->session_.document()["profiles"].toArray();
  QStringList progress,problems,handed;QJsonObject target;QString removedName,removedWhere;int removed=0;
  for(const auto& v:data["items"].toArray()){
   const auto item=v.toObject();const auto state=item["status"].toString(),historyId=item["historyId"].toString();
   auto name=item["name"].toString();if(name.isEmpty())name=g->deletionNames_.value(historyId);name=name.isEmpty()?strings::history::window::a_file():strings::history::deletion::quoted(name);
   const auto where=originalDestination(item["receipt"].toObject(),profiles);
   const auto reason=item["error"].toObject()["message"].toString();
   // A newer deletion of the same file took it over (#1773): its own entry shows that one's outcome, even when this
   // deletion had recorded one of its own for it earlier.
   if(state=="taken_over"||item.contains("takenOverBy"))handed<<strings::history::window::handed_over(name);
   else if(state=="removed"||state=="already_missing"){++removed;removedName=name;removedWhere=where;}
   else if(state=="pending"||state=="deleting")progress<<strings::history::window::deleting_named(name,where);
   else{problems<<(reason.isEmpty()?strings::history::window::couldnt_delete_state(name,where,state):strings::history::window::couldnt_delete(name,where,reason));if(target.isEmpty())target={{"historyId",historyId},{"kind","deletion"}};}
  }
  g->status_->setProperty("deletionDetails",data);
  if(running){
   // Seen running here: its outcome is news when it ends, even after History reopened.
   g->deletionAnnounce_=true;g->deletionProgressShown_=true;
   g->setStatus(progress.isEmpty()?strings::history::window::deleting():progress.join("\n"),StatusNote::DeletionProgress);
  }else{
   g->deletionTimer_->stop();g->deletionId_.clear();
   if(std::exchange(g->deletionProgressShown_,false)&&g->statusNote()==StatusNote::DeletionProgress)Ui::feedback(g->status_,{});
   // A deletion that had already ended when History opened says nothing: the item's own
   // row and inspector show its state, and the error log keeps what went wrong.
   if(std::exchange(g->deletionAnnounce_,false)){
    // The line that said the deletion was accepted is answered by its outcome; another note stays.
    if(g->statusNote()==StatusNote::DeletionAccepted)Ui::feedback(g->status_,{});
    QString done;
    if(removed==1)done=strings::history::window::deleted_one(removedName,removedWhere);
    else if(removed>1)done=strings::history::window::deleted_many(removed);
    if(!handed.isEmpty())done+=(done.isEmpty()?QString():QStringLiteral("\n"))+handed.join("\n");
    if(!problems.isEmpty())g->showError(problems.join("\n")+(handed.isEmpty()?QString():"\n"+handed.join("\n")),target);
    else if(!done.isEmpty())Ui::feedback(g->status_,done);
   }
   g->refresh();
  }
  if(g->currentDetail_.value("deleteOperationId")==id){auto advanced=g->currentDetail_;advanced["deletion"]=data;g->details_->setPlainText(QString::fromUtf8(QJsonDocument(advanced).toJson(QJsonDocument::Indented)));}
  emit g->viewStateChanged();
 });
}
QJsonObject HistoryWindow::saveViewState()const{
 if(deleteAccepting_||sharingAccepting_)return {{"stateError","request_awaiting_acceptance"}};
 const auto& q=model_->query();QJsonObject query{{"limit",q.limit},{"offset",q.offset},{"search",q.search},{"category",q.category},{"mime",q.mime},{"profileId",q.profileId},{"uploadStatus",q.uploadStatus},{"localStatus",q.localStatus},{"remoteStatus",q.remoteStatus},{"from",q.from},{"to",q.to}};QJsonObject filters{{"search",findChild<QLineEdit*>("historySearch")->text()}};for(const auto& key:QStringList{"from","to","mime","profileId","uploadStatus","localStatus","remoteStatus"})filters[key]=findChild<QLineEdit*>("historyFilter"+key)->text();
 return {{"savedPath",savedPath_},{"query",query},{"filters",filters},{"selectedIds",QJsonArray::fromStringList(restoringSelection_?restoreSelection_:selectedIds())},{"selectedItemId",selectedItemId_},{"deletionId",deletionId_},{"sharingId",sharingId_},{"filtersExpanded",allFilters_->isChecked()},{"detailsWanted",detailsWanted_},{"managementExpanded",findChild<QToolButton*>("historyManagementExpanded")->isChecked()},{"receiptExpanded",findChild<QToolButton*>("historyReceiptExpanded")->isChecked()},{"filmstrip",filmMode_},{"gridMode",grid_->isChecked()},{"detailsOpen",detailsOpen_||restoreDetailsOpen_},{"detailsFromGallery",detailsFromGallery_},{"galleryScroll",grid_->isChecked()&&!detailsOpen_&&!restoreScroll_?table_->verticalScrollBar()->value():galleryScroll_},{"listScroll",!grid_->isChecked()&&!detailsOpen_&&!restoreScroll_?table_->verticalScrollBar()->value():listScroll_},{"showCancelled",showCancelled_->isChecked()},{"geometry",QJsonArray{x(),y(),width(),height()}}};
}
bool HistoryWindow::restoreViewState(const QJsonObject& state){
 if(validateUiState({{"schemaVersion",1},{"history",state}}))return false;
 const QSignalBlocker stateSignals(this);savedPath_=state["savedPath"].toString();savedFolderResult_={};updateSavedCopy();searchTimer_->stop();const auto box=state["geometry"].toArray();setGeometry(box[0].toInt(),box[1].toInt(),box[2].toInt(),box[3].toInt());const auto f=state["filters"].toObject();findChild<QLineEdit*>("historySearch")->setText(f["search"].toString());for(const auto& key:QStringList{"from","to","mime","profileId","uploadStatus","localStatus","remoteStatus"})findChild<QLineEdit*>("historyFilter"+key)->setText(f[key].toString());allFilters_->setChecked(state["filtersExpanded"].toBool());detailsWanted_=!state.contains("detailsWanted")||state["detailsWanted"].toBool();findChild<QToolButton*>("historyManagementExpanded")->setChecked(false);findChild<QToolButton*>("historyReceiptExpanded")->setChecked(state["receiptExpanded"].toBool());const bool film=state["filmstrip"].toBool();
 setGridMode(!film&&(state["gridMode"].toBool()||(state["detailsFromGallery"].toBool()&&state["detailsOpen"].toBool())),film);detailsFromGallery_=state["detailsFromGallery"].toBool();restoreDetailsOpen_=state["detailsOpen"].toBool();galleryScroll_=state["galleryScroll"].toInt();listScroll_=state["listScroll"].toInt();restoreScroll_=true;showCancelled_->setChecked(state["showCancelled"].toBool());restoreSelection_.clear();for(auto id:state["selectedIds"].toArray())restoreSelection_.append(id.toString());selectedItemId_=state["selectedItemId"].toString();restoringSelection_=true;deletionId_=state["deletionId"].toString();if(!deletionId_.isEmpty()){deletionTimer_->start();pollDeletion();}sharingId_=state["sharingId"].toString();sharingStopped_=false;sharingFeedback_.clear();sharingTimer_->stop();if(!sharingId_.isEmpty()){sharingTimer_->start();pollSharing();}
 const auto data=state["query"].toObject();UiHistoryQuery q;q.limit=data["limit"].toInt(50);q.offset=data["offset"].toInt();q.search=data["search"].toString();q.category=data["category"].toString();q.mime=data["mime"].toString();q.profileId=data["profileId"].toString();q.uploadStatus=data["uploadStatus"].toString();q.localStatus=data["localStatus"].toString();q.remoteStatus=data["remoteStatus"].toString();q.from=data["from"].toString();q.to=data["to"].toString();{restoringCategory_=true;int row=0;for(int i=0;i<categories_->count();++i)if(categories_->item(i)->data(Qt::UserRole).toString()==q.category)row=i;categories_->setCurrentRow(q.category.isEmpty()&&f["uploadStatus"]=="failed"?5:row);restoringCategory_=false;}if(data["search"]!=f["search"]||data["mime"]!=f["mime"]||data["profileId"]!=f["profileId"]||data["uploadStatus"]!=f["uploadStatus"]||data["localStatus"]!=f["localStatus"]||data["remoteStatus"]!=f["remoteStatus"]||data["from"]!=f["from"]||data["to"]!=f["to"])q.offset=0;q.search=f["search"].toString();q.mime=f["mime"].toString();q.profileId=f["profileId"].toString();q.uploadStatus=f["uploadStatus"].toString();q.localStatus=f["localStatus"].toString();q.remoteStatus=f["remoteStatus"].toString();q.from=f["from"].toString();q.to=f["to"].toString();searchTimer_->stop();updateHeading();model_->setQuery(q);return true;
}
QJsonObject HistoryWindow::historyState()const{
 const auto& q=model_->query();const int rows=table_->selectionModel()->selectedRows().size();QJsonArray actions;
 if(rows>1){if(selectionHasLinks()){actions.append("copyLinks");actions.append("copyMarkdown");}if(pageAction().enabled)actions.append("sharePage");if(!deletableIds().isEmpty())actions.append("delete");actions.append("clearSelection");}
 return {{"query",QJsonObject{{"limit",q.limit},{"offset",q.offset},{"search",q.search},{"category",q.category},{"mime",q.mime},{"profileId",q.profileId},{"uploadStatus",q.uploadStatus},{"localStatus",q.localStatus},{"remoteStatus",q.remoteStatus},{"from",q.from},{"to",q.to}}},
  {"selectionSummary",rows>1?selectionSummaryState_:QJsonObject{}},{"cancelAllConfirmation",QJsonObject{{"open",cancelAllConfirmation_&&cancelAllConfirmation_->isVisible()},{"operationIds",QJsonArray::fromStringList(cancelAllIds_)}}},{"activeOperationCount",model_->activeOperations().size()},{"activeFilters",QJsonArray::fromStringList(activeFilters())},{"filtersLabel",activeFilters().isEmpty()?strings::history::window::filters():strings::history::window::filters_size(activeFilters().size())},{"selectedIds",QJsonArray::fromStringList(selectedIds())},{"selectedRows",rows},{"selectionActions",actions},{"deletableIds",QJsonArray::fromStringList(deletableIds())},{"eligibleLinkIds",QJsonArray::fromStringList(selectedLinkIds())},{"finishableIds",QJsonArray::fromStringList(finishableIds())},
  {"savedPath",savedPath_},{"savedCopyVisible",!savedCopy_->isHidden()},{"copyJob",copyJob_},{"savedCopyFolder",savedFolderResult_},{"previewExpanded",(enlargedStage_&&!enlargedStage_->isHidden())||(expandedPreview_&&expandedPreview_->isVisible())},{"previewSource",static_cast<HistoryPreview*>(preview_)->image.isNull()?"none":storedPreview_?"thumbnail":"local"},{"canExpandPreview",!static_cast<HistoryPreview*>(preview_)->image.isNull()},{"canRetryPreview",!retryPreview_->isHidden()&&retryPreview_->isEnabled()},{"canRetryLoading",!retryLoading_->isHidden()},{"busy",model_->busy()},{"deletion",selectedDeletion_.isEmpty()?QJsonObject{}:QJsonObject{{"id",selectedDeletion_["id"]},{"historyId",currentDetail_.value("id")},{"name",currentDetail_.value("name")},{"canRetry",!deletionRetry_->isHidden()},{"canCancel",!deletionCancel_->isHidden()&&deletionCancel_->isEnabled()},{"canRemoveFromHistory",!deletionForget_->isHidden()},{"canUnlock",!deletionUnlock_->isHidden()&&deletionUnlock_->isEnabled()},{"canOpenDestination",!deletionDestination_->isHidden()},{"status",deletionStatus_->isHidden()?QString{}:deletionStatus_->text()}}},{"layout",compact_?"compact":"split"},{"detailsOpen",detailsOpen_},{"detailsWanted",detailsWanted_},{"heading",heading_->text()},{"countLabel",count_->text()},{"categoryTotals",model_->categoryTotals()},{"days",model_->daySections()?model_->dayCounts():QJsonArray{}},{"page",pageState()},
  {"filterChips",[this]{QJsonArray chips;for(const auto& entry:filterEntries())chips.append(QJsonObject{{"key",entry.key},{"label",entry.label},{"value",entry.value}});return chips;}()},{"foldedFilters",filterChips_?static_cast<HistoryChipRow*>(filterChips_)->folded():0},{"filtersPanelOpen",allFilters_->isChecked()},{"selectionHeader",selectionHeader()},
  {"deletionConfirmationOpen",[this]{for(auto* dialog:findChildren<QDialog*>("confirmAction"))if(dialog->isVisible())return true;return false;}()},{"detailsOrigin",detailsFromGallery_?"gallery":"list"},{"galleryScroll",galleryScroll_},{"inspectorVisible",!inspectorScroll_->isHidden()},{"filmstrip",filmMode_},{"gridMode",grid_->isChecked()},{"view",filmMode_?"filmstrip":grid_->isChecked()?"gallery":"list"},{"rows",model_->rowCount()},{"total",double(model_->total())},
  {"pageShare",pageShareState()},{"status",status_->isHidden()?QString{}:status_->text()},{"errorNotice",errorNotice_->isHidden()?QJsonObject{}:QJsonObject{{"text",errorNotice_->textLabel()->text()},{"target",errorNoticeTarget_},{"tone",errorNotice_->tone()==Ui::Banner::Tone::Error?"error":"warning"},{"link",!errorNotice_->actionButton()->isHidden()}}}};
}
void HistoryWindow::command(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply){
 const auto action=params["action"].toString();if(model_->busy()&&action!="inspect"&&action!="clearFilters"&&action!="closePreview"&&action!="showSavedCopy"&&action!="copySavedPath"&&action!="dismissSavedCopy"&&action!="dismissNotice"){reply({"history_busy",strings::history::window::wait_history_to_finish_filtering(),{}},historyState());return;}
 if(action=="retryLoading"){if(retryLoading_->isHidden()){reply({"history_load_available",strings::history::window::history_has_no_load_failure(),{}},historyState());return;}retryLoading_->click();}
 else if(action=="copyDeletionDetails"){auto* confirmation=findChild<QDialog*>("confirmAction");auto* copy=confirmation?confirmation->findChild<QPushButton*>("copyDeletionTechnicalDetails"):nullptr;if(!confirmation||!confirmation->isVisible()||!copy){reply({"history_confirmation_unavailable",strings::history::window::open_a_deletion_confirmation_before(),{}},historyState());return;}copy->click();}
 else if(action=="clearFilters")clearFilters(params["scope"].toString()=="all");
 else if(action=="select"){
  // By history ID, operation ID or a row's own ID, on the page shown.
  QSet<QString> wanted;for(const auto& v:params["ids"].toArray())wanted.insert(v.toString());QItemSelection chosen;QModelIndex first;
  for(int row=0;row<model_->rowCount();++row){const auto r=model_->record(row);bool match=wanted.contains(r["operationId"].toString())||wanted.contains(r["id"].toString());for(const auto& v:r["records"].toArray())match|=wanted.contains(v.toObject()["id"].toString());if(match){chosen.select(model_->index(row),model_->index(row));if(!first.isValid())first=model_->index(row);}}
  if(!first.isValid()){reply({"history_row_not_found",strings::history::window::none_of_those_items_is(),{}},historyState());return;}
  table_->selectionModel()->select(chosen,QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);table_->selectionModel()->setCurrentIndex(first,QItemSelectionModel::NoUpdate);table_->scrollTo(first);
 }
 // #2179: Share as one page (Add to page draft) on the selection; Edit page or Edit as new page on a page row;
 // the header's Page draft (N); a page's Show all N items. Each takes only the fields named.
 else if(action=="sharePage"||action=="editPage"||action=="openPageDraft"||action=="showAllPageItems"){
  const QStringList allowed=action=="editPage"?QStringList{"action","id"}:QStringList{"action"};for(const auto& key:params.keys())if(!allowed.contains(key)){reply({"invalid_request",strings::history::window::action_takes_no_key(action, key),{}},{});return;}
  if(action=="sharePage"){if(table_->selectionModel()->selectedRows().isEmpty()){reply({"history_selection_invalid",strings::history::window::select_the_items_to_put(),{}},historyState());return;}
   sharePage([g=QPointer<HistoryWindow>(this),reply](Error e,QJsonObject answer){if(!g)return;auto state=g->historyState();state["pageAdd"]=answer;reply(e,state);});return;}
  if(action=="editPage"){if(!params.value("id").isString()||params.value("id").toString().isEmpty()){reply({"invalid_request",strings::history::window::edit_page_needs_id(),{}},{});return;}
   const auto id=params.value("id").toString();QJsonObject found;int foundRow=-1;for(int row=0;row<model_->rowCount()&&found.isEmpty();++row){const auto r=model_->record(row);for(const auto& v:r.value("records").toArray())if(v.toObject().value("id").toString()==id){found=r;foundRow=row;}}
   if(found.isEmpty()){reply({"history_row_not_found",strings::history::window::that_album_not_on_page(),{{"id",id}}},historyState());return;}
   if(!HistoryModel::isPage(found)){reply({"history_selection_invalid",strings::history::window::that_item_isnt_an_album(),{{"id",id}}},historyState());return;}
   if(HistoryModel::pageRecovery(found).isEmpty()&&!HistoryModel::pageEditableAsNew(found)){reply({"history_action_unavailable",HistoryModel::page(found).value("sharedAgain").toBool()?strings::history::window::album_was_shared_again_as():model_->index(foundRow).data(HistoryModel::ActiveRole).toBool()?strings::history::window::album_cant_be_edited_its():strings::history::window::album_cant_be_edited(),{{"id",id}}},historyState());return;}
   editPage(id);}
  // Kept for agents: opens the album composer, on the unfinished album or its empty state (History has no button for it).
  else if(action=="openPageDraft")emit pageDraftRequested();
  else{if(showAllPageItems_->isHidden()){reply({"history_action_unavailable",strings::history::window::select_an_album_with_more(),{}},historyState());return;}showAllPageItems_->click();}
 }
 else if(action=="cancelAll")prepareCancelAll();
 else if(action=="confirmCancelAll"||action=="keepUploading"){if(!cancelAllConfirmation_||!cancelAllConfirmation_->isVisible()){reply({"history_confirmation_unavailable",strings::history::window::open_cancel_all_before_answering(),{}},historyState());return;}if(action=="confirmCancelAll")confirmCancelAll();else cancelAllConfirmation_->reject();}
 else if(action=="clearSelection")table_->clearSelection();
 // #1759: Remove from History only, on an open deletion confirmation for files whose destination was removed.
 else if(action=="removeFromHistoryOnly"){QPushButton* forget=nullptr;for(auto* dialog:findChildren<QDialog*>("confirmAction"))if(dialog->isVisible())forget=dialog->findChild<QPushButton*>("forgetHistoryRecords");if(!forget){reply({"history_confirmation_unavailable",strings::history::window::open_a_deletion_confirmation_files(),{}},historyState());return;}forget->click();}
 // #1753: the error notice's Open error log and ×, and the deletion's Unlock saved credentials.
 else if(action=="openErrorLog"){if(errorNotice_->isHidden()||errorNotice_->actionButton()->isHidden()){reply({"history_notice_unavailable",strings::history::window::no_error_is_showing_in(),{}},historyState());return;}errorNotice_->actionButton()->click();}
 else if(action=="dismissNotice"){
  if(!errorNotice_->isHidden())dismissNotice();
  else if(Theme::silver()&&!status_->isHidden())Ui::feedback(status_,{});
  else{reply({"history_notice_unavailable",strings::history::window::no_error_is_showing_in(),{}},historyState());return;}
 }
 else if(action=="unlockDeletionCredentials"){if(deletionUnlock_->isHidden()||!deletionUnlock_->isEnabled()){reply({"history_action_unavailable",strings::history::window::select_a_file_whose_deletion(),{}},historyState());return;}deletionUnlock_->click();}
 else if(action=="openDetails"){if((grid_->isChecked()||compact_)&&table_->selectionModel()->selectedRows().isEmpty()){reply({"history_selection_invalid",strings::history::window::select_at_least_one_row(),{}},historyState());return;}openSelectedDetails();}
 else if(action=="closeDetails")closeDetails();
 else if(action=="toggleDetails")toggleDetails();
 else if(action=="nextPage"||action=="previousPage"||action=="goToPage"){
  const auto& q=model_->query();const int current=q.offset/qMax(1,q.limit)+1,target=action=="nextPage"?current+1:action=="previousPage"?current-1:params["page"].toInt();
  if(target<1||target>qMax(1,pageCount())){reply({"history_page_unavailable",strings::history::window::pages_for_query(qMax(1,pageCount())),{}},historyState());return;}goToPage(target);
 }
 else if(action=="setFilter"||action=="removeFilter"){
  const auto key=params["key"].toString();if(key=="uploadStatus"&&categories_->currentRow()==5){reply({"history_filter_locked",strings::history::window::upload_state_is_locked_to(),{}},historyState());return;}
  setFilter(key,action=="setFilter"?params["value"].toString():QString{});
 }
 else if(action=="showCategory"){const auto category=params["category"].toString();int row=0;for(int i=0;i<categories_->count();++i)if(categories_->item(i)->flags()!=Qt::NoItemFlags&&categories_->item(i)->data(Qt::UserRole).toString()==(category=="all"?QString{}:category)){row=i;break;}categories_->setCurrentRow(row);}
 else if(action=="setView"){chooseView(params["view"].toString());}
 else if(action=="finishShareLink"){const auto rows=table_->selectionModel()->selectedRows();if(rows.size()!=1||!HistoryModel::finishShareLink(model_->record(rows.first().row()))){reply({"history_selection_invalid",strings::history::window::select_one_row_that_offers(),{}},historyState());return;}if(!finishShareLink()){reply({"history_busy",strings::history::window::wait_the_current_share_link(),{}},historyState());return;}}
 else if(action=="copySelectedLinks"){if(table_->selectionModel()->selectedRows().size()<2||selectedLinkIds().isEmpty()){reply({"history_selection_invalid",strings::history::window::select_two_more_rows_with(),{}},historyState());return;}copySelectedLinks();}
 // #2180: Copy as Markdown, from the row menu (one row) or the selection's menu (several).
 else if(action=="copySelectedMarkdown"){const auto rows=table_->selectionModel()->selectedRows();if(rows.isEmpty()||selectedLinkIds().isEmpty()){reply({"history_selection_invalid",strings::history::window::select_one_more_rows_with(),{}},historyState());return;}
  const auto row=model_->record(rows.first().row());const auto files=row["records"].toArray();
  if(rows.size()==1&&files.size()==1)copyHistoryLink(files.first().toObject(),"markdown");else copySelectedLinks("markdown");}
 else if(action=="deleteSelected"){const auto ids=deletableIds();if(table_->selectionModel()->selectedRows().size()<2||ids.isEmpty()){reply({"history_selection_invalid",strings::history::window::select_two_more_rows_with_2(),{}},historyState());return;}prepareDelete(ids,int(selectedFiles().size())-int(ids.size()));}
 else if(action=="cancelConfirmation"){bool closed=false;for(auto* dialog:findChildren<QDialog*>("confirmAction"))if(dialog->isVisible()){dialog->reject();closed=true;}if(!closed){reply({"history_confirmation_unavailable",strings::history::window::no_deletion_confirmation_is_open(),{}},historyState());return;}}
 else if(action=="expandPreview"){if(!expandPreview()){reply({"history_preview_unavailable",strings::history::window::select_a_file_with_a(),{}},historyState());return;}}
 else if(action=="retryPreview"){if(retryPreview_->isHidden()||!retryPreview_->isEnabled()){reply({"history_preview_unavailable",strings::history::window::select_a_file_with_a_2(),{}},historyState());return;}retryPreview_->click();}
 else if(action=="closePreview"){leaveStage();if(expandedPreview_)expandedPreview_->close();}
 else if(action=="dismissSavedCopy")dismissSavedCopy();
 else if(action=="showSavedCopy"||action=="copySavedPath"){if(savedPath_.isEmpty()){reply({"history_save_unavailable",strings::history::window::save_a_copy_before_its(),{}},historyState());return;}if(action=="showSavedCopy")showSavedCopy();else copySavedPath();}
 // #2182: what dragging the selection out would carry, the current row pressed.
 else if(action=="dragPayload"){
  if(table_->selectionModel()->selectedRows().isEmpty()){reply({"history_selection_invalid",strings::history::window::select_at_least_one_row_2(),{}},historyState());return;}
  // pressed: the selected row the drag would start from (history, operation or row ID); the current row otherwise.
  int pressed=-1;if(params.contains("pressed")){const auto id=params["pressed"].toString();for(const auto& index:table_->selectionModel()->selectedRows()){const auto r=model_->record(index.row());bool match=r["operationId"]==id||r["id"]==id;for(const auto& v:r["records"].toArray())match|=v.toObject()["id"]==id;if(match){pressed=index.row();break;}}
   if(pressed<0){reply({"history_selection_invalid",strings::history::window::the_pressed_row_must_be(),{}},historyState());return;}}
  auto state=historyState();state["drag"]=historydrag::describe(historydrag::build(dragRows(pressed)),historydrag::portalAvailable());reply({},state);return;}
 else if(action!="inspect"){reply({"invalid_request",strings::history::window::unknown_history_action(),{}},{});return;}
 reply({},historyState());
}
// A failed (or partial or interrupted) upload with an operation gets a package for just
// that operation; the resident shows "diagnostics saved" with Show in folder (#122).
bool HistoryWindow::diagnosticsAvailable(int row)const{
 const auto index=model_->index(row);return index.isValid()&&index.data(HistoryModel::FailedRole).toBool()&&!index.data(HistoryModel::ActiveRole).toBool()&&!model_->record(row)["operationId"].toString().isEmpty();
}
void HistoryWindow::saveDiagnostics(const QString& operationId,std::function<void(Error,QJsonObject)> done){
 if(operationId.isEmpty()){if(done)done({"invalid_request",strings::history::window::row_has_no_operation_to(),{}},{});return;}
 QJsonObject params{{"operation",operationId},{"notify",true}};
 const auto folder=session_.document()["preferences"].toObject()["diagnostics"].toObject()["packageFolder"].toString();if(QFileInfo(folder).isDir())params["output"]=folder;
 saveDiagnostics_->setEnabled(false);Ui::feedback(status_,strings::history::window::saving_diagnostics_upload());
 session_.request("diagnostics.bundle",params,this,[g=QPointer<HistoryWindow>(this),done](Error e,QJsonObject result){
  if(g){g->saveDiagnostics_->setEnabled(true);g->notify(e,strings::history::window::diagnostics_saved_local(QDir::toNativeSeparators(result["path"].toString())));}
  if(done)done(e,result);
 });
}
void HistoryWindow::saveDiagnosticsFor(const QString& id,std::function<void(Error,QJsonObject)> reply){
 // #2287: an operation's files are rows of their own; by its ID, a failed one of them is the row to package from.
 int found=-1;
 for(int row=0;row<model_->rowCount()&&found<0;++row){const auto group=model_->record(row);for(const auto& v:group["records"].toArray())if(v.toObject()["id"]==id)found=row;}
 for(int row=0;row<model_->rowCount()&&found<0;++row)if(model_->record(row)["operationId"]==id&&diagnosticsAvailable(row))found=row;
 for(int row=0;row<model_->rowCount()&&found<0;++row)if(model_->record(row)["operationId"]==id)found=row;
 if(found>=0){const int row=found;const auto group=model_->record(row);
  table_->selectionModel()->select(model_->index(row),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);table_->setCurrentIndex(model_->index(row));
  if(!diagnosticsAvailable(row)){reply({"diagnostics_row_not_failed",strings::history::window::save_diagnostics_is_offered_failed(),{{"operationId",group["operationId"]}}},{});return;}
  saveDiagnostics(group["operationId"].toString(),std::move(reply));return;
 }
 reply({"history_row_not_found",strings::history::window::that_upload_not_on_page(),{{"id",id}}},{});
}
QJsonArray HistoryWindow::activeOperations()const{return model_->activeOperations();}
// What History's error notice links to: the entry the resident recorded for this error,
// or else the newest entry about the item (#1753).
QJsonObject HistoryWindow::errorTarget(const Error& error,const QString& historyId,const QString& kind){
 QJsonObject target;
 if(!error.details["errorLogId"].toString().isEmpty())target["id"]=error.details["errorLogId"];
 if(!historyId.isEmpty())target["historyId"]=historyId;
 if(!kind.isEmpty())target["kind"]=kind;
 return target;
}
// A note's kind holds only while the line still shows the text it was set with: any other feedback replaces it.
void HistoryWindow::setStatus(const QString& text,StatusNote note){status_->setProperty("inProgress",note==StatusNote::DeletionProgress);Ui::feedback(status_,text);status_->setProperty("inProgress",false);statusNote_=note;statusNoteText_=text;}
HistoryWindow::StatusNote HistoryWindow::statusNote()const{return status_&&statusShows(status_,statusNoteText_)?statusNote_:StatusNote::None;}
void HistoryWindow::notify(const Error& error,const QString& success,StatusNote note){
 // Linked only when the resident recorded it (details.errorLogId); a read that failed isn't in the log.
 if(error){showError(error.message,error.details["errorLogId"].toString().isEmpty()?QJsonObject{}:QJsonObject{{"id",error.details["errorLogId"]}});return;}
 if(!success.isEmpty())setStatus(success,note);
}
void HistoryWindow::showError(const QString& text,const QJsonObject& target){
 // A hidden History shows nothing later for it: the error log keeps what failed meanwhile (#1753).
 if(text.isEmpty()||!isVisible())return;
 ++noticeSerial_;
 errorNoticeTarget_=target;errorNotice_->setTone(Ui::Banner::Tone::Error);errorNotice_->setText(text);errorNotice_->setAction(target.isEmpty()?QString{}:strings::history::window::open_error_log());
 // Supersede a previous failure before announcing its replacement.
 if(Theme::silver()||status_->property("feedbackTone").toString()=="error")Ui::feedback(status_,{});
 errorNotice_->show();errorNotice_->announce(text);if(Theme::silver())errorNoticeTimer_->stop();else errorNoticeTimer_->start();updateFooterLayout();
}
void HistoryWindow::notice(const QString& text){
 if(text.isEmpty()||!isVisible())return;
 ++noticeSerial_;
 errorNoticeTarget_={};errorNotice_->setTone(Ui::Banner::Tone::Warning);errorNotice_->setText(text);errorNotice_->setAction({});
 errorNotice_->show();errorNoticeTimer_->start();updateFooterLayout();
}
void HistoryWindow::dismissNotice(){errorNoticeTimer_->stop();errorNotice_->hide();errorNoticeTarget_={};updateFooterLayout();}
// A failure this window found itself: kept in the error log like any other, and linked once recorded.
void HistoryWindow::localError(const QString& kind,const QString& code,const QString& text,const QString& historyId,const QString& operationId){
 QJsonObject target{{"kind",kind}};if(!historyId.isEmpty())target["historyId"]=historyId;if(!operationId.isEmpty())target["operationId"]=operationId;
 showError(text,target);const auto serial=noticeSerial_;
 QJsonObject params{{"kind",kind},{"code",code.isEmpty()?QStringLiteral("history_failed"):code.left(128)},{"message",text.left(4096)}};
 if(!historyId.isEmpty())params["historyId"]=historyId;if(!operationId.isEmpty())params["operationId"]=operationId;
 session_.request("errors.record",params,this,[g=QPointer<HistoryWindow>(this),serial](Error e,QJsonObject result){
  if(!g||e||g->errorNotice_->isHidden()||g->noticeSerial_!=serial)return;
  g->errorNoticeTarget_["id"]=result["id"];
 });
}
// The item an error log entry names, found with filters cleared (Show in History, #1753).
void HistoryWindow::showItem(const QString& historyId){
 if(historyId.isEmpty())return;
 session_.request("history.detail",{{"id",historyId}},this,[g=QPointer<HistoryWindow>(this),historyId](Error e,QJsonObject data){
  if(!g)return;
  if(e){g->notify(e);return;}
  // Filters cleared, then narrowed to the moment it was stored (its operation's files), so the row
  // is on the first page whatever its name; the item is selected within its row.
  g->restoreSelection_={historyId};g->restoringSelection_=true;g->selectedItemId_=historyId;g->clearFilters(true);
  const auto created=data["created"].toString();
  if(!created.isEmpty()){for(const auto& key:{"from","to"}){auto* field=g->findChild<QLineEdit*>(QStringLiteral("historyFilter")+key);const QSignalBlocker block(field);field->setText(created);}
   // A batch shares one time: its name narrows it to the file, past the first page of a large one.
   if(const auto name=data["name"].toString();!name.isEmpty()){auto* search=g->findChild<QLineEdit*>("historySearch");const QSignalBlocker block(search);search->setText(name);}
   g->restoreSelection_={historyId};g->restoringSelection_=true;g->selectedItemId_=historyId;g->applyFilters();}
 });
}
QMessageBox* HistoryWindow::forgetKeyConfirmation(QWidget* parent){
 auto* box=Ui::confirm(parent,strings::history::window::forget_key_topic(),strings::history::window::forget_encrypted_links_key_put(),strings::history::window::forget_key_button(),strings::history::window::cancel(),true);
 box->button(QMessageBox::Yes)->setObjectName("historyForgetKeyConfirm");return box;
}
void HistoryWindow::forgetEncryptKey(const QString& id){
 std::unique_ptr<QMessageBox> box(forgetKeyConfirmation(this));
 if(box->exec()!=QMessageBox::Yes)return;
 session_.request("history.forgetKey",{{"id",id}},this,[g=QPointer<HistoryWindow>(this)](Error e,QJsonObject){if(g)g->notify(e,strings::history::window::key_forgotten());});
}
// #2179 Share as one page.
// The selection's action: Share as one page, or Add to page draft while a draft exists. It is disabled, with the
// resident's reason, only when nothing selected can go on a page; a mixed selection adds what it can and the
// composer names the rest.
HistoryWindow::PageAction HistoryWindow::pageAction()const{
 PageAction action;if(model_->busy())return action;const auto rows=table_->selectionModel()->selectedRows();if(rows.isEmpty())return action;
 // A draft with typed work (a title or a caption) and no rows is still the one draft: adds go to it.
 const bool draft=session_.pageDraftExists();action.visible=true;action.label=draft?strings::history::window::add_to_unfinished_album():strings::history::window::make_an_album();
 QStringList reasons;bool any=false;for(const auto& index:rows){const auto reason=HistoryModel::pageRowUnaddable(model_->record(index.row()));if(reason.isEmpty())any=true;else if(!reasons.contains(reason))reasons.append(reason);}
 action.enabled=any&&!pageAdding_;
 if(!any){action.reason=reasons.size()==1?reasons.first():strings::history::window::none_of_the_selected_items();action.tooltip=action.reason;}
 else action.tooltip=draft?strings::history::window::adds_to_your_unfinished_album():rows.size()>1?strings::history::window::put_the_selected_items_in():strings::history::window::start_an_album_with_item();
 return action;
}
void HistoryWindow::updatePageActions(){
 if(!sharePage_||!inspectorPage_||!pageReason_)return;const auto action=pageAction();
 sharePage_->setText(action.label.isEmpty()?strings::history::window::make_an_album():action.label);sharePage_->setEnabled(action.enabled);sharePage_->setToolTip(action.tooltip);sharePage_->setAccessibleName(sharePage_->text());sharePage_->setAccessibleDescription(action.tooltip);
 if(auto* folded=findChild<QAction*>("historySelectionMenuSharePage")){folded->setText(sharePage_->text());folded->setEnabled(action.enabled);folded->setToolTip(action.tooltip);}
 inspectorPage_->setText(sharePage_->text());inspectorPage_->setEnabled(action.enabled);inspectorPage_->setToolTip(action.tooltip);inspectorPage_->setVisible(action.visible&&!currentDetail_.isEmpty()&&!HistoryModel::isPage(currentDetail_));
 // Why this item can't go on a page, only while a draft exists or after an add left it out; a page's own
 // reason needs no line. With no local copy the reason joins that line as its last sentence.
 const auto rows=table_->selectionModel()->selectedRows();const bool single=rows.size()==1&&!currentDetail_.isEmpty();const auto record=single?model_->record(rows.first().row()):QJsonObject{};
 bool leftOut=false;for(const auto& file:record.value("records").toArray())leftOut|=pageLeftOut_.contains(file.toObject().value("id").toString());
 const bool reason=single&&!action.reason.isEmpty()&&!HistoryModel::isPage(record)&&(session_.pageDraftExists()||leftOut);
 const auto base=capabilityHint_->property("baseText").toString();const bool fold=reason&&!capabilityHint_->isHidden()&&!base.isEmpty();
 if(!base.isEmpty()){capabilityHint_->setText(fold?capabilityHint_->property("pageBaseText").toString()+' '+action.reason:base);capabilityHint_->setProperty("says",capabilityHint_->property(fold?"pageBaseSays":"baseSays"));}
 pageReasonShown_=reason?action.reason:QString();pageReason_->setText(reason&&!fold?action.reason:QString());pageReason_->setVisible(reason&&!fold);
}
void HistoryWindow::updatePageDraft(){
 updateFooterLayout();updatePageActions();emit viewStateChanged();
}
void HistoryWindow::sharePage(std::function<void(Error,QJsonObject)> done){
 const auto action=pageAction();
 if(!action.enabled){Error refused{pageAdding_?"history_busy":"history_page_unavailable",pageAdding_?strings::history::window::wait_the_items_to_be():action.reason.isEmpty()?strings::history::window::select_items_that_can_go():action.reason,{}};if(!done&&!action.reason.isEmpty())notice(action.reason);if(done)done(refused,{});return;}
 // Capture order, oldest first; a row's files in their own order. A row without a file is named, not sent.
 auto rows=table_->selectionModel()->selectedRows();std::sort(rows.begin(),rows.end(),[this](const QModelIndex& a,const QModelIndex& b){const auto first=model_->record(a.row()).value("created").toString(),second=model_->record(b.row()).value("created").toString();return first!=second?first<second:a.row()>b.row();});
 QStringList ids;QJsonArray unsent;
 for(const auto& index:std::as_const(rows)){const auto row=model_->record(index.row());const auto files=row.value("records").toArray();if(files.isEmpty()){unsent.append(QJsonObject{{"historyId",QString()},{"name",index.data().toString()},{"reason",strings::history::window::entry_has_no_file()}});continue;}for(const auto& file:files)ids.append(file.toObject().value("id").toString());}
 ids=ids.mid(0,500);pageAdding_=true;updatePageActions();emit viewStateChanged();
 session_.request("page.addToDraft",{{"historyIds",QJsonArray::fromStringList(ids)}},this,[g=QPointer<HistoryWindow>(this),unsent,done](Error e,QJsonObject answer){
  if(!g)return;g->pageAdding_=false;g->updatePageActions();emit g->viewStateChanged();
  if(e){g->notify(e);if(done)done(e,{});return;}
  auto left=answer.value("leftOut").toArray();const auto coded=left.size();for(const auto& item:unsent)left.append(item);answer["leftOut"]=left;
  g->pageLeftOut_.clear();for(const auto& item:std::as_const(left))g->pageLeftOut_.insert(item.toObject().value("historyId").toString());g->pageLeftOut_.remove(QString());g->updatePageActions();
  if(answer.value("added").toInt()>0)emit g->pageDraftAdded(answer);
  else{
   // Nothing went in, so the composer doesn't open: History says why, naming what was left out.
   // The resident names its reasons by code (page.addToDraft); the ones History adds are sentences.
   QStringList parts;for(int i=0;i<qMin<qsizetype>(3,left.size());++i){const auto item=left[i].toObject();const auto name=item.value("name").toString(),reason=item.value("reason").toString();parts.append(i<coded?strings::history::window::left_out_code(name,reason):strings::history::window::left_out_item(name,reason));}
   if(left.size()>3)parts.append(strings::history::window::more_left_out(left.size()-3));
   if(const auto over=answer.value("overLimit").toArray();!over.isEmpty())parts.prepend(strings::history::window::over_limit(over.size()));
   g->notice((QStringList{strings::history::window::nothing_to_add()}+parts).join(' '));
  }
  if(done)done({},answer);
 });
}
void HistoryWindow::editPage(const QString& historyId){if(!historyId.isEmpty())emit pageEditRequested(historyId);}
// A page's items in the inspector: the first five in order, each its number and name, then its caption on at most
// two lines; Show all N items lists the rest in place.
void HistoryWindow::showPageItems(const QJsonObject& detail){
 auto* box=static_cast<QVBoxLayout*>(pageItems_->layout());while(auto* item=box->takeAt(0)){delete item->widget();delete item;}
 auto items=HistoryModel::pageItems(detail);if(items.isEmpty())items=HistoryModel::pageItems(model_->record(table_->currentIndex().row()));pageItemsShown_=items;
 const int total=int(items.size()),shown=pageItemsExpanded_?total:qMin(5,total);
 for(int i=0;i<shown;++i){const auto item=items[i].toObject();auto* entry=new QWidget(pageItems_);entry->setObjectName(QString("historyPageItem%1").arg(i+1));auto* lines=new QVBoxLayout(entry);lines->setContentsMargins(0,0,0,0);lines->setSpacing(space(Space::xs));
  auto* name=new Ui::ElidedLabel(entry);name->setElideMode(Qt::ElideMiddle);name->setText(QString("%1 · %2").arg(i+1).arg(item.value("name").toString()));Ui::role(name,"muted");lines->addWidget(name);
  const auto caption=item.value("caption").toString().trimmed();if(!caption.isEmpty()){auto* text=new HistoryClamp(caption,entry);Ui::role(text,"body");lines->addWidget(text);}
  entry->setAccessibleName(caption.isEmpty()?name->text():name->text()+". "+caption);box->addWidget(entry);}
 pageItems_->setVisible(total>0);showAllPageItems_->setText(strings::history::window::show_all_total_items(total));showAllPageItems_->setAccessibleName(showAllPageItems_->text());showAllPageItems_->setVisible(shown<total);
 updateInspectorLayout();
}
QJsonObject HistoryWindow::pageShareState()const{
 const auto action=pageAction();QJsonArray items;const int shown=pageItemsExpanded_?int(pageItemsShown_.size()):qMin<int>(5,int(pageItemsShown_.size()));
 for(int i=0;i<pageItemsShown_.size();++i){const auto item=pageItemsShown_[i].toObject();items.append(QJsonObject{{"index",i+1},{"name",item.value("name")},{"type",item.value("type")},{"size",item.value("size")},{"caption",item.value("caption")},{"shown",i<shown}});}
 return {{"action",QJsonObject{{"visible",action.visible},{"label",action.label},{"enabled",action.enabled},{"reason",action.reason},{"tooltip",action.tooltip}}},{"adding",pageAdding_},
  // Council 2026-12-02: History has no draft button; the unfinished album's count is the bar's and the tray's.
  {"unfinishedAlbumRows",session_.pageDraftRows()},{"revokeReading",revokeReading_},
  {"inspector",QJsonObject{{"isPage",HistoryModel::isPage(currentDetail_)},{"items",items},{"showAllVisible",!showAllPageItems_->isHidden()},{"unavailableReason",pageReasonShown_},
   {"editAsNew",QJsonObject{{"visible",!editAsNew_->isHidden()},{"enabled",editAsNew_->isEnabled()},{"tooltip",editAsNew_->toolTip()}}},{"recovery",retry_->isHidden()?QString():retry_->text()}}}};
}
// The paragraphs a deletion or a revoke adds for its items that are also on live pages: they name up to three
// pages and what can be done about each, for one item or a batch alike. A page in the same deletion gets a
// paragraph of its own, after the pages that keep their copies, saying what stays visible if its own deletion fails.
QStringList HistoryWindow::pagesLine(const QList<QJsonArray>& onPages,int items,const QSet<QString>& alsoDeleting,const QStringList& itemNames){
 
 QList<QJsonObject> pages,deleting;QSet<QString> seen;int itemsOn=0,itemsOnDeleting=0;QString onlyItem;
 for(int index=0;index<onPages.size();++index){bool onKept=false,onGone=false;for(const auto& value:onPages[index]){const auto page=value.toObject();const auto id=page.value("historyId").toString();const bool gone=alsoDeleting.contains(id);onKept|=!gone;onGone|=gone;if(seen.contains(id))continue;seen.insert(id);(gone?deleting:pages).append(page);}if(onKept){++itemsOn;onlyItem=itemNames.value(index).trimmed();}if(onGone)++itemsOnDeleting;}
 if(pages.isEmpty()&&deleting.isEmpty())return {};
 const auto titled=[](const QJsonObject& page){return !page.value("title").toString().trimmed().isEmpty();};
 // An untitled page is "an untitled album (3 items)" the first time a paragraph names it, then "the untitled album
 // (3 items)"; start: it begins a sentence.
 QSet<QString> mentioned;
 const auto name=[&](const QJsonObject& page,bool start=false)->QString{if(titled(page))return strings::history::deletion::quoted(page.value("title").toString().trimmed());const int count=page.value("itemCount").toInt();const auto id=page.value("historyId").toString();const bool again=mentioned.contains(id);mentioned.insert(id);
  return again?(start?strings::history::deletion::untitled_again_start(count):strings::history::deletion::untitled_again(count)):(start?strings::history::deletion::untitled_start(count):strings::history::deletion::untitled(count));};
 // "A and B", "A, B or C": put.gd's list style.
 const auto both=[](const QStringList& names){return strings::list(names,strings::Conjunction::And);};
 const auto either=[](const QStringList& names){return strings::list(names,strings::Conjunction::Or);};
 QStringList lines;
 if(!pages.isEmpty()){
  QStringList named;for(const auto& page:pages.mid(0,3))named.append(name(page));
  const auto onThese=pages.size()>3?strings::history::deletion::on_many(pages.size(),both(named)):pages.size()==1?(titled(pages.first())?strings::history::deletion::on_album(named.first()):named.first()):strings::history::deletion::on_albums(both(named));
  // A batch names its one item on those pages, or counts them; a single item or a revoke says "It".
  enum class Subject{Named,It,Count};const auto subject=itemsOn==1&&!onlyItem.isEmpty()?Subject::Named:items<=1?Subject::It:Subject::Count;
  // Whole sentences, said in order.
  QStringList said;
  if(pages.size()==1){
   const auto page=pages.first();const auto destination=page.value("destination").toString(page.value("destinationLabel").toString());
   const bool second=!page.value("note").toString().isEmpty()||page.value("note").toBool()||page.value("secondCopy").toBool();
   // #2179: a partial copy an earlier attempt left stays whatever the delete does.
   const bool partial=page.value("state").toString()=="partial";
   using It=QString(*)(const QString&);using Named=QString(*)(const QString&,const QString&);using Count=QString(*)(qint64,const QString&);
   const auto pick=[&](It it,Named named,Count count){return subject==Subject::Named?named(onlyItem,onThese):subject==Subject::It?it(onThese):count(itemsOn,onThese);};
   said<<(second&&partial?pick([](const QString& albums){return strings::history::deletion::one_page_it_both(albums);},[](const QString& item, const QString& albums){return strings::history::deletion::one_page_named_both(item, albums);},[](qint64 count, const QString& albums){return strings::history::deletion::one_page_count_both(count, albums);})
         :second?pick([](const QString& albums){return strings::history::deletion::one_page_it_second(albums);},[](const QString& item, const QString& albums){return strings::history::deletion::one_page_named_second(item, albums);},[](qint64 count, const QString& albums){return strings::history::deletion::one_page_count_second(count, albums);})
         :partial?pick([](const QString& albums){return strings::history::deletion::one_page_it_partial(albums);},[](const QString& item, const QString& albums){return strings::history::deletion::one_page_named_partial(item, albums);},[](qint64 count, const QString& albums){return strings::history::deletion::one_page_count_partial(count, albums);})
         :pick([](const QString& albums){return strings::history::deletion::one_page_it(albums);},[](const QString& item, const QString& albums){return strings::history::deletion::one_page_named(item, albums);},[](qint64 count, const QString& albums){return strings::history::deletion::one_page_count(count, albums);}));
   if(page.value("state").toString()=="unknown")said<<(destination.isEmpty()?strings::history::deletion::page_unknown():strings::history::deletion::page_unknown_at(destination));
   else if(!page.value("deletable").toBool())said<<(destination.isEmpty()?strings::history::deletion::page_kept():strings::history::deletion::page_kept_at(destination));
   else said<<(second||partial?strings::history::deletion::page_take_known():itemsOn>1?strings::history::deletion::page_take_them():strings::history::deletion::page_take_it());
  }
  // Several pages: what can be done about each, grouped as the single page says it: pages put.gd can delete,
  // pages it can't, and pages whose upload status is unknown; "those pages" when a group is all of them.
  // Deleting pages takes the item down only when every page holding it can be deleted; otherwise it only
  // leaves those pages.
  else{
   const auto where=[](const QJsonObject& page){return page.value("destination").toString(page.value("destinationLabel").toString());};
   const auto second=[](const QJsonObject& page){return !page.value("note").toString().isEmpty()||page.value("note").toBool()||page.value("secondCopy").toBool();};
   // #2179: a partial copy an earlier attempt left is its own leftover, said apart from a second copy.
   QList<QJsonObject> deletable,unknown,seconds,partials;QMap<QString,QList<QJsonObject>> kept;
   for(const auto& page:std::as_const(pages)){if(second(page))seconds.append(page);if(page.value("state").toString()=="partial")partials.append(page);if(page.value("state").toString()=="unknown")unknown.append(page);else if(!page.value("deletable").toBool())kept[where(page)].append(page);else deletable.append(page);}
   // A group of pages by name, or counted past three; start: it begins a sentence.
   const auto these=[&](const QList<QJsonObject>& group,bool start=false){if(group.size()>3)return strings::history::deletion::of_them(group.size());QStringList named;for(const auto& page:group)named.append(name(page,start&&named.isEmpty()));return both(named);};
   const bool allSecond=seconds.size()==pages.size();
   using It=QString(*)(const QString&);using Named=QString(*)(const QString&,const QString&);using Count=QString(*)(qint64,const QString&);
   const auto pick=[&](It it,Named named,Count count){return subject==Subject::Named?named(onlyItem,onThese):subject==Subject::It?it(onThese):count(itemsOn,onThese);};
   said<<(allSecond?pick([](const QString& albums){return strings::history::deletion::pages_it_second(albums);},[](const QString& item, const QString& albums){return strings::history::deletion::pages_named_second(item, albums);},[](qint64 count, const QString& albums){return strings::history::deletion::pages_count_second(count, albums);}):pick([](const QString& albums){return strings::history::deletion::pages_it(albums);},[](const QString& item, const QString& albums){return strings::history::deletion::pages_named(item, albums);},[](qint64 count, const QString& albums){return strings::history::deletion::pages_count(count, albums);}));
   if(!seconds.isEmpty()&&!allSecond)said<<(seconds.size()==1?strings::history::deletion::some_second(these(seconds,true)):strings::history::deletion::some_seconds(these(seconds,true)));
   if(!partials.isEmpty()){if(partials.size()==pages.size())said<<strings::history::deletion::all_partials();else said<<(partials.size()==1?strings::history::deletion::some_partial(these(partials,true)):strings::history::deletion::some_partials(these(partials,true)));}
   // Only when every page is deletable does deleting them take the selected items down. Otherwise the sentence is
   // about the pages alone: with several selected items, not each one is on every page.
   // A second or partial copy on a page put.gd can delete stays whatever the deletion does: that deletion takes down
   // only the copies put.gd knows about, whatever the other pages can or can't do.
   bool leftovers=false;for(const auto& page:std::as_const(deletable))if(second(page)||page.value("state").toString()=="partial")leftovers=true;
   if(!deletable.isEmpty()&&leftovers)said<<(deletable.size()==pages.size()?strings::history::deletion::take_known_all():strings::history::deletion::take_known(these(deletable)));
   else if(!deletable.isEmpty())said<<(deletable.size()==pages.size()?(itemsOn>1?strings::history::deletion::take_all_them():strings::history::deletion::take_all_it())
                                    :itemsOn>1?(deletable.size()==1?strings::history::deletion::take_that_album(these(deletable)):strings::history::deletion::take_those_albums(these(deletable)))
                                    :(deletable.size()==1?strings::history::deletion::remove_from_that(these(deletable)):strings::history::deletion::remove_from_those(these(deletable))));
   for(auto it=kept.cbegin();it!=kept.cend();++it){const bool all=it.value().size()==pages.size();
    if(!it.key().isEmpty())said<<(all?strings::history::deletion::kept_all_at(it.key()):strings::history::deletion::kept_at(these(it.value()),it.key()));
    else said<<(all?strings::history::deletion::kept_all():it.value().size()>1?strings::history::deletion::kept_theirs(these(it.value())):strings::history::deletion::kept_its(these(it.value())));}
   if(!unknown.isEmpty()){QStringList checks;for(const auto& page:std::as_const(unknown))if(const auto at=where(page);!at.isEmpty()&&!checks.contains(at))checks.append(at);const bool all=unknown.size()==pages.size();
    said<<(all?strings::history::deletion::unknown_all():strings::history::deletion::unknown_some(these(unknown)));
    said<<(!checks.isEmpty()?strings::history::deletion::check_places(both(checks)):unknown.size()==1?strings::history::deletion::check_its():strings::history::deletion::check_theirs());}
  }
  lines<<said.join(' ');
 }
 // A page in this deletion can still fail to delete, and then it keeps showing the selected items on it.
 if(!deleting.isEmpty()&&itemsOnDeleting>0){
  mentioned.clear();QStringList names;for(const auto& page:deleting.mid(0,3))names.append(name(page));
  const bool one=itemsOnDeleting==1;
  if(deleting.size()==1)lines<<(one?strings::history::deletion::if_one_item(names.first()):strings::history::deletion::if_one_items(names.first()));
  else if(deleting.size()>3)lines<<(one?strings::history::deletion::if_many_item(deleting.size(),both(names)):strings::history::deletion::if_many_items(deleting.size(),both(names)));
  else lines<<(one?strings::history::deletion::if_some_item(either(names)):strings::history::deletion::if_some_items(either(names)));
 }
 return lines;
}
}
