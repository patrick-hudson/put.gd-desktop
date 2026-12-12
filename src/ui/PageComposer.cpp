#include "PageComposer.h"
#include "core/StringsList.h"
#include "HistoryModel.h"
#include "core/ByteSize.h"
#include "PreviewReader.h"
#include "Theme.h"
#include "Ui.h"
#include "ActivityStrip.h"
#include "encrypt/EncryptCrypto.h"
#include "encrypt/EncryptPage.h"
#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDrag>
#include <QFileInfo>
#include <QGuiApplication>
#include <QScreen>
#include <QHBoxLayout>
#include <QImageReader>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QUrl>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QAbstractItemView>
#include <array>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QStackedWidget>
#include <QStyleOptionComboBox>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <utility>
#include "putgd/strings/core.h"
#include "putgd/strings/ui.h"
namespace putgd {
using Ui::Space;using Ui::space;
namespace {
constexpr auto rowMime="application/x-putgd-page-row";
QString service(const QString& provider){
 if(provider=="s3")return QStringLiteral("S3");if(provider=="cloudflare-r2")return QStringLiteral("Cloudflare R2");if(provider=="backblaze-b2")return QStringLiteral("Backblaze B2");if(provider=="gcs")return QStringLiteral("Google Cloud Storage");
 if(provider=="webdav")return QStringLiteral("WebDAV");if(provider=="sftp")return QStringLiteral("SFTP");if(provider=="custom-http")return putgd::strings::ui::page_composer::custom_uploader();
 if(provider=="nextcloud")return QStringLiteral("Nextcloud");if(provider=="proton-drive")return QStringLiteral("Proton Drive");if(provider=="google-drive")return QStringLiteral("Google Drive");if(provider=="dropbox")return QStringLiteral("Dropbox");if(provider=="uguu")return QStringLiteral("Uguu");if(provider=="catbox")return QStringLiteral("Catbox");if(provider=="litterbox")return QStringLiteral("Litterbox");if(provider=="imgur")return QStringLiteral("Imgur");return provider;
}
QString sizeText(qint64 bytes){return HistoryModel::fileSize(bytes);}
// "a.png", "a.png and b.png", "a.png, b.png and c.png", "a.png, b.png, c.png and 2 more".
QString names(const QStringList& list){
 if(list.isEmpty())return {};if(list.size()==1)return list.first();
 if(list.size()<=3)return putgd::strings::list(list,putgd::strings::Conjunction::And);
 return putgd::strings::ui::page_composer::list::more(putgd::strings::list(list.mid(0,3),putgd::strings::Conjunction::None),list.size()-3);
}
// A file name cut in the middle to about `room` characters, keeping its start and its extension.
QString middle(const QString& name,int room){if(name.size()<=room)return name;const int tail=std::min<int>(int(name.size())-name.lastIndexOf('.')+6,room/2);return name.left(room-tail-1)+QStringLiteral("…")+name.right(tail);}
// The page's upload (#2179): the current viewer around one data element holding base64 of the plaintext stream (meta
// record and bundle), encrypted into the container first when the page is encrypted (EncryptPage.h, EncryptCrypto.h).
qint64 base64Bytes(qint64 bytes){return (bytes+2)/3*4;}
qint64 uploadBytes(const QString& title,qint64 bundle,bool encrypted){
 // The meta record exactly as encodeMeta writes it: a length word, then the compact JSON.
 const auto meta=QJsonDocument(QJsonObject{{"name",encrypt::pageMetaName(title)},{"type",QString::fromLatin1(encrypt::pageType)},{"size",double(bundle)}}).toJson(QJsonDocument::Compact);
 const qint64 plaintext=4+meta.size()+bundle;
 const qint64 data=encrypted?encrypt::headerBytes+plaintext+(plaintext+encrypt::chunkBytes-1)/encrypt::chunkBytes*encrypt::tagBytes:plaintext;
 const auto form=encrypted?encrypt::PageForm::Inline:encrypt::PageForm::Plain;
 return encrypt::pagePrefix(form).size()+encrypt::dataOpen(form).size()+base64Bytes(data)+encrypt::dataClose().size()+encrypt::pageSuffix().size();
}
// The largest bundle whose page fits `upload` bytes.
qint64 bundleWithin(const QString& title,qint64 upload,bool encrypted){
 qint64 low=0,high=encrypt::pageLimit;
 while(low<high){const qint64 mid=low+(high-low+1)/2;if(uploadBytes(title,mid,encrypted)<=upload)low=mid;else high=mid-1;}
 return low;
}
// A short phrase for a reason an add left an item out: History's, or images from this computer.
QString leftOutReason(const QString& reason,qint64 limit=0){
 if(reason=="page")return putgd::strings::ui::page_composer::an_album();
 if(reason=="not_image")return putgd::strings::ui::page_composer::not_an_image();if(reason=="folder")return putgd::strings::ui::page_composer::a_folder();if(reason=="unreadable")return putgd::strings::ui::page_composer::cant_be_read();
 if(reason=="empty")return putgd::strings::ui::page_composer::left_out::empty();if(reason=="not_saved")return putgd::strings::ui::page_composer::couldnt_be_copied();if(reason=="too_large")return putgd::strings::ui::page_composer::too_large_an_album();
 if(reason=="over_size_limit")return limit>0?putgd::strings::ui::page_composer::left_out::over_limit(HistoryModel::fileSize(limit)):putgd::strings::ui::page_composer::left_out::over_default_limit();if(reason=="running"||reason=="uploading")return putgd::strings::ui::page_composer::still_uploading();
 if(reason=="no_file")return putgd::strings::ui::page_composer::no_file();if(reason=="cleaned_up")return putgd::strings::ui::page_composer::no_copy_left();
 if(reason=="local_moved"||reason=="local_changed")return putgd::strings::ui::page_composer::local_copy_moved_changed();if(reason=="history_removed")return putgd::strings::ui::page_composer::removed_from_history();if(reason=="covered_gone")return putgd::strings::ui::page_composer::redacted_copy_gone();if(reason=="covered_lost")return putgd::strings::ui::page_composer::covered_copy_not_saved();
 // Legacy fallback: a reason this window has no phrase for is the producer's own sentence, turned into a clause.
 auto text=reason;if(text.endsWith('.'))text.chop(1);if(!text.isEmpty())text[0]=text[0].toLower();return text;
}
}
namespace page {
// A 32 px icon target whose glyph is muted until hovered or focused (Move up, Move down, Remove). It paints its glyph
// itself so the colour can strengthen without a new icon per state.
class MutedButton final:public QToolButton {
public:
 MutedButton(QString glyph,QWidget* parent):QToolButton(parent),glyph_(std::move(glyph)){
  setAutoRaise(true);setProperty("visualRole","quiet");const int target=Ui::scaled(Ui::Metric::iconTarget);setFixedSize(target,target);setFocusPolicy(Qt::StrongFocus);
  Ui::focusTooltips(this);
 }
protected:
 void enterEvent(QEnterEvent* e)override{hot_=true;update();QToolButton::enterEvent(e);}
 void leaveEvent(QEvent* e)override{hot_=false;update();QToolButton::leaveEvent(e);}
 void paintEvent(QPaintEvent* e)override{
  // A disabled arrow (Move up on the first row) is drawn in the disabled colour, so the pair still reads as a pair.
  QToolButton::paintEvent(e);QPainter p(this);p.setRenderHint(QPainter::Antialiasing);const auto& t=Theme::current();
  const auto color=!isEnabled()?t.textDisabled:(hot_||hasFocus())?t.text:t.textMuted;const int side=Ui::scaled(glyph_=="close"?16:20);
  const QRect box(QPoint((width()-side)/2,(height()-side)/2),QSize(side,side));
  if(glyph_=="close")Ui::paintChromeGlyph(p,box,"close",color);else Ui::icon(glyph_,color).paint(&p,box);
 }
private:
 QString glyph_;bool hot_=false;
};
// Six dots: the row's drag handle. Not in the Tab order; Alt+Up and Alt+Down are the keyboard's way.
class DragHandle final:public QWidget {
public:
 explicit DragHandle(QWidget* parent):QWidget(parent){const int target=Ui::scaled(Ui::Metric::iconTarget);setFixedSize(target,target);setCursor(Qt::OpenHandCursor);setFocusPolicy(Qt::NoFocus);}
 std::function<void()> started;
protected:
 void enterEvent(QEnterEvent*)override{hot_=true;update();}
 void leaveEvent(QEvent*)override{hot_=false;update();}
 void mousePressEvent(QMouseEvent* e)override{if(e->button()==Qt::LeftButton)press_=e->position().toPoint();}
 void mouseMoveEvent(QMouseEvent* e)override{if(isEnabled()&&(e->buttons()&Qt::LeftButton)&&(e->position().toPoint()-press_).manhattanLength()>=QApplication::startDragDistance()&&started){press_={-1000,-1000};started();}}
 void paintEvent(QPaintEvent*)override{
  // Disabled with a single row: nothing to drag, so nothing is drawn.
  if(!isEnabled())return;
  QPainter p(this);p.setRenderHint(QPainter::Antialiasing);p.setPen(Qt::NoPen);p.setBrush(hot_?Theme::current().text:Theme::current().textMuted);
  const qreal r=Ui::scaled(2)/1.25,gap=Ui::scaled(5);const QPointF c=QRectF(rect()).center();
  for(int col=-1;col<=1;col+=2)for(int row=-1;row<=1;++row)p.drawEllipse(QPointF(c.x()+col*gap/2,c.y()+row*gap),r,r);
 }
private:
 bool hot_=false;QPoint press_{-1000,-1000};
};
// To: every destination that can show pages. The list says "(not checked)" or "(check failed)"; the closed box shows
// the name only. It shrinks to about ten characters before the band wraps.
class DestinationBox final:public QComboBox {
public:
 explicit DestinationBox(QWidget* parent):QComboBox(parent){Ui::leaveWheelToPane(this);setSizeAdjustPolicy(QComboBox::AdjustToContents);setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Fixed);}
 static constexpr int NameRole=Qt::UserRole+1,ListRole=Qt::UserRole+2;
 // The list is wide enough for its longer entries ("Team bucket (S3) (not checked)").
 void showPopup()override{int wide=0;for(int i=0;i<count();++i){setItemText(i,itemData(i,ListRole).toString());wide=std::max(wide,fontMetrics().horizontalAdvance(itemData(i,ListRole).toString()));}
  view()->setMinimumWidth(wide+Ui::scaled(40));QComboBox::showPopup();}
 void hidePopup()override{QComboBox::hidePopup();for(int i=0;i<count();++i)setItemText(i,itemData(i,NameRole).toString());if(closed)closed();}
 // Runs when the list closes: changes that arrived while it was open are shown then.
 std::function<void()> closed;
 // Its natural width fits the longest name; it can shrink to about ten characters.
 QSize sizeHint()const override{return forText(widest());}
 QSize minimumSizeHint()const override{return forText(std::min(widest(),fontMetrics().horizontalAdvance(QLatin1Char('x'))*10));}
private:
 int widest()const{int w=0;for(int i=0;i<count();++i)w=std::max(w,fontMetrics().horizontalAdvance(itemData(i,NameRole).toString()));return w;}
 QSize forText(int width)const{
  ensurePolished();QStyleOptionComboBox option;initStyleOption(&option);
  auto size=style()->sizeFromContents(QStyle::CT_ComboBox,&option,QSize(width+Ui::scaled(4),fontMetrics().height()),this);
  size.setHeight(std::max(size.height(),QComboBox::sizeHint().height()));return size;
 }
};
// A blocking reason above the band: an alert glyph, the reason in error text and its action. The action drops under
// the text when the line is narrow.
class BlockingLine final:public QWidget {
public:
 BlockingLine(const PageComposer::Line& line,QWidget* parent):QWidget(parent){
  setObjectName("pageBlockingLine");row_=new QHBoxLayout(this);row_->setContentsMargins(0,0,0,0);row_->setSpacing(space(Space::s));column_=new QVBoxLayout;column_->setContentsMargins(0,0,0,0);column_->setSpacing(space(Space::xs));
  glyph_=new QLabel(this);const int side=Ui::scaled(16);const auto& t=Theme::current();
  glyph_->setPixmap(Ui::icon(line.error||line.warning?"alert":"info",line.setup?t.textMuted:line.error?t.danger:line.warning?t.warning:t.textSecondary).pixmap(side,side));glyph_->setAlignment(Qt::AlignHCenter|Qt::AlignTop);
  text_=Ui::label(line.text,line.setup||line.warning?"body":line.error?"danger":"secondary",this);text_->setObjectName("pageBlockingText");text_->setTextFormat(Qt::PlainText);text_->setWordWrap(true);
  // Top-aligned inside its cell: a wrapped label taller than its text would otherwise centre the text, dropping it
  // below the glyph.
  // Expanding, and still height-for-width: a size policy set without that flag (setWordWrap sets it) makes layouts
  // size the text by its two-line hint, an empty line under a sentence that fits one.
  text_->setAlignment(Qt::AlignLeft|Qt::AlignTop);{QSizePolicy policy(QSizePolicy::Expanding,QSizePolicy::Preferred);policy.setHeightForWidth(true);text_->setSizePolicy(policy);}
  // The glyph is centred on the first line's capitals, not its line box, however many lines the text wraps to.
  text_->ensurePolished();const QFontMetricsF metrics(text_->font());const qreal cap=metrics.capHeight()>0?metrics.capHeight():metrics.tightBoundingRect(QStringLiteral("H")).height();
  const int top=std::max(0,int(std::lround(text_->contentsMargins().top()+metrics.ascent()-cap/2-side/2.0)));
  // The glyph's box is one text line tall, so it lines up with the first line whether the row is top-aligned or
  // centred on a button.
  glyph_->setContentsMargins(0,top,0,0);glyph_->setFixedSize(side,std::max(top+side,text_->fontMetrics().lineSpacing()));
  if(!line.actionLabel.isEmpty()){button_=new QPushButton(line.actionLabel,this);button_->setObjectName("pageBlockingAction");button_->setProperty("pageAction",line.action);button_->setAutoDefault(false);button_->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);
   if(!line.actionName.isEmpty()){button_->setToolTip(line.actionName);button_->setAccessibleName(line.actionName);}}
  place(false,false);
 }
 QPushButton* button()const{return button_;}
protected:
 void resizeEvent(QResizeEvent* e)override{QWidget::resizeEvent(e);if(button_){
  const int room=width()-button_->sizeHint().width()-glyph_->width()-2*space(Space::s);const bool stack=room<std::min(text_->sizeHint().width(),Ui::scaled(260));
  // One line of text beside its button: glyph and text are centred on the button.
  const bool centred=!stack&&text_->fontMetrics().horizontalAdvance(text_->text())<=room;
  if(stack!=stacked_||centred!=centred_)place(stack,centred);}}
private:
 // The glyph and text in a row; the button beside the text, or under it when narrow.
 void place(bool stack,bool centred){
  stacked_=stack;centred_=centred;
  if(row_->indexOf(glyph_)<0){row_->addWidget(glyph_);column_->addWidget(text_);row_->addLayout(column_,1);}
  if(button_){column_->removeWidget(button_);row_->removeWidget(button_);if(stack)column_->addWidget(button_,0,Qt::AlignLeft);else row_->addWidget(button_,0,Qt::AlignVCenter);}
  // One line of text beside its button is centred on it, glyph too; otherwise both sit at the top.
  row_->setAlignment(glyph_,centred?Qt::AlignVCenter:Qt::AlignTop);row_->setAlignment(column_,centred?Qt::AlignVCenter:Qt::Alignment());
 }
 QHBoxLayout* row_;QVBoxLayout* column_;QLabel *glyph_,*text_;QPushButton* button_=nullptr;bool stacked_=false,centred_=false;
};
// A note under the band and its text action, which follows the text on its line and drops under it when narrow.
class NoteLine final:public QWidget {
public:
 NoteLine(const PageComposer::Line& line,QWidget* parent):QWidget(parent){
  setObjectName("pageNote");grid_=new QGridLayout(this);grid_->setContentsMargins(0,0,0,0);grid_->setHorizontalSpacing(space(Space::s));grid_->setVerticalSpacing(space(Space::xs));
  text_=Ui::label(line.text,line.body?"body":"secondary",this);text_->setObjectName("pageNoteText");text_->setTextFormat(Qt::PlainText);text_->setWordWrap(true);text_->setAlignment(Qt::AlignLeft|Qt::AlignTop);
  if(!line.actionLabel.isEmpty()){
   button_=new QPushButton(line.actionLabel,this);button_->setObjectName("pageNoteAction");Ui::role(button_,"textAction");button_->setProperty("uiFlush",true);button_->setAutoDefault(false);
   // The action is exactly one text line tall, so it sits on the note's line.
   text_->ensurePolished();button_->setFixedHeight(text_->fontMetrics().lineSpacing());button_->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);
  }
  place(false);
 }
 QPushButton* button()const{return button_;}
protected:
 void resizeEvent(QResizeEvent* e)override{QWidget::resizeEvent(e);if(button_){const bool stack=text_->sizeHint().width()+space(Space::s)+button_->sizeHint().width()>width();if(stack!=stacked_)place(stack);}}
private:
 void place(bool stack){
  stacked_=stack;for(auto* w:{static_cast<QWidget*>(text_),static_cast<QWidget*>(button_)})if(w)grid_->removeWidget(w);
  for(int c=0;c<3;++c)grid_->setColumnStretch(c,0);
  if(!button_){grid_->addWidget(text_,0,0);grid_->setColumnStretch(0,1);return;}
  if(stack){grid_->addWidget(text_,0,0);grid_->addWidget(button_,1,0,Qt::AlignLeft);grid_->setColumnStretch(0,1);}
  else{grid_->addWidget(text_,0,0,Qt::AlignTop);grid_->addWidget(button_,0,1,Qt::AlignTop);grid_->setColumnStretch(2,1);}
 }
 QGridLayout* grid_;QLabel* text_;QPushButton* button_=nullptr;bool stacked_=false;
};
// One item of the page: its number, preview, name and size, caption, and the tools in fixed slots at the right.
class RowWidget final:public QWidget {
public:
 RowWidget(PageComposer* composer,QWidget* parent):QWidget(parent),composer_(composer){
  setObjectName("pageRow");setAttribute(Qt::WA_Hover,false);
  auto* row=new QHBoxLayout(this);row->setContentsMargins(space(Space::m),space(Space::s),space(Space::s),space(Space::s));row->setSpacing(space(Space::m));
  number_=Ui::label({},"secondary",this);number_->setObjectName("pageRowNumber");number_->setAlignment(Qt::AlignRight|Qt::AlignTop);number_->setFixedWidth(fontMetrics().horizontalAdvance("50")+Ui::scaled(4));
  // At large text the preview shrinks and the drag handle goes (the arrows and Alt+Up/Alt+Down still move rows), so
  // the caption keeps its width.
  const bool large=Ui::textScale()>=1.25;
  thumb_=new QLabel(this);thumb_->setObjectName("pageRowThumbnail");const int side=Ui::scaled(large?32:64);thumb_->setFixedSize(side,side);thumb_->setAlignment(Qt::AlignCenter);
  auto* body=new QVBoxLayout;body->setSpacing(space(Space::xs));
  auto* head=new QHBoxLayout;head->setSpacing(space(Space::s));
  name_=new Ui::ElidedLabel(this);name_->setObjectName("pageRowName");name_->setElideMode(Qt::ElideMiddle);Ui::role(name_,"strong");
  size_=Ui::label({},"secondary",this);size_->setObjectName("pageRowSize");size_->setAlignment(Qt::AlignRight|Qt::AlignVCenter);
  head->addWidget(name_,1);head->addWidget(size_);body->addLayout(head);
  caption_=new QPlainTextEdit(this);caption_->setObjectName("pageRowCaption");caption_->setPlaceholderText(putgd::strings::ui::page_composer::caption_optional());caption_->setTabChangesFocus(true);
  caption_->setLineWrapMode(QPlainTextEdit::WidgetWidth);caption_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);caption_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  caption_->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);caption_->installEventFilter(composer);caption_->viewport()->installEventFilter(composer);
  body->addWidget(caption_);
  count_=Ui::label({},"secondary",this);count_->setObjectName("pageRowCaptionCount");count_->hide();body->addWidget(count_,0,Qt::AlignRight);
  noCopy_=Ui::label(putgd::strings::ui::page_composer::no_copy_left_on_computer(),"danger",this);noCopy_->setObjectName("pageRowNoCopy");noCopy_->setWordWrap(true);noCopy_->hide();body->addWidget(noCopy_);
  up_=new MutedButton("up",this);up_->setObjectName("pageRowMoveUp");up_->setToolTip(putgd::strings::ui::page_composer::move_up_alt_up());
  down_=new MutedButton("down",this);down_->setObjectName("pageRowMoveDown");down_->setToolTip(putgd::strings::ui::page_composer::move_down_alt_down());
  handle_=new DragHandle(this);handle_->setObjectName("pageRowDrag");handle_->setToolTip(putgd::strings::ui::page_composer::drag_to_reorder());
  remove_=new MutedButton("close",this);remove_->setObjectName("pageRowRemove");remove_->setToolTip(putgd::strings::ui::page_composer::remove_from_album());
  large_=large;for(QWidget* w:{static_cast<QWidget*>(up_),static_cast<QWidget*>(down_),static_cast<QWidget*>(handle_)}){auto policy=w->sizePolicy();policy.setRetainSizeWhenHidden(w!=handle_||!large);w->setSizePolicy(policy);}
  for(QWidget* w:{static_cast<QWidget*>(up_),static_cast<QWidget*>(down_),static_cast<QWidget*>(remove_)})w->installEventFilter(composer);
  auto* tools=new QHBoxLayout;tools->setSpacing(0);tools->addWidget(up_);tools->addWidget(down_);tools->addWidget(handle_);tools->addSpacing(space(Space::s));tools->addWidget(remove_);
  row->addWidget(number_,0,Qt::AlignTop);row->addWidget(thumb_,0,Qt::AlignTop);row->addLayout(body,1);row->addLayout(tools);row->setAlignment(tools,Qt::AlignTop);
  QObject::connect(caption_->document()->documentLayout(),&QAbstractTextDocumentLayout::documentSizeChanged,this,[this]{fitCaption();});
  QObject::connect(caption_,&QPlainTextEdit::textChanged,this,[this]{if(syncing_)return;limitCaption();composer_->setCaption(index_,caption_->toPlainText());updateCount();});
  QObject::connect(up_,&QToolButton::clicked,this,[this]{composer_->moveRow(index_,index_-1);});
  QObject::connect(down_,&QToolButton::clicked,this,[this]{composer_->moveRow(index_,index_+1);});
  QObject::connect(remove_,&QToolButton::clicked,this,[this]{composer_->removeRows({index_},true);});
  handle_->started=[this]{startDrag();};
  fitCaption();
 }
 int index()const{return index_;}
 QPlainTextEdit* caption()const{return caption_;}
 QString problem()const{return noCopy_->text();}
 QToolButton* moveUp()const{return up_;}QToolButton* moveDown()const{return down_;}QToolButton* remove()const{return remove_;}
 void setMarked(bool on){if(marked_!=on){marked_=on;update();}}
 // The over-limit line suggests removing this row: its size reads in the danger colour.
 void setSuggested(bool on){if(suggested_!=on){suggested_=on;Ui::role(size_,suggested_?"danger":"secondary");}}
 void setThumbnail(const QImage& image){thumbnail_=image;paintThumbnail();}
 void set(int index,int count,const QJsonObject& draft,const QJsonObject& resolved){
  index_=index;available_=resolved.value("available").toBool(true);video_=resolved.value("isVideo").toBool()||draft.value("type").toString().startsWith("video/");
  type_=draft.value("type").toString();
  const auto name=resolved.value("uploadedName").toString(draft.value("name").toString());name_->setText(name);name_->setToolTip(name);
  number_->setText(QString::number(index+1));size_->setText(sizeText(draft.value("bytes").toInteger()));size_->setVisible(available_);if(!suggested_)Ui::role(size_,"secondary");
  const auto text=draft.value("caption").toString();if(caption_->toPlainText()!=text){syncing_=true;caption_->setPlainText(text);syncing_=false;}
  // Read-only too while Share or Discard is outstanding (the interaction flags decide it, so they are set first).
  const bool editable=available_&&!composer_->locked();
  caption_->setTextInteractionFlags(editable?Qt::TextEditorInteraction:Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);caption_->setReadOnly(!editable);captionLook();caption_->setAccessibleName(putgd::strings::ui::page_composer::row::caption_name(index+1,name));
  noCopy_->setVisible(!available_);
  // A row with no copy says why in a few words; the tooltip explains. An empty caption it can't take is not shown.
  QString why;const auto reason=resolved.value("reason").toString();
  if(!available_){
   noCopy_->setText(putgd::strings::ui::page_composer::no_copy_left_2());
   if(reason=="local_moved"){why=putgd::strings::ui::page_composer::row::local_moved();}
   else if(reason=="local_changed"){why=putgd::strings::ui::page_composer::row::local_changed();}
   else if(reason=="covered_gone"){why=putgd::strings::ui::page_composer::row::covered_gone();}
   // An image added from this computer whose copy is gone (council 2026-12-02): said on the row itself.
   else if(reason=="copy_gone"){noCopy_->setText(putgd::strings::ui::page_composer::put_gds_copy_of_image());why=noCopy_->text();}
   // #2179 Sol CR-04: said on the row itself, not only in its tooltip.
   else if(reason=="covered_lost"){noCopy_->setText(putgd::strings::ui::page_composer::row::covered_lost(name));why=noCopy_->text();}
   else{why=putgd::strings::ui::page_composer::row::retention(composer_->session_.document().value("retention").toObject().value("failedArtifactDays").toInt(7));}
  }
  caption_->setVisible(available_||!text.trimmed().isEmpty());
  setToolTip(why);noCopy_->setToolTip(why);noCopy_->setAccessibleDescription(why);
  // With one row there is nothing to drag: the handle keeps its slot but shows nothing.
  // With one row nothing can move: the arrows and the handle go and give their space to the caption. With more, a
  // row that can't move keeps their slots so the columns line up.
  for(QWidget* w:{static_cast<QWidget*>(up_),static_cast<QWidget*>(down_),static_cast<QWidget*>(handle_)}){auto policy=w->sizePolicy();policy.setRetainSizeWhenHidden(count>1&&(w!=handle_||!large_));w->setSizePolicy(policy);}
  up_->setVisible(available_&&count>1);down_->setVisible(available_&&count>1);handle_->setVisible(available_&&!large_&&count>1);handle_->setEnabled(count>1);
  handle_->setToolTip(count>1?putgd::strings::ui::page_composer::drag_to_reorder():QString());if(count>1)handle_->setCursor(Qt::OpenHandCursor);else handle_->unsetCursor();
  const bool unlocked=!composer_->locked();
  up_->setEnabled(unlocked&&available_&&index>0);down_->setEnabled(unlocked&&available_&&index+1<count);remove_->setEnabled(unlocked);handle_->setEnabled(unlocked&&count>1);
  // Screen readers hear which step and which file, kept current as rows move.
  up_->setAccessibleName(putgd::strings::ui::page_composer::row::move_up_name(index+1,name));down_->setAccessibleName(putgd::strings::ui::page_composer::row::move_down_name(index+1,name));remove_->setAccessibleName(putgd::strings::ui::page_composer::row::remove_name(index+1,name));handle_->setAccessibleName(putgd::strings::ui::page_composer::row::drag_name(index+1,name));
  updateCount();paintThumbnail();fitCaption();
 }
 void resizeEvent(QResizeEvent* e)override{QWidget::resizeEvent(e);fitCaption();}
 // A live theme switch: the colours this row set or painted itself follow.
 void retheme(){captionLook();paintThumbnail();update();for(auto* child:findChildren<QWidget*>())child->update();}
protected:
 void paintEvent(QPaintEvent*)override{
  QPainter p(this);p.setRenderHint(QPainter::Antialiasing);const auto& t=Theme::current();
  // A row just added carries a faint accent wash for a moment; nothing changes on hover, so rows never move.
  if(marked_){auto wash=t.accent;wash.setAlphaF(0.10);const QRectF box=QRectF(rect()).adjusted(space(Space::m),space(Space::xs),-space(Space::m),-space(Space::xs));Ui::paintRoundedBox(&p,box,wash,{},Ui::Metric::radius);
   p.fillRect(QRectF(box.left(),box.top()+space(Space::xs),std::max(2,Ui::scaled(2)),box.height()-2*space(Space::xs)),t.accent);}
  p.setPen(t.border);p.drawLine(QPointF(space(Space::m),height()-0.5),QPointF(width()-space(Space::m),height()-0.5));
 }
 void contextMenuEvent(QContextMenuEvent* e)override{
  QMenu menu(this);const int count=composer_->rowWidgets_.size();
  if(composer_->locked())return;
  auto* up=menu.addAction(putgd::strings::ui::page_composer::move_up_2());up->setShortcut(QKeySequence(Qt::ALT|Qt::Key_Up));up->setEnabled(available_&&index_>0);
  auto* down=menu.addAction(putgd::strings::ui::page_composer::move_down_2());down->setShortcut(QKeySequence(Qt::ALT|Qt::Key_Down));down->setEnabled(available_&&index_+1<count);
  auto* top=menu.addAction(putgd::strings::ui::page_composer::move_to_top());top->setEnabled(available_&&index_>0);auto* bottom=menu.addAction(putgd::strings::ui::page_composer::move_to_bottom());bottom->setEnabled(available_&&index_+1<count);
  menu.addSeparator();auto* remove=menu.addAction(putgd::strings::ui::page_composer::remove_2());
  auto* chosen=menu.exec(e->globalPos());if(!chosen)return;
  const int at=index_;
  if(chosen==up)composer_->moveRow(at,at-1);else if(chosen==down)composer_->moveRow(at,at+1);else if(chosen==top)composer_->moveRow(at,0);else if(chosen==bottom)composer_->moveRow(at,count-1);else if(chosen==remove)composer_->removeRows({at},true);
 }
private:
 void limitCaption(){
  const auto text=caption_->toPlainText();if(text.size()<=PageComposer::captionLimit)return;
  auto cursor=caption_->textCursor();const int position=std::min<int>(cursor.position(),PageComposer::captionLimit);syncing_=true;caption_->setPlainText(text.left(PageComposer::captionLimit));syncing_=false;
  cursor=caption_->textCursor();cursor.setPosition(position);caption_->setTextCursor(cursor);
 }
 void updateCount(){const int n=caption_->toPlainText().size();count_->setVisible(n>PageComposer::captionCountFrom);count_->setText(QStringLiteral("%1/%2").arg(n).arg(PageComposer::captionLimit));}
 // One line to three, then it scrolls.
 void fitCaption(){
  const int lines=std::clamp(int(std::ceil(caption_->document()->size().height())),1,3);const auto margin=caption_->document()->documentMargin();
  // The frame and padding around the text: what the field is taller than its viewport, once laid out.
  const int chrome=caption_->viewport()->height()>0&&caption_->height()>caption_->viewport()->height()?caption_->height()-caption_->viewport()->height():2*caption_->frameWidth();
  const int height=lines*caption_->fontMetrics().lineSpacing()+int(std::ceil(2*margin))+chrome+Ui::scaled(4);
  // A read-only caption is text, so it is only as tall as its lines; a field keeps the control height.
  const int fixed=caption_->isReadOnly()?height-Ui::scaled(4):std::max(height,Ui::scaled(Ui::Metric::control));if(caption_->height()!=fixed||caption_->minimumHeight()!=fixed)caption_->setFixedHeight(fixed);
  // Up to three lines show whole; past them the field scrolls.
  caption_->setVerticalScrollBarPolicy(caption_->document()->size().height()>3?Qt::ScrollBarAsNeeded:Qt::ScrollBarAlwaysOff);
 }
 void paintThumbnail(){
  const int side=thumb_->width();const qreal dpr=devicePixelRatioF();QPixmap pixmap(QSize(side,side)*dpr);pixmap.setDevicePixelRatio(dpr);pixmap.fill(Qt::transparent);
  QPainter p(&pixmap);p.setRenderHint(QPainter::Antialiasing);p.setRenderHint(QPainter::SmoothPixmapTransform);const auto& t=Theme::current();const QRectF box(0,0,side,side);
  Ui::paintRoundedBox(&p,box,t.surfaceRaised,{},Ui::Metric::smallRadius);
  if(!available_){
   // No copy: hatching instead of a picture, so the row reads as empty at a glance.
   p.save();p.setClipPath(Ui::roundedClip(&p,box,Ui::Metric::smallRadius));p.setPen(QPen(t.border,Ui::scaled(2)));for(int x=-side;x<side;x+=Ui::scaled(8))p.drawLine(QPointF(x,side),QPointF(x+side,0));p.restore();
  }else if(!thumbnail_.isNull()){
   // The whole picture, fitted and centred: a crop could hide what the item shows.
   const auto scaled=thumbnail_.scaled(QSize(side,side)*dpr,Qt::KeepAspectRatio,Qt::SmoothTransformation);const QSizeF shown(scaled.width()/dpr,scaled.height()/dpr);
   const QRectF target((side-shown.width())/2,(side-shown.height())/2,shown.width(),shown.height());
   p.save();p.setClipPath(Ui::roundedClip(&p,box,Ui::Metric::smallRadius));p.drawImage(target,scaled);p.restore();
   if(video_){const qreal disc=Ui::scaled(26);const QRectF circle((side-disc)/2,(side-disc)/2,disc,disc);p.setPen(Qt::NoPen);p.setBrush(QColor(0,0,0,128));p.drawEllipse(circle);
    const int g=Ui::scaled(14);Ui::icon("play",Theme::onMedia()).paint(&p,QRect(int(circle.center().x()-g/2.0+Ui::scaled(1)),int(circle.center().y()-g/2.0),g,g));}
  }else{
   const int g=Ui::scaled(24);Ui::icon(video_?"video":type_.startsWith("image/")?"image":"file").paint(&p,QRect((side-g)/2,(side-g)/2,g,g));
  }
  Ui::paintRoundedBox(&p,box,{},t.border,Ui::Metric::smallRadius);p.end();thumb_->setPixmap(pixmap);
 }
 // A caption that can't change reads as text, not as a field: no frame, no inset (flush with the file name), muted,
 // still selectable.
 void captionLook(){
  caption_->setFrameShape(available_?QFrame::StyledPanel:QFrame::NoFrame);caption_->document()->setDocumentMargin(available_?4:0);
  auto palette=caption_->palette();palette.setColor(QPalette::Text,available_?Theme::current().text:Theme::current().textMuted);palette.setColor(QPalette::Base,available_?Theme::current().surfaceRaised:QColor(Qt::transparent));caption_->setPalette(palette);
 }
 void startDrag();
 PageComposer* composer_;int index_=0;bool available_=true,video_=false,marked_=false,suggested_=false,syncing_=false,large_=false;QString type_;QImage thumbnail_;
 QLabel *number_,*thumb_,*size_,*count_,*noCopy_;Ui::ElidedLabel* name_;QPlainTextEdit* caption_;MutedButton *up_,*down_,*remove_;DragHandle* handle_;
};
// The drop place: a 2 px accent line.
class DropLine final:public QWidget {public:using QWidget::QWidget;protected:void paintEvent(QPaintEvent*)override{QPainter(this).fillRect(rect(),Theme::current().accent);}};
// The rows' container: it takes a dragged row, shows the drop place as a 2 px accent line and scrolls near its edges.
class RowList final:public QWidget {
public:
 RowList(PageComposer* composer,QWidget* parent):QWidget(parent),composer_(composer){
  setObjectName("pageRows");setAcceptDrops(true);line_=new DropLine(this);line_->setObjectName("pageDropLine");line_->setAttribute(Qt::WA_TransparentForMouseEvents);line_->hide();
  scroll_.setInterval(30);QObject::connect(&scroll_,&QTimer::timeout,this,[this]{if(auto* bar=composer_->scroll_->verticalScrollBar())bar->setValue(bar->value()+step_);});
 }
protected:
 // Files from elsewhere (a file manager) are the window's to take: Qt doesn't pass an ignored drag on to a parent, so
 // the list hands them to the window's own file-drop handling.
 void dragEnterEvent(QDragEnterEvent* e)override{if(e->mimeData()->hasFormat(rowMime)){e->acceptProposedAction();}else composer_->dragEnterEvent(e);}
 void dragMoveEvent(QDragMoveEvent* e)override{
  if(!e->mimeData()->hasFormat(rowMime)){composer_->dragMoveEvent(e);return;}e->acceptProposedAction();const int y=e->position().toPoint().y();target_=dropIndex(y);
  const auto& rows=composer_->rowWidgets_;const int at=target_<rows.size()?rows[target_]->y():(rows.isEmpty()?0:rows.last()->geometry().bottom()+1);
  const int thick=std::max(2,Ui::scaled(2));line_->setGeometry(space(Space::m),std::max(0,at-thick/2),width()-2*space(Space::m),thick);
  line_->show();line_->raise();
  // Near the visible edges the list scrolls while the drag waits there.
  const auto inView=composer_->scroll_->viewport()->mapFrom(this,QPoint(0,y));const int edge=Ui::scaled(32),h=composer_->scroll_->viewport()->height();
  step_=inView.y()<edge?-Ui::scaled(12):inView.y()>h-edge?Ui::scaled(12):0;if(step_)scroll_.start();else scroll_.stop();
 }
 void dragLeaveEvent(QDragLeaveEvent*)override{line_->hide();scroll_.stop();}
 void dropEvent(QDropEvent* e)override{
  line_->hide();scroll_.stop();if(!e->mimeData()->hasFormat(rowMime)){composer_->dropEvent(e);return;}
  const int from=e->mimeData()->data(rowMime).toInt();int to=dropIndex(e->position().toPoint().y());if(to>from)--to;
  e->acceptProposedAction();if(to!=from)composer_->moveRow(from,to);
 }
private:
 int dropIndex(int y)const{const auto& rows=composer_->rowWidgets_;for(int i=0;i<rows.size();++i)if(y<rows[i]->geometry().center().y())return i;return int(rows.size());}
 PageComposer* composer_;QWidget* line_;QTimer scroll_;int step_=0,target_=0;
};
void RowWidget::startDrag(){
 auto* drag=new QDrag(this);auto* mime=new QMimeData;mime->setData(rowMime,QByteArray::number(index_));drag->setMimeData(mime);
 const qreal dpr=devicePixelRatioF();QPixmap image(size()*dpr);image.setDevicePixelRatio(dpr);image.fill(Qt::transparent);render(&image);drag->setPixmap(image.scaledToWidth(int(std::min(width(),Ui::scaled(320))*dpr),Qt::SmoothTransformation));
 drag->exec(Qt::MoveAction);
}
}
using page::RowWidget;
PageComposer::PageComposer(UiSession& session,QWidget* parent):QWidget(parent,Qt::Window),session_(session){
 setObjectName("pageComposer");setWindowTitle(putgd::strings::core::window::title(putgd::strings::ui::page_composer::album_topic()));setAttribute(Qt::WA_DeleteOnClose,false);
 Ui::styleWindow(*this);
 auto* root=new QVBoxLayout(this);root->setContentsMargins(0,0,0,0);root->setSpacing(0);
 // #2288: put.gd's own window frame and header, as History, the editor and Review have, so the window reads as the
 // app's rather than the desktop's. Compact, as Review's: the rows need the height. Where the desktop draws the frame
 // (PUTGD_SYSTEM_DECORATIONS=1) its title bar names the window and the header stays hidden.
 header_=Ui::WindowHeader::install(this,root,nullptr,Ui::WindowHeader::Density::Compact);header_->setAccessibleName(putgd::strings::ui::page_composer::album());
 if(auto* name=header_->findChild<Ui::ElidedLabel*>("brandName"))name->setText(putgd::strings::ui::page_composer::album());
 auto* top=top_=new QVBoxLayout;top->setContentsMargins(space(Space::l),space(Space::l),space(Space::l),space(Space::s));top->setSpacing(space(Space::s));
 title_=new QLineEdit(this);title_->setObjectName("pageTitle");title_->setPlaceholderText(putgd::strings::ui::page_composer::title_optional());title_->setAccessibleName(putgd::strings::ui::page_composer::album_title());title_->setMaxLength(titleLimit);title_->installEventFilter(this);
 top->addWidget(title_);
 // Council 2026-12-02: one quiet line says what this is while it isn't shared ("Unfinished album · not shared yet"),
 // with Add images… beside it once the album has items (the empty state offers it in the list's place).
 {auto* line=new QHBoxLayout;line->setSpacing(space(Space::s));
  unfinished_=Ui::label({},"secondary",this);unfinished_->setObjectName("pageUnfinished");unfinished_->setTextFormat(Qt::PlainText);unfinished_->setWordWrap(true);line->addWidget(unfinished_,1);
  addImages_=new QPushButton(putgd::strings::ui::page_composer::add_images(),this);addImages_->setObjectName("pageAddImages");Ui::role(addImages_,"quiet");addImages_->setIcon(Ui::icon("upload"));addImages_->setAutoDefault(false);
  addImages_->setToolTip(putgd::strings::ui::page_composer::add_images_from_computer());connect(addImages_,&QPushButton::clicked,this,&PageComposer::addImagesRequested);line->addWidget(addImages_,0,Qt::AlignVCenter);
  top->addLayout(line);}
 keeps_=Ui::label(putgd::strings::ui::page_composer::the_album_keeps_its_own(),"secondary",this);keeps_->setObjectName("pageKeepsCopies");top->addWidget(keeps_);root->addLayout(top);
 // A draft that takes a moment to read says so instead of showing stale rows.
 loading_=new Ui::ActivityStrip(this);loading_->setObjectName("pageLoading");root->addWidget(loading_);loadingDelay_=new QTimer(this);loadingDelay_->setSingleShot(true);loadingDelay_->setInterval(300);
 connect(loadingDelay_,&QTimer::timeout,this,[this]{if(refreshing_)loading_->start(putgd::strings::ui::page_composer::reading_the_album());});
 {auto* edge=Ui::rule(this);edge->setObjectName("pageListEdge");root->addWidget(edge);}
 stack_=new QStackedWidget(this);stack_->setObjectName("pageItems");
 scroll_=new QScrollArea(stack_);scroll_->setObjectName("pageItemsScroll");scroll_->setWidgetResizable(true);scroll_->setFrameShape(QFrame::NoFrame);Ui::transparentView(scroll_);scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
 list_=new page::RowList(this,scroll_);rowsLayout_=new QVBoxLayout(list_);rowsLayout_->setContentsMargins(space(Space::xs),0,space(Space::xs),0);rowsLayout_->setSpacing(0);rowsLayout_->addStretch(1);scroll_->setWidget(list_);list_->setAutoFillBackground(false);
 empty_=new QWidget(stack_);empty_->setObjectName("pageEmpty");{auto* box=new QVBoxLayout(empty_);box->addStretch(1);auto* text=Ui::label(emptyHint(),"secondary",empty_);text->setObjectName("pageEmptyText");text->setWordWrap(true);text->setAlignment(Qt::AlignCenter);box->addWidget(text);
  // Its two ways in, side by side: images from this computer, or items from History.
  auto* buttons=new QHBoxLayout;buttons->setSpacing(space(Space::s));buttons->addStretch(1);
  auto* add=new QPushButton(putgd::strings::ui::page_composer::add_images(),empty_);add->setObjectName("pageEmptyAddImages");add->setIcon(Ui::icon("upload"));add->setAutoDefault(false);connect(add,&QPushButton::clicked,this,&PageComposer::addImagesRequested);buttons->addWidget(add);
  auto* open=new QPushButton(putgd::strings::ui::page_composer::open_history(),empty_);open->setObjectName("pageOpenHistory");open->setAutoDefault(false);connect(open,&QPushButton::clicked,this,&PageComposer::historyRequested);buttons->addWidget(open);
  buttons->addStretch(1);box->addLayout(buttons);box->addStretch(2);}
 // Image files dropped anywhere on the window go into the album, as Add images… does (council 2026-12-02).
 setAcceptDrops(true);
 stack_->addWidget(scroll_);stack_->addWidget(empty_);root->addWidget(stack_,1);
 blockingBox_=new QWidget(this);blockingBox_->setObjectName("pageBlocking");blockingLayout_=new QVBoxLayout(blockingBox_);blockingLayout_->setContentsMargins(space(Space::l),space(Space::s),space(Space::l),space(Space::s));blockingLayout_->setSpacing(space(Space::s));blockingBox_->hide();root->addWidget(blockingBox_);
 auto* surface=new Ui::Surface("surface",Qt::TopEdge,this);surface->setObjectName("pageBand");root->addWidget(surface);
 auto* surfaceBox=new QVBoxLayout(surface);surfaceBox->setContentsMargins(space(Space::l),space(Space::m),space(Space::l),space(Space::m));surfaceBox->setSpacing(space(Space::s));
 band_=new QWidget(surface);bandLayout_=new QVBoxLayout(band_);bandLayout_->setContentsMargins(0,0,0,0);bandLayout_->setSpacing(space(Space::s));firstRow_=new QHBoxLayout;secondRow_=new QHBoxLayout;for(auto* r:{firstRow_,secondRow_}){r->setSpacing(space(Space::s));bandLayout_->addLayout(r);}
 discard_=new QPushButton(putgd::strings::ui::page_composer::discard_album(),band_);discard_->setObjectName("pageDiscard");Ui::role(discard_,"quiet");discard_->setProperty("uiFlush",true);discard_->setAutoDefault(false);
 // As wide as its longer label, so the band doesn't shift when a title or caption adds the "…".
 discard_->ensurePolished();discard_->setText(putgd::strings::ui::page_composer::discard_album_2());discard_->setMinimumWidth(discard_->sizeHint().width());discard_->setText(putgd::strings::ui::page_composer::discard_album());
 toLabel_=Ui::label(putgd::strings::ui::page_composer::to(),"secondary",band_);toLabel_->setObjectName("pageToLabel");
 to_=new page::DestinationBox(band_);to_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);to_->setObjectName("pageDestination");to_->closed=[this]{QTimer::singleShot(0,this,[this]{updateBand();});};to_->setAccessibleName(putgd::strings::ui::page_composer::share_to());toLabel_->setBuddy(to_);
 encrypt_=new QPushButton(putgd::strings::ui::page_composer::encrypt(),band_);encrypt_->setObjectName("pageEncrypt");encrypt_->setCheckable(true);encrypt_->setIcon(Ui::icon("lock"));encrypt_->setProperty("uiIconBase",QSize(20,20));encrypt_->setIconSize(QSize(Ui::scaled(20),Ui::scaled(20)));Ui::role(encrypt_,"quiet");encrypt_->setAutoDefault(false);encrypt_->setProperty("uiAccentWhenOn",true);
 total_=Ui::label({},"secondary",band_);total_->setObjectName("pageTotal");
 share_=new QPushButton(putgd::strings::ui::page_composer::share_album(),band_);share_->setObjectName("pageShare");Ui::role(share_,"primary");share_->setAutoDefault(false);share_->setDefault(false);
 surfaceBox->addWidget(band_);
 notesScroll_=new QScrollArea(surface);notesScroll_->setObjectName("pageNotesScroll");notesScroll_->setFrameShape(QFrame::NoFrame);notesScroll_->setWidgetResizable(true);Ui::transparentView(notesScroll_);notesScroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
 notesBox_=new QWidget(notesScroll_);notesBox_->setObjectName("pageNotes");notesLayout_=new QVBoxLayout(notesBox_);notesLayout_->setContentsMargins(0,0,0,0);notesLayout_->setSpacing(space(Space::xs));notesScroll_->setWidget(notesBox_);notesBox_->setAutoFillBackground(false);notesScroll_->hide();
 surfaceBox->addWidget(notesScroll_);
 if(Theme::silver())receipt_=Ui::floatingFeedback(surface);
 saveDelay_=new QTimer(this);saveDelay_->setSingleShot(true);saveDelay_->setInterval(400);connect(saveDelay_,&QTimer::timeout,this,[this]{save();});
 addingDelay_=new QTimer(this);addingDelay_->setSingleShot(true);addingDelay_->setInterval(400);connect(addingDelay_,&QTimer::timeout,this,[this]{if(adding_>0){addingShown_=true;updateLines();updateBand();}});
 markTimer_=new QTimer(this);markTimer_->setSingleShot(true);markTimer_->setInterval(2500);connect(markTimer_,&QTimer::timeout,this,[this]{marked_.clear();for(auto* row:rowWidgets_)row->setMarked(false);});
 connect(title_,&QLineEdit::textEdited,this,&PageComposer::setTitle);title_->installEventFilter(this);
 connect(discard_,&QPushButton::clicked,this,[this]{discard(true);});
 connect(to_,&QComboBox::activated,this,[this](int index){setDestination(to_->itemData(index).toString(),true);});
 connect(encrypt_,&QPushButton::clicked,this,[this](bool on){setEncrypt(on,true);});
 connect(share_,&QPushButton::clicked,this,[this]{share();});
 for(const auto& keys:{QKeySequence(Qt::CTRL|Qt::Key_Return),QKeySequence(Qt::CTRL|Qt::Key_Enter)}){auto* shortcut=new QShortcut(keys,this);shortcut->setContext(Qt::WindowShortcut);connect(shortcut,&QShortcut::activated,this,[this]{if(share_->isEnabled())share();});}
 connect(&session_,&UiSession::pageDraftChanged,this,[this]{
  // Read at once: the person's unsaved edits ride on whatever it brings. A window that hasn't read the draft yet (its
  // first read failed) reads it now (#2179 Sol S34).
  if(!loaded_){if(isVisible())load();return;}if(session_.pageDraft().value("revision").toInteger(-1)==revision_)return;load();
 });
 // The destination's check and the passphrase follow live: a passed Test or an unlock enables Share without reopening.
 for(auto signal:{&UiSession::destinationStatusChanged,&UiSession::credentialsChanged})connect(&session_,signal,this,[this]{if(isVisible())load();});
 connect(&session_,&UiSession::accepted,this,[this]{if(isVisible())load();});
 // A live theme switch: rows, previews, glyphs and the Encrypt padlock follow without reopening the window.
 connect(&Theme::Notifier::instance(),&Theme::Notifier::changed,this,[this]{for(auto* row:rowWidgets_)row->retheme();linesShown_.clear();toShown_.clear();updateLines();updateBand();});
 resize(Ui::scaled(760),Ui::scaled(640));setMinimumWidth(Ui::scaled(460));stack_->setMinimumHeight(Ui::scaled(120));
 placeBand();updateLines();updateBand();
}
PageComposer::~PageComposer()=default;
void PageComposer::load(){
 if(!live_)return;
 // Until the fresh draft arrives, Share waits: rows may have lost their copies while the window was closed.
 refreshing_=true;updateBand();loadingDelay_->start();
 readDraft([this](Error error,const QJsonObject& answer,quint64 read){
  // The first read failing leaves nothing to show: it is tried again while the window is open, sooner at first, then
  // at most every 8 seconds, with a quiet line saying so (#2179 Sol S34).
  if(error&&!loaded_){readRetrying_=true;updateLines();updateBand();
   QTimer::singleShot(readRetryMs_,this,[this]{if(!loaded_&&isVisible())load();});readRetryMs_=std::min(readRetryMs_*2,8000);return;}
  if(error){setStatus(error.message,true);updateBand();return;}
  readRetrying_=false;readRetryMs_=500;adopt(answer,read);
 });
}
void PageComposer::readDraft(std::function<void(Error,const QJsonObject&,quint64 read)> then){
 // Every page.draft get goes through here, one at a time. A request while one is on its way waits for a read started
 // after it (it may have been asked because the draft changed), so requests never restart each other (#2179 Sol S6).
 if(reading_){readAfter_.append(std::move(then));return;}
 startRead({std::move(then)});
}
void PageComposer::startRead(QList<std::function<void(Error,const QJsonObject&,quint64)>> waiting){
 reading_=true;const auto read=++readCount_;
 session_.request("page.draft",{{"action","get"}},this,[this,read,waiting=std::move(waiting),answered=std::make_shared<bool>(false)](Error error,QJsonObject answer){
  // A repeated answer to the same read only counts as a draft (adopt() ignores what it already has, facts included).
  if(std::exchange(*answered,true)){if(!error)adopt(answer,read);return;}
  reading_=false;
  if(auto next=std::exchange(readAfter_,{});!next.isEmpty())startRead(std::move(next));
  // Share waits no longer, even when this answer brings nothing new (#2179 Sol S21).
  else{refreshing_=false;loadingDelay_->stop();loading_->stop();updateBand();}
  for(const auto& then:waiting)then(error,answer,read);
 });
}
QString PageComposer::rowIdOf(const QJsonObject& row,int index){
 // The resident's own name for the row; a draft from a resident before rowIds falls back to its place.
 const auto id=row.value("rowId").toString();return id.isEmpty()?QStringLiteral("@%1").arg(index):id;
}
QStringList PageComposer::rowKeys(const QJsonArray& list){QStringList out;for(int i=0;i<list.size();++i)out<<rowIdOf(list.at(i).toObject(),i);return out;}
QJsonObject PageComposer::withEdits(QJsonObject theirs,QStringList* lost)const{
 const auto& e=edits_;
 if(e.title)theirs["title"]=e.titleText;if(e.profile)theirs["profileId"]=e.profileId;if(e.encrypt)theirs["encrypt"]=e.encryptChoice;
 const auto rows=theirs.value("rows").toArray();const auto keys=rowKeys(rows);
 QJsonArray out;QStringList outKeys;
 for(int i=0;i<rows.size();++i){if(e.removed.contains(keys[i]))continue;auto row=rows.at(i).toObject();if(const auto it=e.captions.constFind(keys[i]);it!=e.captions.constEnd())row["caption"]=it->second;out.append(row);outKeys<<keys[i];}
 // The person's order for the rows they saw; rows they haven't seen (an add) follow, in the resident's order.
 if(e.order){QJsonArray ordered;QSet<QString> used;for(const auto& key:e.orderIds)if(const int at=int(outKeys.indexOf(key));at>=0){ordered.append(out.at(at));used.insert(key);}
  for(int i=0;i<out.size();++i)if(!used.contains(outKeys[i]))ordered.append(out.at(i));out=ordered;}
 // A caption typed on a row that is gone has nowhere to go: it is named, never claimed as kept.
 if(lost){const auto mine=draft_.value("rows").toArray();const auto mk=rowKeys(mine);
  for(auto it=e.captions.cbegin();it!=e.captions.cend();++it)if(!keys.contains(it.key())&&!e.removed.contains(it.key())&&!it->second.trimmed().isEmpty()){
   const int at=int(mk.indexOf(it.key()));*lost<<(at>=0?mine.at(at).toObject().value("name").toString():it.key());}}
 theirs["rows"]=out;return theirs;
}
void PageComposer::forgetGoneRows(){
 // Edits of rows the base no longer holds: a caption was named lost, a removal is done.
 const auto keys=rowKeys(base_.value("rows").toArray());
 for(auto it=edits_.captions.begin();it!=edits_.captions.end();)it=keys.contains(it.key())?std::next(it):edits_.captions.erase(it);
 for(auto it=edits_.removed.begin();it!=edits_.removed.end();)it=keys.contains(it.key())?std::next(it):edits_.removed.erase(it);
}
void PageComposer::acknowledge(const Edits& sent){
 // A field is clean once a save carrying its latest generation is answered (#2179 Sol S17): an edit made after the
 // save went out, even back to an earlier value, stays.
 auto& e=edits_;
 if(e.title&&e.title<=sent.title)e.title=0;if(e.profile&&e.profile<=sent.profile)e.profile=0;if(e.encrypt&&e.encrypt<=sent.encrypt)e.encrypt=0;if(e.order&&e.order<=sent.order)e.order=0;
 for(auto it=e.captions.begin();it!=e.captions.end();){const auto was=sent.captions.constFind(it.key());it=was!=sent.captions.cend()&&it->first<=was->first?e.captions.erase(it):std::next(it);}
 for(auto it=e.removed.begin();it!=e.removed.end();){const auto was=sent.removed.constFind(it.key());it=was!=sent.removed.cend()&&*it<=*was?e.removed.erase(it):std::next(it);}
}
void PageComposer::alignFacts(){
 QJsonArray aligned;const auto rows=draft_.value("rows").toArray();for(int i=0;i<rows.size();++i)aligned.append(facts_.value(rowIdOf(rows.at(i).toObject(),i)));rows_=aligned;
}
void PageComposer::reshow(QStringList* lost){
 // Marked rows follow their rowIds into the draft shown next, so a newer draft that removed or reordered rows never
 // moves an add's highlighting onto other rows (#2286 cubic).
 QStringList markedIds;{const auto before=draft_.value("rows").toArray();for(int i:std::as_const(marked_))if(i<before.size())markedIds<<rowIdOf(before.at(i).toObject(),i);}
 draft_=withEdits(base_,lost);forgetGoneRows();alignFacts();
 {marked_.clear();const auto now=draft_.value("rows").toArray();for(int i=0;i<int(now.size());++i)if(markedIds.contains(rowIdOf(now.at(i).toObject(),i)))marked_.insert(i);}
 if(title_->text()!=draft_.value("title").toString()){const QSignalBlocker block(title_);title_->setText(draft_.value("title").toString());}
 syncRows();updateLines();updateBand();
}
PageComposer::Adopted PageComposer::adopt(const QJsonObject& answer,quint64 read){
 Adopted out;
 const auto revision=answer.value("revision").toInteger(-1);
 // Never back to an older draft (#2179 Sol S2, S12).
 if(revision<revision_)return out;
 // Each row's resolved facts (copies, previews), by rowId, onto the rows the window shows.
 const auto resolve=[&]{if(!answer.contains("rows"))return;const auto theirs=answer.value("draft").toObject().value("rows").toArray();const auto tk=rowKeys(theirs);const auto resolved=answer.value("rows").toArray();
  facts_.clear();for(int i=0;i<tk.size()&&i<resolved.size();++i)facts_.insert(tk[i],resolved.at(i).toObject());alignFacts();};
 const auto facts=[&]{if(answer.contains("destinations"))destinations_=answer.value("destinations").toArray();if(answer.contains("defaultProfileId"))defaultProfile_=answer.value("defaultProfileId").toString();if(read)factsRead_=std::max(factsRead_,read);};
 // The same draft: from a newer read, only what isn't the draft is new; a repeated or older read's facts never replace
 // newer ones (#2179 Sol S15, S22).
 if(loaded_&&revision==revision_){if(read>factsRead_){facts();resolve();renumber();updateLines();updateBand();}return out;}
 facts();
 const bool had=pendingEdits();
 base_=answer.value("draft").toObject();revision_=revision;loaded_=true;
 reshow(&out.lost);resolve();renumber();updateLines();updateBand();
 out.draft=true;out.kept=had&&out.lost.isEmpty();
 // #2288: sized to the rows once laid out: exactly on the first read after it opened, else only taller, when rows were added.
 if(isVisible())QTimer::singleShot(0,this,[this]{fitToContent(std::exchange(fitOnRead_,false));});
 // A caption whose row another writer removed is named, whatever brought the news, in a line of its own.
 for(const auto& name:std::as_const(out.lost))if(!lostCaptions_.contains(name))lostCaptions_<<name;
 if(!out.lost.isEmpty()){updateLines();updateBand();}
 // The person's unsaved edits now ride on this draft: they are saved on it.
 if(live_&&pendingEdits()&&!discarding_){if(saving_)dirty_=true;else if(!saveDelay_->isActive())save();}
 return out;
}
QString PageComposer::changedText(const Adopted& adopted,const QString& then)const{
 // "Your edits are kept" only when every one of them was put back.
 // A caption that couldn't be kept is named in its own line (lostCaptions_).
 return adopted.kept&&adopted.lost.isEmpty()?putgd::strings::ui::page_composer::changed_kept_then(then):putgd::strings::ui::page_composer::changed_then(then);
}
void PageComposer::showAdded(const QJsonObject& answer){
 if(receipt_)Ui::feedback(receipt_,{});
 const int added=answer.value("added").toInt();
 // What the add left out, and what didn't fit, is said whatever draft the answer carries (#2280 Sol): History hands
 // these notices to the window, so nothing else tells the person their selection went in only in part.
 QList<Line> notices;
 QStringList out;for(const auto& value:answer.value("leftOut").toArray()){const auto o=value.toObject();out<<putgd::strings::ui::page_composer::left_out::item(o.value("name").toString(),leftOutReason(o.value("reason").toString(),o.value("limitBytes").toInteger()));}
 if(!out.isEmpty())notices<<Line{putgd::strings::ui::page_composer::left_out::line(out.size(),putgd::strings::list(out,putgd::strings::Conjunction::None)),{},{},false,false};
 QStringList over;for(const auto& value:answer.value("overLimit").toArray())over<<(value.isObject()?value.toObject().value("name").toString():value.toString());
 if(!over.isEmpty())notices<<Line{putgd::strings::ui::page_composer::not_added(over.size(),names(over)),{},{},false,false};
 // #2179 Sol D2, S12: an answer older than what the window already holds (a newer save got there first) never rolls
 // the window back; the window reads the draft again instead. Its notices still show; its rows aren't marked, and it
 // offers no Replace, because the draft shown isn't the one it made. They go next to the notices already shown, never
 // in their place (#2285): those may be a newer add's, with its rows marked and its Replace, and an older answer
 // takes none of that away.
 if(answer.value("revision").toInteger(-1)<revision_){
  if(added>0)addLines_<<Line{putgd::strings::ui::page_composer::added(added),{},{},false,false};
  addLines_<<notices;load();updateLines();updateBand();return;
 }
 // The person's unsaved edits (#2179 P13, Sol S14) ride on the draft the add made. A Share waiting on a save
 // compares what it showed with the result, so the new rows are never shared unseen (#2179 Sol D1).
 adopt(answer);
 const int count=int(rowWidgets_.size());
 // The earlier rows and the added ones by rowId, from the add's own draft (the added rows are its last ones), never
 // from the order shown, which local edits may have changed: Replace takes only the rows that were there before
 // (#2179 CodeRabbit, Sol CR-06).
 earlier_.clear();QStringList fresh;
 // Only when the add added something: otherwise every row would count as earlier, and Replace would empty the draft.
 if(added>0){const auto rows=answer.value("draft").toObject().value("rows").toArray();const int before=std::max(0,int(rows.size())-added);
  for(int i=0;i<int(rows.size());++i)(i<before?earlier_:fresh)<<rowIdOf(rows.at(i).toObject(),i);}
 int first=-1;addLines_.clear();marked_.clear();
 if(added>0){
  Line line{putgd::strings::ui::page_composer::added_total(added,count)};if(!earlier_.isEmpty()){line.action="replaceEarlier";line.actionLabel=putgd::strings::ui::page_composer::replace_the_earlier_size(earlier_.size());}line.error=false;line.blocks=false;
  // Partial adds and Replace are still actionable after the highlight fades.
  if(receipt_&&line.action.isEmpty()&&notices.isEmpty())Ui::success(receipt_,line.text);
  else addLines_<<line;
  const auto shown=draft_.value("rows").toArray();
  for(int i=0;i<count&&i<int(shown.size());++i)if(fresh.contains(rowIdOf(shown.at(i).toObject(),i))){if(first<0)first=i;marked_.insert(i);rowWidgets_[i]->setMarked(true);}if(live_)markTimer_->start();
 }
 addLines_<<notices;
 updateLines();updateBand();
 if(added>0&&first>=0)QTimer::singleShot(0,this,[this,first]{scrollToRow(first);});
}
void PageComposer::showReturned(){status_=putgd::strings::ui::page_composer::nothing_was_shared();statusError_=false;load();updateLines();updateBand();}
void PageComposer::setStatus(const QString& text,bool error){status_=text;statusError_=error;updateLines();updateBand();}
void PageComposer::clearAddStatus(){if(receipt_)Ui::feedback(receipt_,{});addLines_.clear();status_.clear();lostCaptions_.clear();}
void PageComposer::scrollToRow(int row){if(row>=0&&row<rowWidgets_.size()){list_->layout()->activate();scroll_->ensureWidgetVisible(rowWidgets_[row],0,Ui::scaled(24));}}
void PageComposer::syncRows(){
 const auto rows=draft_.value("rows").toArray();
 // Keep focus on the same row and control across a rebuild.
 int focusRow=-1;QString focusName;if(auto* f=QApplication::focusWidget())for(int i=0;i<rowWidgets_.size();++i)if(rowWidgets_[i]->isAncestorOf(f)){focusRow=i;focusName=f->objectName();}
 while(rowWidgets_.size()>rows.size()){auto* row=rowWidgets_.takeLast();rowsLayout_->removeWidget(row);row->deleteLater();}
 while(rowWidgets_.size()<rows.size()){auto* row=new RowWidget(this,list_);rowsLayout_->insertWidget(int(rowWidgets_.size()),row);rowWidgets_.append(row);}
 renumber();
 if(focusRow>=0&&focusRow<rowWidgets_.size())if(auto* w=rowWidgets_[focusRow]->findChild<QWidget*>(focusName);w&&w->isEnabled()&&w->isVisible())w->setFocus();
 stack_->setCurrentWidget(rows.isEmpty()?empty_:static_cast<QWidget*>(scroll_));keeps_->setVisible(!rows.isEmpty());
 if(auto* hint=empty_->findChild<QLabel*>("pageEmptyText"))hint->setText(emptyHint());
 updateUnfinished();
 // An empty draft opens with focus on its one way forward.
 if(focusOnOpen_&&loaded_){focusOnOpen_=false;if(rows.isEmpty()&&title_->text().isEmpty())if(auto* add=empty_->findChild<QPushButton*>("pageEmptyAddImages"))add->setFocus(Qt::OtherFocusReason);}
}
void PageComposer::renumber(){
 const auto rows=draft_.value("rows").toArray();
 for(int i=0;i<rowWidgets_.size();++i){
  const auto resolved=rows_.at(i).toObject();rowWidgets_[i]->set(i,int(rowWidgets_.size()),rows.at(i).toObject(),resolved);rowWidgets_[i]->setMarked(marked_.contains(i));rowWidgets_[i]->setSuggested(overRows_.contains(i));
  const auto path=resolved.value("previewPath").toString();
  if(path.isEmpty())rowWidgets_[i]->setThumbnail({});
  else if(const auto it=thumbs_.constFind(path);it!=thumbs_.constEnd())rowWidgets_[i]->setThumbnail(*it);
  // A row widget reused for another item drops the old preview at once and shows the type glyph until its own arrives.
  else if(rowWidgets_[i]->setThumbnail({}),!thumbLoading_.contains(path)){
   thumbLoading_.insert(path);auto image=std::make_shared<QImage>();const int side=Ui::scaled(64)*2;
   session_.background([path,image,side](Error&){QFileInfo file(path);if(!file.isFile()||file.size()>8*1024*1024)return QJsonObject{};QImageReader reader(path);preparePreviewReader(reader,path);const auto s=reader.size();if(!s.isValid()||qint64(s.width())*s.height()>16000000)return QJsonObject{};reader.setScaledSize(s.scaled(side,side,Qt::KeepAspectRatio).expandedTo(QSize(1,1)));*image=reader.read();return QJsonObject{};},
    this,[this,path,image](Error,QJsonObject){thumbLoading_.remove(path);thumbs_.insert(path,*image);const auto list=rows_;for(int r=0;r<rowWidgets_.size()&&r<list.size();++r)if(list.at(r).toObject().value("previewPath").toString()==path)rowWidgets_[r]->setThumbnail(*image);});
  }
 }
 // Rows that went count as gone for the next fit: items added after a removal widen and grow it again (Sol S3).
 fittedRows_=std::min(fittedRows_,int(rowWidgets_.size()));
 rebuildTabOrder();
}
void PageComposer::rebuildTabOrder(){
 // Title; Open History when empty, else each row's caption, Move up, Move down and Remove; the blocking
 // reasons' actions; the band in its visual order (it wraps); then the notes' actions.
 QList<QWidget*> order{title_};
 if(rowWidgets_.isEmpty()){if(auto* add=empty_->findChild<QPushButton*>("pageEmptyAddImages"))order<<add;if(auto* open=empty_->findChild<QPushButton*>("pageOpenHistory"))order<<open;}
 else{order<<addImages_;for(auto* row:rowWidgets_)order<<row->caption()<<row->moveUp()<<row->moveDown()<<row->remove();}
 for(auto* button:blockingBox_->findChildren<QPushButton*>("pageBlockingAction"))if(!button->property("deleting").toBool())order<<button;
 if(bandWrapped_)order<<to_<<encrypt_<<discard_<<share_;else order<<discard_<<to_<<encrypt_<<share_;
 for(auto* button:notesBox_->findChildren<QPushButton*>("pageNoteAction"))if(!button->property("deleting").toBool())order<<button;
 for(int i=1;i<order.size();++i)setTabOrder(order[i-1],order[i]);
 // The window's own controls come last, as in put.gd's other windows (Sol S5).
 header_->chromeAfter(order.last());
}
bool PageComposer::moveRow(int from,int to,bool keepFocus){
 if(locked())return false;
 auto rows=draft_.value("rows").toArray();if(from<0||from>=rows.size()||to<0||to>=rows.size()||from==to)return false;
 // One rule for the arrows, Alt+Up/Alt+Down, the menu, drag and agents: a row with no copy left stays where it is.
 if(from<rows_.size()&&!rows_.at(from).toObject().value("available").toBool(true))return false;
 const auto row=rows.at(from);rows.removeAt(from);rows.insert(to,row);draft_["rows"]=rows;
 alignFacts();
 // The row's own widget moves, so focus (a caption being typed in, Move up) stays on it.
 auto* widget=rowWidgets_.takeAt(from);rowWidgets_.insert(to,widget);rowsLayout_->removeWidget(widget);rowsLayout_->insertWidget(to,widget);
 QSet<int> marked;for(int m:std::as_const(marked_)){int i=m;if(i==from)i=to;else if(from<to&&i>from&&i<=to)--i;else if(from>to&&i>=to&&i<from)++i;marked.insert(i);}marked_=marked;
 // The control that had focus is read before renumbering: an arrow disabled at the end of the list hands focus to
 // the next control by itself, and that is Remove, where the next keypress deletes the row.
 auto* before=QApplication::focusWidget();const bool onArrow=before&&(before==widget->moveUp()||before==widget->moveDown());
 earlier_.clear();renumber();
 if(keepFocus&&onArrow&&!before->isEnabled()){auto* other=before==widget->moveUp()?widget->moveDown():widget->moveUp();(other->isEnabled()?static_cast<QWidget*>(other):static_cast<QWidget*>(widget->caption()))->setFocus(Qt::TabFocusReason);}
 else if(keepFocus){auto* f=QApplication::focusWidget();if(!f||!widget->isAncestorOf(f)||!f->isEnabled()){auto* target=widget->moveUp()->isEnabled()?static_cast<QWidget*>(widget->moveUp()):widget->moveDown()->isEnabled()?static_cast<QWidget*>(widget->moveDown()):static_cast<QWidget*>(widget->caption());if(f&&widget->isAncestorOf(f))target->setFocus(Qt::TabFocusReason);}}
 QTimer::singleShot(0,this,[this,widget]{if(rowWidgets_.contains(widget))scroll_->ensureWidgetVisible(widget,0,Ui::scaled(8));});
 edits_.order=++editCount_;edits_.orderIds=rowKeys(draft_.value("rows").toArray());
 edited();return true;
}
bool PageComposer::captioned(const QList<int>& rows)const{const auto list=draft_.value("rows").toArray();for(int r:rows)if(r>=0&&r<list.size()&&!list.at(r).toObject().value("caption").toString().trimmed().isEmpty())return true;return false;}
bool PageComposer::typed()const{return !draft_.value("title").toString().trimmed().isEmpty()||captioned([&]{QList<int> all;for(int i=0;i<draft_.value("rows").toArray().size();++i)all<<i;return all;}());}
bool PageComposer::ask(const QString& topic,const QString& text,const QString& action){return Ui::confirm(this,topic,text,action,true);}
void PageComposer::removeRows(QList<int> rows,bool askFirst,std::function<void(bool)> done){
 if(locked()){if(done)done(false);return;}
 auto list=draft_.value("rows").toArray();rows.erase(std::remove_if(rows.begin(),rows.end(),[&](int r){return r<0||r>=list.size();}),rows.end());
 std::sort(rows.begin(),rows.end());rows.erase(std::unique(rows.begin(),rows.end()),rows.end());
 if(rows.isEmpty()){if(done)done(false);return;}
 QStringList ids;for(int r:std::as_const(rows))ids<<rowIdOf(list.at(r).toObject(),r);
 if(askFirst&&captioned(rows)){
  if(!ask(rows.size()==1?putgd::strings::ui::page_composer::remove_title_one():putgd::strings::ui::page_composer::remove_title_many(),putgd::strings::ui::page_composer::remove_items_question(rows.size()),putgd::strings::ui::page_composer::remove_2())){if(done)done(false);return;}
  // The question runs its own event loop: a newer draft (rows added, moved or removed elsewhere) may have arrived
  // meanwhile. The confirmed rows are found again by rowId in the draft shown now; nothing else is touched (#2179).
  if(locked()){if(done)done(false);return;}
  list=draft_.value("rows").toArray();rows.clear();for(int i=0;i<int(list.size());++i)if(ids.contains(rowIdOf(list.at(i).toObject(),i)))rows<<i;
  if(rows.isEmpty()){if(done)done(false);return;}
 }
 for(int r:std::as_const(rows))edits_.removed.insert(rowIdOf(list.at(r).toObject(),r),++editCount_);
 for(int i=int(rows.size())-1;i>=0;--i){const int r=rows[i];list.removeAt(r);auto* widget=rowWidgets_.takeAt(r);rowsLayout_->removeWidget(widget);widget->deleteLater();}
 draft_["rows"]=list;alignFacts();marked_.clear();earlier_.clear();renumber();stack_->setCurrentWidget(list.isEmpty()?empty_:static_cast<QWidget*>(scroll_));keeps_->setVisible(!list.isEmpty());updateUnfinished();
 // The last row gone: focus goes to the empty draft's one way forward, not nowhere.
 if(list.isEmpty())if(auto* add=empty_->findChild<QPushButton*>("pageEmptyAddImages"))add->setFocus(Qt::OtherFocusReason);
 edited();if(done)done(true);
}
void PageComposer::removeUnavailable(bool askFirst,std::function<void(bool)> done){QList<int> rows;for(int i=0;i<rows_.size();++i)if(!rows_.at(i).toObject().value("available").toBool(true))rows<<i;removeRows(rows,askFirst,std::move(done));}
void PageComposer::replaceEarlier(bool askFirst,std::function<void(bool)> done){removeRows(earlierRows(),askFirst,std::move(done));}
QList<int> PageComposer::earlierRows()const{QList<int> out;const auto rows=draft_.value("rows").toArray();for(int i=0;i<int(rows.size());++i)if(earlier_.contains(rowIdOf(rows.at(i).toObject(),i)))out<<i;return out;}
void PageComposer::setCaption(int row,const QString& text){
 if(locked())return;
 auto rows=draft_.value("rows").toArray();if(row<0||row>=rows.size())return;auto o=rows.at(row).toObject();if(o.value("caption").toString()==text)return;
 o["caption"]=text.left(captionLimit);rows[row]=o;draft_["rows"]=rows;
 edits_.captions.insert(rowIdOf(o,row),{++editCount_,o.value("caption").toString()});edited(false);
}
void PageComposer::setTitle(const QString& text){if(locked())return;auto title=text;title.replace(QRegularExpression("[\\r\\n]+")," ");title=title.left(titleLimit);if(draft_.value("title").toString()==title)return;draft_["title"]=title;edits_.title=++editCount_;edits_.titleText=title;edited(false);}
void PageComposer::setDestination(const QString& profileId,bool user){
 if(locked()){updateBand();return;}
 if(profileId==chosenProfile()&&!draft_.value("profileId").toString().isEmpty())return;
 if(destination(profileId).isEmpty())return;Q_UNUSED(user);draft_["profileId"]=profileId;edits_.profile=++editCount_;edits_.profileId=profileId;edited();
}
bool PageComposer::canEncrypt()const{
 const auto dest=destination(chosenProfile());if(dest.isEmpty())return false;
 // Unlike the editor, Encrypt can be turned on before the check passes: Share waits for the check anyway, so a passed
 // Test never shares plain a page meant to be encrypted.
 return dest.value("encrypt").toObject().value("available").toBool()||dest.value("check").toObject().value("state").toString()!="passed";
}
void PageComposer::setEncrypt(bool on,bool user){
 if(locked()){updateBand();return;}
 if(on&&!canEncrypt()){const auto reason=destination(chosenProfile()).value("encrypt").toObject().value("reason").toString();updateBand();if(!reason.isEmpty())setStatus(reason,false);return;}
 Q_UNUSED(user);if(draft_.value("encrypt").isBool()&&draft_.value("encrypt").toBool()==on){updateBand();return;}draft_["encrypt"]=on;edits_.encrypt=++editCount_;edits_.encryptChoice=on;edited();
}
bool PageComposer::encryptDefault()const{
 const auto dest=destination(chosenProfile());if(dest.isEmpty())return false;const auto mode=dest.value("encrypt").toObject().value("mode").toString();
 if(mode=="on"||mode=="passphrase")return true;
 for(const auto& value:rows_){const auto row=value.toObject();if((row.value("encryptedSource").toBool()||row.value("protonSource").toBool())&&canEncrypt())return true;}
 return false;
}
bool PageComposer::encryptOn()const{const auto choice=draft_.value("encrypt");return choice.isBool()?choice.toBool():encryptDefault();}
QJsonObject PageComposer::destination(const QString& profileId)const{if(profileId.isEmpty())return {};for(const auto& value:destinations_){const auto o=value.toObject();if(o.value("profileId").toString()==profileId)return o.value("pageUnavailable").toString().isEmpty()?o:QJsonObject{};}return {};}
QJsonObject PageComposer::anyDestination(const QString& profileId)const{if(profileId.isEmpty())return {};for(const auto& value:destinations_){const auto o=value.toObject();if(o.value("profileId").toString()==profileId)return o;}return {};}
QString PageComposer::chosenProfile()const{
 // The draft's own destination, always, even when it can no longer show pages or is gone: Share is then blocked
 // with why, and the page never goes to another bucket on its own. Without one, the capture default when its type
 // can show pages, even unchecked (Share then waits); only when the default never can, the first one that can.
 const auto own=draft_.value("profileId").toString();if(!own.isEmpty())return own;
 if(!destination(defaultProfile_).isEmpty())return defaultProfile_;
 for(const auto& value:destinations_){const auto o=value.toObject();if(o.value("pageUnavailable").toString().isEmpty())return o.value("profileId").toString();}
 return {};
}
QString PageComposer::destinationName(const QJsonObject& d)const{
 const auto label=d.value("label").toString();const auto kind=service(d.value("provider").toString());
 if(label.isEmpty())return kind;if(kind.isEmpty()||label==kind||label.endsWith("("+kind+")"))return label;return label+" ("+kind+")";
}
qint64 PageComposer::bundleBytes(const QString& title,const QJsonArray& draftRows){return localBundleBytes(title,draftRows,{});}
encrypt::PageManifest PageComposer::manifest(const QString& title,const QJsonArray& draftRows,const QJsonArray& resolved){
 // The manifest as the resident will build it: the uploaded name and the title as a page carries them (PageBundle.h).
 encrypt::PageManifest out;out.title=encrypt::pageTitle(title);
 for(int i=0;i<draftRows.size();++i){const auto r=draftRows.at(i).toObject();
  out.items.append({encrypt::pageItemName(resolved.at(i).toObject().value("uploadedName").toString(r.value("name").toString())),r.value("type").toString(),r.value("bytes").toInteger(),r.value("caption").toString()});}
 return out;
}
qint64 PageComposer::localBundleBytes(const QString& title,const QJsonArray& draftRows,const QJsonArray& resolved){
 const auto page=manifest(title,draftRows,resolved);QList<qint64> sizes;for(const auto& item:page.items)sizes.append(item.size);
 return encrypt::pageBundleBytes(encrypt::encodePageManifest(page).size(),sizes);
}
qint64 PageComposer::manifestBytes()const{return encrypt::encodePageManifest(manifest(draft_.value("title").toString(),draft_.value("rows").toArray(),rows_)).size();}
qint64 PageComposer::contentBytes()const{qint64 sum=0;for(const auto& v:draft_.value("rows").toArray())sum+=v.toObject().value("bytes").toInteger();return sum;}
QJsonArray PageComposer::countedRows(QJsonArray* resolved)const{
 // The rows the page would hold: a row with no copy left can't, so its size is not in the total.
 QJsonArray rows,kept;const auto all=draft_.value("rows").toArray();
 for(int i=0;i<all.size();++i)if(rows_.at(i).toObject().value("available").toBool(true)){rows.append(all.at(i));kept.append(rows_.at(i));}
 if(resolved)*resolved=kept;return rows;
}
qint64 PageComposer::totalBytes()const{QJsonArray resolved;const auto rows=countedRows(&resolved);return localBundleBytes(draft_.value("title").toString(),rows,resolved);}
void PageComposer::updateLines(){
 blocking_.clear();notes_.clear();
 const auto rows=draft_.value("rows").toArray();const auto chosen=chosenProfile();const auto dest=destination(chosen);const auto name=destinationName(dest);
 if(loaded_){
  if(chosen.isEmpty())blocking_<<Line{putgd::strings::ui::page_composer::no_destination(),"destinations",putgd::strings::ui::page_composer::open_destinations()};
  else if(dest.isEmpty()){
   // The draft's own destination can't take the page any more: said, and chosen again by the person, never switched.
   const auto gone=anyDestination(chosen);
   blocking_<<Line{gone.isEmpty()?putgd::strings::ui::page_composer::the_destination_album_was_going():putgd::strings::ui::page_composer::gone_cant_show_an_album(destinationName(gone))};
  }else{
   const auto check=dest.value("check").toObject();const auto state=check.value("state").toString();
   // Legacy: a destination check's stored reason (kept across runs, any build's English) ends as a sentence here.
   if(state=="failed"){auto why=check.value("reason").toString().trimmed();if(!why.isEmpty()&&!why.endsWith('.'))why+='.';blocking_<<Line{why.isEmpty()?putgd::strings::ui::page_composer::check_failed(name):putgd::strings::ui::page_composer::check_failed_with(name,why),"test",putgd::strings::ui::page_composer::open_destinations()};}
   else if(state!="passed"){Line line{putgd::strings::ui::page_composer::run_test(name),"test",putgd::strings::ui::page_composer::open_destinations()};line.setup=true;blocking_<<line;}
   const auto encrypt=dest.value("encrypt").toObject();
   if(encryptOn()){
    // A choice that can't be honoured disables Share with the toggle's reason; it is never quietly weakened.
    if(!canEncrypt())blocking_<<Line{encrypt.value("reason").toString(putgd::strings::ui::page_composer::destination_cant_encrypt_albums()),"test",putgd::strings::ui::page_composer::open_destinations()};
    else if(encrypt.value("mode").toString()=="passphrase"&&!encrypt.value("passphraseLoaded").toBool()){Line line{putgd::strings::ui::page_composer::the_encrypted_links_passphrase_isnt(),"passphrase",putgd::strings::ui::page_composer::open_destinations()};line.setup=true;blocking_<<line;}
   }
  }
  // Over the limit: how far over, then the one smallest item whose removal clears it, else the largest few that do.
  // Each suggestion is checked against the whole bundle without it (its manifest entry goes too), so it really fits.
  QJsonArray counted;const auto keep=countedRows(&counted);const auto title=draft_.value("title").toString();const qint64 total=localBundleBytes(title,keep,counted);
  const qint64 textOnly=dest.value("textOnlyLimitBytes").toInteger();const qint64 limit=textOnly>0?std::min(limitBytes,bundleWithin(title,textOnly,encryptOn())):limitBytes;
  const auto previousOver=overRows_;overRows_.clear();
  if(!keep.isEmpty()&&total>limit){
   QList<int> draftIndex;const auto all=draft_.value("rows").toArray();for(int i=0;i<all.size();++i)if(rows_.at(i).toObject().value("available").toBool(true))draftIndex<<i;
   const auto without=[&](const QSet<int>& out){QJsonArray r,c;for(int i=0;i<keep.size();++i)if(!out.contains(i)){r.append(keep.at(i));c.append(counted.at(i));}return localBundleBytes(title,r,c);};
   QList<int> order;int recordings=0;for(int i=0;i<keep.size();++i){order<<i;if(keep.at(i).toObject().value("type").toString().startsWith("video/")||counted.at(i).toObject().value("isVideo").toBool())++recordings;}
   std::stable_sort(order.begin(),order.end(),[&](int a,int b){return keep.at(a).toObject().value("bytes").toInteger()<keep.at(b).toObject().value("bytes").toInteger();});
   const auto nameOf=[&](int i){return counted.at(i).toObject().value("uploadedName").toString(keep.at(i).toObject().value("name").toString());};
   // A size never breaks across lines ("12 MB" stays whole).
   const auto whole=[](qint64 bytes){return sizeText(bytes).replace(QLatin1Char(' '),QChar(0x00A0));};
   const auto withSize=[&](int i){return putgd::strings::ui::page_composer::named_size(nameOf(i),whole(keep.at(i).toObject().value("bytes").toInteger()));};
   // An item over the limit by itself can never go on a page: it is named, never suggested for a removal that would
   // empty the page. Removing it is offered only when other items stay.
   QList<int> alone;for(int i:order){QSet<int> others;for(int j=0;j<keep.size();++j)if(j!=i)others.insert(j);if(without(others)>limit)alone<<i;}
   if(!alone.isEmpty()){
    std::sort(alone.begin(),alone.end());QStringList sized,list;for(int i:alone){sized<<withSize(i);list<<nameOf(i);}
    const auto limitName=limit==limitBytes?putgd::strings::ui::page_composer::the_64_mb_album_limit():putgd::strings::ui::page_composer::uploaders_limit_album_limit(whole(limit));
    Line line{alone.size()==1?putgd::strings::ui::page_composer::over_limit_alone_one(sized.first(),limitName):putgd::strings::ui::page_composer::over_limit_alone_many(names(sized),limitName)};
    // Remove is offered only when the items left after it fit; otherwise the line names them and waits.
    if(alone.size()<keep.size()&&without(QSet<int>(alone.begin(),alone.end()))<=limit){line.action="removeOver";line.actionLabel=alone.size()==1?putgd::strings::ui::page_composer::remove_named(middle(list.first(),24)):alone.size()==2?putgd::strings::ui::page_composer::remove_both():putgd::strings::ui::page_composer::remove_those_size(alone.size());line.actionName=putgd::strings::ui::page_composer::remove_named(names(list));
     for(int i:alone)overRows_<<draftIndex.at(i);}
    blocking_<<line;
   }else{
   // The smallest item that clears the limit, preferring one without a caption (less typed work lost).
   const auto uncaptioned=[&](int i){return keep.at(i).toObject().value("caption").toString().trimmed().isEmpty();};
   QSet<int> out;for(int i:order)if(uncaptioned(i)&&without({i})<=limit){out={i};break;}
   if(out.isEmpty())for(int i:order)if(without({i})<=limit){out={i};break;}
   if(out.isEmpty())for(auto it=order.crbegin();it!=order.crend()&&(out.isEmpty()||without(out)>limit);++it)out.insert(*it);
   QList<int> chosen(out.begin(),out.end());std::sort(chosen.begin(),chosen.end());QStringList list;
   for(int i:chosen){list<<counted.at(i).toObject().value("uploadedName").toString(keep.at(i).toObject().value("name").toString());overRows_<<draftIndex.at(i);}
   // No overage figure (a rounded one can make an item look like it clears it when it doesn't): what the page holds,
   // the limit, and the verified item with its own size. The button names it short, with the full name as its tooltip
   // and accessible name.
   const auto limitText=limit==limitBytes?putgd::strings::ui::page_composer::albums_hold_up_to_64():putgd::strings::ui::page_composer::uploader_takes_albums_up_to(sizeText(limit));
   // A recording on the page can always go on its own instead.
   QStringList sized;for(int i:chosen)sized<<withSize(i);
   Line line{recordings==0?putgd::strings::ui::page_composer::over_limit(whole(total),limitText,names(sized)):recordings==1?putgd::strings::ui::page_composer::over_limit_recording(whole(total),limitText,names(sized)):putgd::strings::ui::page_composer::over_limit_recordings(whole(total),limitText,names(sized)),"removeOver",
    list.size()==1?putgd::strings::ui::page_composer::remove_named(middle(list.first(),24)):list.size()==2?putgd::strings::ui::page_composer::remove_both():putgd::strings::ui::page_composer::remove_those_size(list.size())};
   line.actionName=putgd::strings::ui::page_composer::remove_named(list.size()==1?list.first():names(list));
   blocking_<<line;
   }
  }
  Q_UNUSED(previousOver);
  // The suggested rows' sizes read in the danger colour while the line shows; the accent wash stays for rows just added.
  for(int i=0;i<rowWidgets_.size();++i)rowWidgets_[i]->setSuggested(overRows_.contains(i));
  int missing=0;for(const auto& v:rows_)if(!v.toObject().value("available").toBool(true))++missing;
  if(missing>0)blocking_<<Line{putgd::strings::ui::page_composer::missing_no_copy(missing),"removeUnavailable",missing==1?putgd::strings::ui::page_composer::remove_it():putgd::strings::ui::page_composer::remove_those()};
  if(!rows.isEmpty()&&manifestBytes()>manifestLimit)blocking_<<Line{putgd::strings::ui::page_composer::too_long()};
  // Notes: sharing facts first, one per fact, only while true. What the link opens to comes first, while there is
  // something to open; then where the page goes when it isn't the default, and what can't be undone there, in body text.
  // Two treatments only: muted facts, and warnings with the alert glyph (where the page goes instead, what can't be
  // undone there, private items on a plain page).
  const auto fact=[](const QString& text,bool warning){Line line{text,{},{},false,false};line.warning=warning;return line;};
  // Items that were private where they were uploaded come first, named, as a warning: this page would show them to
  // anyone with the link. It says the page isn't encrypted, so the generic access line is left out.
  bool privateItems=false;
  if(!encryptOn()){
   QStringList encrypted,proton;
   for(int i=0;i<rows_.size()&&i<rows.size();++i){const auto o=rows_.at(i).toObject();const auto n=o.value("uploadedName").toString(rows.at(i).toObject().value("name").toString());
    if(o.value("protonSource").toBool())proton<<n;else if(o.value("encryptedSource").toBool())encrypted<<n;}
   QStringList parts;if(!encrypted.isEmpty())parts<<putgd::strings::ui::page_composer::uploaded_encrypted(encrypted.size(),names(encrypted));if(!proton.isEmpty())parts<<putgd::strings::ui::page_composer::uploaded_proton(proton.size(),names(proton));
   if(!parts.isEmpty()){notes_<<fact(putgd::strings::ui::page_composer::not_encrypted_private(parts.join(' ')),true);privateItems=true;}
  }
  if(!chosen.isEmpty()&&!rows.isEmpty()&&!privateItems){
   const bool passphrase=dest.value("encrypt").toObject().value("mode").toString()=="passphrase";
   notes_<<fact(!encryptOn()?putgd::strings::ui::page_composer::anyone_with_the_link_can():passphrase?putgd::strings::ui::page_composer::encrypted_it_also_needs_the():putgd::strings::ui::page_composer::encrypted_only_someone_with_the(),false);
  }
  const auto fallback=[&]{for(const auto& v:destinations_){const auto o=v.toObject();if(o.value("profileId").toString()==defaultProfile_)return o;}return QJsonObject{};}();
  if(draft_.value("profileId").toString().isEmpty()&&!fallback.isEmpty()&&!fallback.value("pageUnavailable").toString().isEmpty()&&!chosen.isEmpty())
   notes_<<fact(putgd::strings::ui::page_composer::goes_to_instead(destinationName(fallback),name),true);
  if(dest.value("provider").toString()=="custom-http"&&!dest.value("deletionUrl").toBool())notes_<<fact(putgd::strings::ui::page_composer::no_deletion_url(),true);
  if(draft_.value("editKind").toString()=="editAsNew")notes_<<Line{putgd::strings::ui::page_composer::sharing_makes_a_link_the(),{},{},false,false};
 }
 // Images from this computer take a moment to copy: said once an add has taken longer than 400 ms.
 if(adding_>0&&addingShown_)notes_<<Line{putgd::strings::ui::page_composer::adding_n_images(addingCount_),{},{},false,false};
 // Replace the earlier N names the earlier rows still in the draft; none left, no action.
 for(auto line:std::as_const(addLines_)){if(line.action=="replaceEarlier"){const auto n=earlierRows().size();if(n)line.actionLabel=putgd::strings::ui::page_composer::replace_the_earlier_n(n);else{line.action.clear();line.actionLabel.clear();}}notes_<<line;}
 // A draft the resident didn't take blocks Share: sharing now would share its older copy, not what this window shows.
 if(!saveError_.isEmpty())blocking_<<Line{putgd::strings::ui::page_composer::couldnt_save_the_album_save(saveError_),"retrySave",putgd::strings::ui::page_composer::again()};
 if(readRetrying_&&!loaded_)notes_<<Line{putgd::strings::ui::page_composer::couldnt_read_the_album_retrying(),{},{},false,false};
 if(!lostCaptions_.isEmpty())blocking_<<Line{lostCaptions_.size()==1?putgd::strings::ui::page_composer::caption_lost_one(lostCaptions_.first()):putgd::strings::ui::page_composer::captions_lost_many(names(lostCaptions_)),{},{},true,false};
 if(!status_.isEmpty()){if(statusError_)blocking_<<Line{status_,{},{},true,false};else notes_<<Line{status_,{},{},false,false};}
 // Rebuild the two areas, only when what they say changed: a background save or re-read that changes nothing leaves
 // the widgets (and focus on a reason's button) as they are.
 const auto signature=[](const QList<Line>& list){QStringList out;for(const auto& l:list)out<<QStringList{l.text,l.action,l.actionLabel,l.actionName,QString::number(l.error),QString::number(l.blocks),QString::number(l.warning),QString::number(l.body)}.join(QChar(0x1f));return out.join(QChar(0x1e));};
 if(const auto shown=signature(blocking_)+QChar(0x1d)+signature(notes_);shown==linesShown_){fitNotes();return;}else linesShown_=shown;
 while(auto* item=blockingLayout_->takeAt(0)){if(auto* w=item->widget()){for(auto* b:w->findChildren<QPushButton*>())b->setProperty("deleting",true);w->deleteLater();}delete item;}
 // One Open Destinations for every reason about the destination. A single reason carries it on its own line; with
 // two or more, a later reason shows only its text and the one button sits once below the group it serves.
 bool destinationsOffered=false;int lastDestination=-1,aboutCount=0;Line opener;
 const auto aboutDestination=[](const QString& action){return action=="test"||action=="passphrase"||action=="destinations";};
 QSet<QString> aboutActions;
 for(int i=0;i<blocking_.size();++i){auto& line=blocking_[i];if(aboutDestination(line.action)){++aboutCount;aboutActions.insert(line.action);lastDestination=i;if(destinationsOffered){line.action.clear();line.actionLabel.clear();}else{destinationsOffered=true;opener=line;}}}
 if(aboutCount<2)lastDestination=-1;
 for(int i=0;i<blocking_.size();++i){
  auto line=blocking_.at(i);if(aboutCount>1&&aboutDestination(line.action)){line.action.clear();line.actionLabel.clear();}
  auto* widget=new page::BlockingLine(line,blockingBox_);blockingLayout_->addWidget(widget);if(auto* button=widget->button())connect(button,&QPushButton::clicked,this,[this,action=line.action]{lineAction(action);});
  if(i==lastDestination&&!opener.actionLabel.isEmpty()){
   auto* row=new QWidget(blockingBox_);row->setObjectName("pageDestinationsAction");auto* h=new QHBoxLayout(row);h->setContentsMargins(Ui::scaled(16)+space(Space::s),0,0,0);
   // Shared by several reasons, it says what it opens Destinations for first.
   // With both a test and the passphrase to see to, it is plain Open Destinations (opening on the test first).
   const auto label=aboutActions.size()>1?putgd::strings::ui::page_composer::open_destinations():opener.action=="test"?putgd::strings::ui::page_composer::open_destinations_to_test():opener.action=="passphrase"?putgd::strings::ui::page_composer::open_destinations_to_unlock():opener.actionLabel;
   auto* button=new QPushButton(label,row);button->setObjectName("pageBlockingAction");button->setProperty("pageAction",opener.action);button->setAutoDefault(false);h->addWidget(button);h->addStretch(1);
   connect(button,&QPushButton::clicked,this,[this,action=opener.action]{lineAction(action);});blockingLayout_->addWidget(row);
  }
 }
 blockingBox_->setVisible(!blocking_.isEmpty());
 while(auto* item=notesLayout_->takeAt(0)){if(auto* w=item->widget()){for(auto* b:w->findChildren<QPushButton*>())b->setProperty("deleting",true);w->deleteLater();}delete item;}
 for(const auto& line:std::as_const(notes_)){
  // A warning note carries its glyph; an action reads as one with its note (Replace the earlier 4).
  if(line.warning){auto* row=new page::BlockingLine(line,notesBox_);row->setObjectName("pageNoteWarning");notesLayout_->addWidget(row);continue;}
  auto* row=new page::NoteLine(line,notesBox_);if(auto* button=row->button())connect(button,&QPushButton::clicked,this,[this,action=line.action]{lineAction(action);});
  notesLayout_->addWidget(row);
 }
 // Spare height goes under the last note, never between two of them.
 notesLayout_->addStretch(1);
 notesScroll_->setVisible(!notes_.isEmpty());fitNotes();rebuildTabOrder();
 QTimer::singleShot(0,this,[this]{fitNotes();ensureFits();});
}
void PageComposer::ensureFits(){
 // The reasons above the band, the band and the notes under it are always whole: the item list gives way
 // first (it scrolls), and the window grows when even that isn't enough. A cut-off warning is one nobody sees.
 const int w=width();if(w<=0)return;
 const auto heightOf=[w](QWidget* widget){if(!widget||widget->isHidden())return 0;return widget->hasHeightForWidth()?widget->heightForWidth(w):widget->sizeHint().height();};
 const int need=heightOf(header_)+top_->totalHeightForWidth(w)+stack_->minimumHeight()+heightOf(blockingBox_)+heightOf(band_->parentWidget());
 // A size the window gave itself stays its own when it grows here, the minimum included (setting it can resize the
 // window); the person's stays theirs. Whose it is is read before either changes it (Sol S1).
 const bool own=!personSized();
 if(minimumHeight()!=need)setMinimumHeight(need);
 if(height()<need)resize(width(),need);
 // Maximized or full screen is a state, not a size: restored, the window has its own size again (Sol S6).
 if(own&&fitted_.isValid()&&!isMaximized()&&!isFullScreen())fitted_=size();
 // #2288: while its size is still its own, a line that arrives after it was sized (an add's notes) makes the window
 // taller rather than the list scroll, up to its share of the screen. It never shrinks here.
 if(isVisible()&&fitted_.isValid()&&!personSized()&&!isMaximized()&&!isFullScreen())
  if(const int wanted=openingSize(screenRoom()).height();wanted>height()){resize(width(),wanted);fitted_=size();}
}
void PageComposer::fitNotes(){
 if(notes_.isEmpty())return;notesBox_->layout()->activate();const int width=std::max(1,notesScroll_->viewport()->width());
 const int content=notesBox_->hasHeightForWidth()?notesBox_->heightForWidth(width):notesBox_->sizeHint().height();
 // At least Ui::scaled(120) high before it scrolls.
 notesScroll_->setFixedHeight(std::min(content,std::max(Ui::scaled(120),height()/4)));
}
void PageComposer::lineAction(const QString& action){
 const auto chosen=chosenProfile();
 if(action=="destinations")emit destinationsRequested({},{});else if(action=="test")emit destinationsRequested(chosen,"test");else if(action=="passphrase")emit destinationsRequested(chosen,"passphrase");
 else if(action=="removeUnavailable")removeUnavailable(true);else if(action=="retrySave")save();else if(action=="removeOver")removeRows(overRows_,true);else if(action=="replaceEarlier")replaceEarlier(true);
}
QString PageComposer::emptyHint()const{
 // An unfinished album that already has a title is added to from History with Add to unfinished album.
 return typed()?putgd::strings::ui::page_composer::empty_typed():putgd::strings::ui::page_composer::empty_new();
}
void PageComposer::updateUnfinished(){
 // While the album isn't shared (it has items or typed text), one quiet line says so; from Edit as new album it names
 // the album it came from. Add images… sits beside it once the album has items.
 const auto rows=draft_.value("rows").toArray();const bool unfinished=!rows.isEmpty()||typed();
 auto text=putgd::strings::ui::page_composer::unfinished_album_not_shared_yet();
 if(const auto from=draft_.value("fromTitle").toString().trimmed();draft_.value("editKind").toString()=="editAsNew"&&!from.isEmpty())text=putgd::strings::ui::page_composer::title_from(text,from);
 unfinished_->setText(text);unfinished_->setVisible(unfinished);addImages_->setVisible(!rows.isEmpty());addImages_->setEnabled(!locked());
 if(auto* add=empty_->findChild<QPushButton*>("pageEmptyAddImages"))add->setEnabled(!locked());
}
QString PageComposer::shareBlocker()const{
 if(!loaded_||refreshing_)return putgd::strings::ui::page_composer::loading_the_album();
 if(draft_.value("rows").toArray().isEmpty())return emptyHint();
 for(const auto& line:blocking_)if(line.blocks)return line.text;
 if(sharing_)return putgd::strings::ui::page_composer::sharing();
 if(discarding_)return putgd::strings::ui::page_composer::discarding();
 // Sol U1: an add of images still copying would land after the Share (or a Discard) and bring the album back.
 if(adding_>0)return putgd::strings::ui::page_composer::adding_images();
 return {};
}
void PageComposer::updateBand(){
 const auto rows=draft_.value("rows").toArray();
 // The empty list's hint follows the draft: a typed title makes it a draft that History adds to.
 if(auto* hint=empty_->findChild<QLabel*>("pageEmptyText"))hint->setText(emptyHint());
 updateUnfinished();
 discard_->setText(typed()?putgd::strings::ui::page_composer::discard_album_2():putgd::strings::ui::page_composer::discard_album());discard_->setEnabled(loaded_&&!locked()&&adding_==0&&(!rows.isEmpty()||!draft_.value("title").toString().isEmpty()));
 to_->setEnabled(!locked());encrypt_->setEnabled(!locked());
 discard_->setToolTip(typed()?putgd::strings::ui::page_composer::discard_album_asks_first_because():putgd::strings::ui::page_composer::discard_album_3());
 // To: every destination whose type can show pages; the list names one whose check hasn't passed.
 // Rebuilt only when the choices change, and never under an open list: a background save keeps the popup and
 // the selection as they are.
 QList<std::array<QString,3>> choices;
 {if(const auto own=chosenProfile();!own.isEmpty()&&destination(own).isEmpty()){const auto gone=anyDestination(own);const auto n=gone.isEmpty()?putgd::strings::ui::page_composer::removed_destination():destinationName(gone);choices.append({own,n,putgd::strings::ui::page_composer::choice::cant_show(n)});}
  for(const auto& v:destinations_){const auto o=v.toObject();if(!o.value("pageUnavailable").toString().isEmpty())continue;const auto n=destinationName(o);const auto state=o.value("check").toObject().value("state").toString();
   choices.append({o.value("profileId").toString(),n,state=="passed"?n:state=="failed"?putgd::strings::ui::page_composer::choice::check_failed(n):putgd::strings::ui::page_composer::choice::not_checked(n)});}}
 QString toKey;for(const auto& c:choices)toKey+=c[0]+QChar(0x1f)+c[1]+QChar(0x1f)+c[2]+QChar(0x1e);
 // A change while the list is open waits for it to close (closed runs updateBand again).
 if(!to_->view()->isVisible()){const QSignalBlocker block(to_);
  if(toKey!=toShown_){toShown_=toKey;to_->clear();for(const auto& c:choices){to_->addItem(c[1],c[0]);const int i=to_->count()-1;to_->setItemData(i,c[1],page::DestinationBox::NameRole);to_->setItemData(i,c[2],page::DestinationBox::ListRole);to_->setItemData(i,c[2],Qt::ToolTipRole);}}
  if(const int at=to_->findData(chosenProfile());at!=to_->currentIndex())to_->setCurrentIndex(at);}
 // Nothing to share yet: no To or Encrypt either.
 const bool anyDestination=to_->count()>0&&!rows.isEmpty();to_->setVisible(anyDestination);toLabel_->setVisible(anyDestination);
 const auto dest=destination(chosenProfile());const auto encrypt=dest.value("encrypt").toObject();
 encrypt_->setVisible(!dest.isEmpty()&&!rows.isEmpty());encrypt_->setText(encrypt.value("mode").toString()=="passphrase"?putgd::strings::ui::page_composer::encrypt_passphrase():putgd::strings::ui::page_composer::encrypt());
 {const QSignalBlocker block(encrypt_);encrypt_->setChecked(encryptOn());}
 // On reads at a glance: the padlock closed in the accent; off is the open padlock, flat.
 encrypt_->setIcon(encryptOn()?Ui::icon("lock",Theme::current().accent):Ui::icon("lock-open"));
 // Off is a secondary button (a subtle border), so it reads as something to select; on keeps its accent tint.
 if(const auto role=QString::fromLatin1(encryptOn()?"quiet":"secondary");encrypt_->property("visualRole").toString()!=role)Ui::role(encrypt_,role.toLatin1().constData());
 const auto reason=encrypt.value("reason").toString();
 encrypt_->setToolTip(!canEncrypt()?reason:encrypt.value("mode").toString()=="passphrase"?putgd::strings::ui::page_composer::encrypt_passphrase_tooltip():putgd::strings::ui::page_composer::encrypt_album_only_someone_with());
 {const auto state=encryptOn()?putgd::strings::ui::page_composer::on():putgd::strings::ui::page_composer::off();encrypt_->setAccessibleDescription(canEncrypt()||reason.isEmpty()?state:putgd::strings::ui::page_composer::encrypt_state_reason(state,reason));}
 const qint64 total=totalBytes();int counted=0;for(const auto& v:rows_)if(v.toObject().value("available").toBool(true))++counted;
 // What the page will hold: "1 item · 178 KB". A row that can't go on it has its own blocking reason.
 total_->setText(counted==0?QString():putgd::strings::ui::page_composer::total_line(counted,sizeText(total)));total_->setToolTip(rows.isEmpty()?QString():putgd::strings::ui::page_composer::upload_size(sizeText(uploadBytes(draft_.value("title").toString(),total,encryptOn()))));
 const auto blocker=shareBlocker();share_->setEnabled(blocker.isEmpty());share_->setToolTip(blocker.isEmpty()?putgd::strings::ui::page_composer::share_album_ctrl_enter():blocker);share_->setAccessibleDescription(blocker);
 placeBand();
}
int PageComposer::bandOneRow()const{
 const int gap=space(Space::s);const auto w=[](QWidget* x){return x->isVisible()||!x->isHidden()?std::max(x->sizeHint().width(),x->minimumWidth()):0;};
 return w(discard_)+w(toLabel_)+to_->minimumSizeHint().width()+w(encrypt_)+w(total_)+w(share_)+6*gap+space(Space::l);
}
void PageComposer::placeBand(){
 // One row when it fits with To at about ten characters; else To and Encrypt, then Discard, the total and Share.
 const int one=bandOneRow();
 // To never grows past its longest name; it shrinks first.
 to_->setMaximumWidth(to_->sizeHint().width());to_->updateGeometry();
 // Never before it is laid out: a band not yet given its width would wrap, and the window's minimum height with it.
 const bool wrap=band_->isVisible()&&band_->width()>0&&band_->width()<one;
 if(wrap==bandWrapped_&&firstRow_->count()>0)return;bandWrapped_=wrap;
 for(auto* row:{firstRow_,secondRow_})while(auto* item=row->takeAt(0)){if(!item->widget())delete item;else delete item;}
 if(!wrap){firstRow_->addWidget(discard_);firstRow_->addSpacing(space(Space::xl));firstRow_->addWidget(toLabel_);firstRow_->addWidget(to_);firstRow_->addWidget(encrypt_);firstRow_->addStretch(1);firstRow_->addWidget(total_);firstRow_->addWidget(share_);}
 else{firstRow_->addWidget(toLabel_);firstRow_->addWidget(to_,1);firstRow_->addWidget(encrypt_);firstRow_->addStretch(0);secondRow_->addWidget(discard_);secondRow_->addStretch(1);secondRow_->addWidget(total_);secondRow_->addWidget(share_);}
 rebuildTabOrder();
}
void PageComposer::resizeEvent(QResizeEvent* e){QWidget::resizeEvent(e);QTimer::singleShot(0,this,[this]{placeBand();fitNotes();ensureFits();});}
void PageComposer::showEvent(QShowEvent* e){
 // #2288: sized to the draft it shows before it maps, so the desktop places it at that size. A draft not read yet is
 // sized when its first read arrives. Restored from minimized (a spontaneous show) it keeps its size.
 if(!e->spontaneous()){if(loaded_)fitToContent(true);fitOnRead_=!loaded_;}
 QWidget::showEvent(e);
 // Opened or shown again: read the draft fresh. What it showed before it closed may be out of date (an item
 // forgotten, its copy cleaned up, another writer's change).
 load();QTimer::singleShot(0,this,[this]{placeBand();fitNotes();ensureFits();});}
QSize PageComposer::screenRoom()const{
 if(room_.isValid())return room_;
 const auto* display=screen()?screen():QGuiApplication::primaryScreen();return display?display->availableGeometry().size():QSize(1920,1040);
}
QSize PageComposer::openingSize(const QSize& room){
 // The notes as they read now: an add's notes may have arrived since they were last measured.
 ensurePolished();fitNotes();list_->layout()->activate();layout()->activate();
 // Width: the widest row (its name whole) and the band in one row, To at its longest name; at least the minimum, at
 // most widthShare of the room.
 int rows=0;for(auto* row:std::as_const(rowWidgets_))rows=std::max(rows,row->sizeHint().width());
 const auto shown=[](QWidget* w){return w->isHidden()?0:w->sizeHint().width();};
 const int gap=space(Space::s);
 const int band=shown(discard_)+space(Space::xl)+shown(toLabel_)+(to_->isHidden()?0:to_->sizeHint().width())+shown(encrypt_)+shown(total_)+shown(share_)+6*gap+space(Space::l);
 const int content=std::max(rows+2*space(Space::xs)+style()->pixelMetric(QStyle::PM_ScrollBarExtent,nullptr,scroll_),band+2*space(Space::l));
 const int widest=std::max(minimumWidth(),int(room.width()*widthShare));
 const int width=std::clamp(content,std::min(minimumWidth(),widest),widest);
 // Height: everything but the list at that width, then the rows (or the empty state) whole; at most heightShare of the
 // room, where the list scrolls; never under the minimum the reasons and the band need.
 const auto heightOf=[width](QLayoutItem* item){if(!item||item->isEmpty())return 0;return item->hasHeightForWidth()?item->heightForWidth(width):item->sizeHint().height();};
 // The band at that width, not as it is laid out now: it may be wrapped at the window's current width.
 auto* surface=band_->parentWidget();int line=0;for(auto* w:{static_cast<QWidget*>(discard_),static_cast<QWidget*>(toLabel_),static_cast<QWidget*>(to_),static_cast<QWidget*>(encrypt_),static_cast<QWidget*>(total_),static_cast<QWidget*>(share_)})if(!w->isHidden())line=std::max(line,w->sizeHint().height());
 const bool wrap=width-2*space(Space::l)<bandOneRow();
 const auto margins=surface->layout()->contentsMargins();
 const int bandHeight=margins.top()+margins.bottom()+(wrap?2*line+space(Space::s):line)+(notesScroll_->isHidden()?0:space(Space::s)+notesScroll_->height());
 int other=bandHeight;for(int i=0;i<layout()->count();++i)if(auto* item=layout()->itemAt(i);item->widget()!=stack_&&item->widget()!=surface)other+=heightOf(item);
 const int items=stack_->currentWidget()==empty_?empty_->sizeHint().height():rowsLayout_->sizeHint().height();
 const int tallest=std::max(minimumHeight(),int(room.height()*heightShare));
 return {width,std::clamp(other+std::max(items,stack_->minimumHeight()),std::min(minimumHeight(),tallest),tallest)};
}
bool PageComposer::personSized()const{
 // A compositor may round a size it was asked for by a pixel or two; anything more is the person's resize. Maximized
 // or full screen is a state, not a size.
 if(sizeChosen_)return true;if(!fitted_.isValid()||isMaximized()||isFullScreen())return false;
 return std::abs(width()-fitted_.width())>2||std::abs(height()-fitted_.height())>2;
}
void PageComposer::fitToContent(bool shrink){
 if(personSized()){sizeChosen_=true;return;}if(isMaximized()||isFullScreen())return;
 // While open it only grows, and only for added rows: typing a caption or removing a row never moves the band.
 if(!shrink&&fittedRows_>=0&&rowWidgets_.size()<=fittedRows_)return;
 auto wanted=openingSize(screenRoom());if(!shrink)wanted=wanted.expandedTo(size());
 fittedRows_=int(rowWidgets_.size());
 if(wanted!=size())resize(wanted);fitted_=wanted;
 // Lines that wrap are measured again once laid out at that width, and an opening size is corrected once to them.
 if(shrink&&isVisible())QTimer::singleShot(0,this,[this]{
  if(personSized()||isMaximized()||isFullScreen())return;
  if(const auto exact=openingSize(screenRoom());exact.height()<height()){resize(width(),exact.height());fitted_=size();}});
 // On X11 a window that grew past the bottom of the screen moves up into it (Wayland places windows itself).
 if(isVisible()&&QGuiApplication::platformName()==QLatin1String("xcb"))if(const auto* display=screen()){
  const auto area=display->availableGeometry();const auto frame=frameGeometry();
  if(frame.bottom()>area.bottom())move(x(),std::max(area.top(),y()-(frame.bottom()-area.bottom())));}
}
void PageComposer::changeEvent(QEvent* e){if(e->type()==QEvent::ActivationChange&&!isActiveWindow()&&saveDelay_->isActive()){saveDelay_->stop();save();}if(e->type()==QEvent::PaletteChange&&share_)updateBand();QWidget::changeEvent(e);}
void PageComposer::hideEvent(QHideEvent* e){if(saveDelay_->isActive()){saveDelay_->stop();save();}focusOnOpen_=true;
 // A size the person gave it stays for the next time it opens.
 if(personSized())sizeChosen_=true;QWidget::hideEvent(e);}
namespace {
// The local files a drag carries (a file manager's selection); empty when it carries none.
QStringList droppedFiles(const QMimeData* mime){
 QStringList out;if(!mime||mime->hasFormat(rowMime)||!mime->hasUrls())return out;
 for(const auto& url:mime->urls())if(url.isLocalFile()&&!url.toLocalFile().isEmpty())out<<url.toLocalFile();
 return out;
}
}
void PageComposer::dragEnterEvent(QDragEnterEvent* e){if(!locked()&&e->possibleActions().testFlag(Qt::CopyAction)&&!droppedFiles(e->mimeData()).isEmpty()){e->setDropAction(Qt::CopyAction);e->accept();}else e->ignore();}
void PageComposer::dragMoveEvent(QDragMoveEvent* e){if(!locked()&&e->possibleActions().testFlag(Qt::CopyAction)&&!droppedFiles(e->mimeData()).isEmpty()){e->setDropAction(Qt::CopyAction);e->accept();}else e->ignore();}
void PageComposer::dropEvent(QDropEvent* e){
 const auto files=droppedFiles(e->mimeData());if(locked()||files.isEmpty()||!e->possibleActions().testFlag(Qt::CopyAction)){e->ignore();return;}
 e->setDropAction(Qt::CopyAction);e->accept();emit imagesDropped(files);
}
void PageComposer::addImages(const QStringList& paths,std::function<void(Error,QJsonObject)> reply){
 // While Share or Discard is outstanding nothing goes in.
 if(locked()){const Error busy{"control_unavailable",sharing_?putgd::strings::ui::page_composer::the_album_is_being_shared():putgd::strings::ui::page_composer::the_album_is_being_discarded(),{}};setStatus(busy.message);if(reply)reply(busy,state());return;}
 if(paths.isEmpty()){if(reply)reply({"invalid_request",putgd::strings::ui::page_composer::choose_at_least_one_image(),{}},state());return;}
 // A window that doesn't follow the resident (the UI catalog) only shows the add under way.
 if(!live_){adding_=1;addingCount_=int(paths.size());addingShown_=true;updateLines();updateBand();if(reply)reply({},state());return;}
 // "Adding N images…" once the copies take longer than 400 ms; then the add's own lines, as History's adds have.
 ++adding_;addingCount_=int(paths.size());if(!addingDelay_->isActive()&&!addingShown_)addingDelay_->start();
 const auto finish=[this]{if(--adding_<=0){adding_=0;addingShown_=false;addingDelay_->stop();}updateBand();};
 QJsonArray list;for(const auto& path:paths)list.append(path);
 flush([this,list,reply,finish](Error flushed){
  if(flushed){finish();updateLines();updateBand();if(reply)reply(flushed,state());return;}
  session_.request("page.addToDraft",{{"paths",list}},this,[this,reply,finish,answered=std::make_shared<bool>(false)](Error error,QJsonObject a){
   if(std::exchange(*answered,true)){if(!error)adopt(a);return;}
   finish();
   // A draft changed meanwhile: the conflict carries the current one, which the window shows before it says why (as
   // History's add does).
   if(error){if(error.code=="page_draft_conflict"&&error.details.value("current").toObject().contains("draft"))adopt(error.details.value("current").toObject());setStatus(error.message,true);if(reply)reply(error,state());return;}
   showAdded(a);
   auto out=state();for(const auto* key:{"added","leftOut","overLimit"})if(a.contains(key))out[key]=a.value(key);if(reply)reply({},out);
  });
 });
 updateLines();updateBand();
}
void PageComposer::keyPressEvent(QKeyEvent* e){
 // Esc closes the window and keeps the draft, as the close button does.
 if(e->key()==Qt::Key_Escape&&e->modifiers()==Qt::NoModifier){close();return;}
 QWidget::keyPressEvent(e);
}
bool PageComposer::eventFilter(QObject* watched,QEvent* event){
 // Typed text reaches the resident as soon as focus leaves the field, so History or an agent changing the draft
 // meanwhile doesn't race a caption still waiting for its save.
 if(event->type()==QEvent::FocusOut&&saveDelay_->isActive()){saveDelay_->stop();save();}
 // Files dropped on a caption or the title are images to add, never text: a text field would otherwise paste each
 // file's local path, which would then be shared with the album (Sol R6-1). Text dragged between fields stays text.
 if(event->type()==QEvent::DragEnter||event->type()==QEvent::DragMove||event->type()==QEvent::Drop){
  const auto* mime=static_cast<QDropEvent*>(event)->mimeData();
  if(!droppedFiles(mime).isEmpty()){
   if(event->type()==QEvent::DragEnter)dragEnterEvent(static_cast<QDragEnterEvent*>(event));
   else if(event->type()==QEvent::DragMove)dragMoveEvent(static_cast<QDragMoveEvent*>(event));
   else dropEvent(static_cast<QDropEvent*>(event));
   return true;
  }
 }
 RowWidget* row=nullptr;for(auto* w=qobject_cast<QWidget*>(watched);w&&!row;w=w->parentWidget())row=dynamic_cast<RowWidget*>(w);
 if(!row)return QWidget::eventFilter(watched,event);
 if(event->type()==QEvent::KeyPress){
  // Alt+Up and Alt+Down move the focused row, also from inside its caption; focus stays on the moved row.
  auto* key=static_cast<QKeyEvent*>(event);
  if(key->modifiers()==Qt::AltModifier&&(key->key()==Qt::Key_Up||key->key()==Qt::Key_Down)){const int at=row->index();moveRow(at,at+(key->key()==Qt::Key_Up?-1:1));return true;}
 }
 if(event->type()==QEvent::Wheel&&(watched==row->caption()||watched==row->caption()->viewport())){
  // wheel-input: the wheel over a caption scrolls the list, unless the caption is focused and has more to scroll
  // that way; then the caption scrolls its own text.
  auto* wheel=static_cast<QWheelEvent*>(event);auto* bar=row->caption()->verticalScrollBar();
  // A touchpad reports pixels; a wheel reports angles.
  const int dy=!wheel->pixelDelta().isNull()?wheel->pixelDelta().y():wheel->angleDelta().y();
  const bool own=row->caption()->hasFocus()&&bar->maximum()>0&&((dy>0&&bar->value()>bar->minimum())||(dy<0&&bar->value()<bar->maximum()));
  if(own)return false;
  QWheelEvent copy(wheel->position(),wheel->globalPosition(),wheel->pixelDelta(),wheel->angleDelta(),wheel->buttons(),wheel->modifiers(),wheel->phase(),wheel->inverted());
  QApplication::sendEvent(scroll_->verticalScrollBar(),&copy);return true;
 }
 return QWidget::eventFilter(watched,event);
}
void PageComposer::edited(bool immediate){
 clearAddStatus();updateLines();updateBand();
 if(immediate){saveDelay_->stop();save();}else saveDelay_->start();
}
void PageComposer::save(){
 // Text the person asked to discard is never sent while the discard is outstanding (it is saved if the discard fails).
 if(!loaded_||discarding_)return;
 if(saving_){dirty_=true;return;}
 dirty_=false;
 // Nothing the resident doesn't have: nothing to send. Work waiting for edits that went away meanwhile (their row was
 // removed by another writer) is answered now; nothing else would answer it.
 if(!pendingEdits()){if(!saveError_.isEmpty()){saveError_.clear();updateLines();updateBand();}
  if(!saveDelay_->isActive()){auto waiting=std::exchange(afterSave_,{});for(auto& callback:waiting)callback({});}return;}
 saving_=true;const auto count=++saveCount_;inFlightSave_=count;sent_=edits_;sentRevision_=revision_;
 QJsonObject params{{"action","set"},{"draft",draft_},{"revision",double(revision_)}};
 session_.request("page.draft",params,this,[this,count](Error error,QJsonObject answer){saved(count,error,answer);});
}
void PageComposer::saved(quint64 count,Error error,const QJsonObject& answer){
 // A repeated or outdated answer: its draft counts like any other answer's, nothing more.
 if(count!=inFlightSave_){if(!error)adopt(answer);return;}
 inFlightSave_=0;saving_=false;
 if(error.code=="page_draft_conflict"){
  // Someone else (an agent, History) changed the draft first: show theirs with this person's edits on it, saved again.
  const auto current=error.details.value("current").toObject();
  if(current.contains("draft")){const auto adopted=adopt(current);setStatus(changedText(adopted,putgd::strings::ui::page_composer::check_then_share()),true);}
  else{load();setStatus(putgd::strings::ui::page_composer::changed_check_share(),true);}
  if(!saving_&&pendingEdits()&&!saveDelay_->isActive())save();
 }else if(error){saveError_=error.message;dirty_=true;updateLines();updateBand();}
 else{
  saveError_.clear();
  // This window's own save moves a pending Share's or Discard's expected revision on from the one it was sent at;
  // another writer's change never does.
  const auto committed=answer.value("revision").toInteger(-1);
  for(auto* expect:{&shareExpect_,&discardExpect_})if(*expect&&**expect==sentRevision_&&committed>sentRevision_)*expect=committed;
  acknowledge(sent_);
  if(!adopt(answer).draft)reshow();
  // Edits made while this save was on its way go next.
  if(!saving_&&!saveDelay_->isActive()&&(dirty_||pendingEdits()))save();else{updateLines();updateBand();}
 }
 // Waiting work (Share, an agent's command) hears a failed save at once; otherwise once every edit is saved.
 // A conflict fails it too: what the window showed was never saved, so Share must not go ahead with the
 // resident's draft (#2179 council: content the user never reviewed).
 if(error||(!saving_&&!saveDelay_->isActive()&&(!pendingEdits()||discarding_))){auto waiting=std::exchange(afterSave_,{});for(auto& callback:waiting)callback(error);}
}
void PageComposer::flush(std::function<void(Error)> done){
 // Before the first read nothing can be saved: the edits stay and are saved on the draft that read brings. If the
 // window closes before any read succeeds, the resident was unreachable the whole time, so nothing could have been saved.
 if(!loaded_){done({});return;}
 if(saveDelay_->isActive()){saveDelay_->stop();save();}
 // While a Discard is outstanding nothing is sent, and work that would follow the flush (an add) doesn't go on.
 if(discarding_){done({"control_unavailable",putgd::strings::ui::page_composer::the_album_is_being_discarded(),{}});return;}
 if(!saving_&&!pendingEdits()){done({});return;}
 // Edits a failed save left behind are sent again first.
 afterSave_.append(std::move(done));if(!saving_)save();
}
void PageComposer::updateLocks(){
 title_->setReadOnly(locked());renumber();updateBand();
}
void PageComposer::discard(bool askFirst,std::function<void(Error)> done){
 // Never before the window has read the draft: a discard always names the revision the person saw (#2179 Sol S30).
 if(!loaded_||revision_<0){const Error early{"control_unavailable",putgd::strings::ui::page_composer::not_loaded(),{}};if(done)done(early);return;}
 // The revision shown when the question opens is the one the person confirms: one that changes while it is open (an
 // add) makes the resident refuse, and they are asked again (#2179 Sol S26).
 const auto seen=revision_;
 // Asks only when there is typed work to lose; an untyped draft discards at once.
 if(askFirst&&typed()&&!ask(putgd::strings::ui::page_composer::discard_album_topic(),putgd::strings::ui::page_composer::discard_question(),putgd::strings::ui::page_composer::discard())){if(done)done({"cancelled",putgd::strings::ui::page_composer::discard_was_cancelled(),{}});return;}
 // Sol U1: an add that started while the question was open would land after the discard and bring the album back.
 if(adding_>0){if(done)done({"operation_busy",putgd::strings::ui::page_composer::still_adding(),{}});return;}
 // Until the discard is answered the draft can't change under it (#2179 Sol S13).
 saveDelay_->stop();dirty_=false;discarding_=true;discardExpect_=seen;updateLocks();
 // Work waiting for edits to be saved (an agent's command, an add about to go out) is refused now: those edits are
 // being discarded, and it must not go on while the discard is outstanding.
 {auto waiting=std::exchange(afterSave_,{});const Error refused{"control_unavailable",putgd::strings::ui::page_composer::the_album_is_being_discarded_2(),{}};for(auto& callback:waiting)callback(refused);}
 // Unlocked again; when nothing was discarded, the person's edits kept meanwhile are saved now.
 const auto unlock=[this](bool keepEdits){discarding_=false;discardExpect_.reset();updateLocks();if(keepEdits&&!saving_&&!saveDelay_->isActive()&&pendingEdits())save();};
 const Error moved{"page_draft_conflict",putgd::strings::ui::page_composer::changed_since_confirmed(),{}};
 // The resident empties the draft only at the revision the person confirmed (or this window's own save of it made):
 // a draft another writer moved on is never discarded unseen (#2179 Sol S20).
 const auto send=[this,done,unlock]{
  const QJsonObject params{{"action","discard"},{"expectRevision",double(*discardExpect_)}};
  session_.request("page.draft",params,this,[this,done,unlock,answered=std::make_shared<bool>(false)](Error error,QJsonObject answer){
   if(std::exchange(*answered,true))return;
   if(error.code=="page_draft_conflict"){
    // Nothing was discarded: the newer draft shows with this person's edits still on it, and they are saved.
    const auto current=error.details.value("current").toObject();if(current.contains("draft"))adopt(current);else load();
    unlock(true);setStatus(putgd::strings::ui::page_composer::changed_discard_again(),true);if(done)done(error);return;}
   if(error){unlock(true);setStatus(error.message,true);if(done)done(error);return;}
   // Discarded: the person's edits go with it, and the window shows the empty draft, through adopt() like any answer.
   // When another writer changed the draft after the discard (the window shows that newer draft), only the edits go:
   // the newer draft's notices stay (#2280 Sol).
   const bool current=answer.value("revision").toInteger(-1)>=revision_;
   edits_={};if(current){marked_.clear();earlier_.clear();clearAddStatus();}unlock(false);
   adopt(QJsonObject{{"revision",answer.value("revision")},{"draft",QJsonObject{{"title",""},{"profileId",""},{"encrypt",QJsonValue::Null},{"rows",QJsonArray{}},{"fromPage",""},{"editKind",""}}},{"rows",QJsonArray{}}});
   reshow();load();if(done)done({});
  });
 };
 // A save already on its way is waited for, so the discard names the revision that save made. If the draft moved past
 // what the person confirmed meanwhile (another writer), they are asked again.
 if(saving_){afterSave_.append([this,done,unlock,send,moved](Error error){
   if(error.code=="page_draft_conflict"){unlock(true);if(done)done(error);return;}
   if(revision_!=*discardExpect_){unlock(true);setStatus(putgd::strings::ui::page_composer::changed_discard_again(),true);if(done)done(moved);return;}
   send();});return;}
 send();
}
void PageComposer::share(std::function<void(Error,QJsonObject)> reply){
 const auto blocker=shareBlocker();if(!blocker.isEmpty()){if(reply)reply({"control_unavailable",blocker,{}},state());return;}
 // What the person saw when they selected Share: the revision, where it goes, Encrypt, and which rows in which order.
 // The page goes there, as shown, or not at all; never to a destination worked out again later (#2179 Sol S16, S19).
 const auto profile=chosenProfile();const bool encrypt=encryptOn();const auto items=rowKeys(draft_.value("rows").toArray());
 // The destination as shown: the resident refuses the Share if it changed before admission (another bucket, say).
 const auto fingerprint=destination(profile).value("fingerprint").toString();
 sharing_=true;shareExpect_=revision_;status_.clear();updateLines();updateLocks();
 const auto unlock=[this]{sharing_=false;shareExpect_.reset();updateLocks();};
 flush([this,reply,profile,encrypt,items,unlock,fingerprint](Error error){
  if(error){unlock();if(reply)reply(error,state());return;}
  // The saves may have brought another writer's change: anything the person would see differently stops the Share.
  QStringList changed;
  if(revision_!=*shareExpect_)changed<<QStringLiteral("content");
  if(chosenProfile()!=profile)changed<<QStringLiteral("destination");
  if(encryptOn()!=encrypt)changed<<QStringLiteral("Encrypt choice");
  if(rowKeys(draft_.value("rows").toArray())!=items)changed<<QStringLiteral("items");
  if(!changed.isEmpty()){
   unlock();QStringList parts;for(const auto& part:std::as_const(changed))parts<<(part==QLatin1String("content")?putgd::strings::ui::page_composer::changed_part::content():part==QLatin1String("destination")?putgd::strings::ui::page_composer::changed_part::destination():part==QLatin1String("items")?putgd::strings::ui::page_composer::changed_part::items():putgd::strings::ui::page_composer::changed_part::encrypt());
   const auto what=putgd::strings::list(parts,putgd::strings::Conjunction::And);
   setStatus(putgd::strings::ui::page_composer::changed_before_share(what),true);
   if(reply)reply({"page_draft_conflict",putgd::strings::ui::page_composer::changed_while_sharing(),{{"changed",QJsonArray::fromStringList(changed)}}},state());return;
  }
  // The resident takes the saved draft only at the revision the person saw (or this window's own save of it made);
  // the destination and Encrypt go as the person saw them.
  QJsonObject params{{"fromDraft",true},{"expectRevision",double(*shareExpect_)},{"profileId",profile},{"encrypt",QJsonObject{{"enabled",encrypt}}},{"sensitiveText","prompt"}};
  if(!fingerprint.isEmpty())params["destinationFingerprint"]=fingerprint;
  session_.request("page.share",params,this,[this,reply,unlock,answered=std::make_shared<bool>(false)](Error error,QJsonObject answer){
   if(std::exchange(*answered,true))return;
   unlock();
   if(error.code=="page_draft_conflict"){
    // The draft changed after this window last saved it: show the resident's draft and share nothing.
    const auto current=error.details.value("current").toObject();
    if(current.contains("draft"))setStatus(changedText(adopt(current),putgd::strings::ui::page_composer::check_then_share()),true);
    else{load();setStatus(putgd::strings::ui::page_composer::changed_check_share(),true);}
    if(reply)reply(error,state());return;
   }
   if(error){
    // Refused at admission: the composer stays open with everything in it.
    const auto text=error.code=="cleanup_busy"?putgd::strings::ui::page_composer::temporary_files_are_being_cleared():error.message;
    setStatus(error.code.isEmpty()||error.code=="cleanup_busy"?text:QStringLiteral("%1 · %2").arg(error.code,text),true);if(reply)reply(error,state());return;
   }
   const auto operation=answer.value("operationId").toString();emit shared(operation);
   // The resident emptied the shared draft (draftRevision): the window adopts that like any answer, so it never opens
   // again on rows that are gone, and a newer draft another writer made since stays (#2179 Sol S23).
   edits_={};marked_.clear();earlier_.clear();
   if(answer.contains("draftRevision"))adopt(QJsonObject{{"revision",answer.value("draftRevision")},{"draft",QJsonObject{{"title",""},{"profileId",""},{"encrypt",QJsonValue::Null},{"rows",QJsonArray{}},{"fromPage",""},{"editKind",""}}},{"rows",QJsonArray{}}});
   reshow();
   status_.clear();if(reply)reply({},QJsonObject{{"operationId",operation},{"state",state()}});close();
  });
 });
}
void PageComposer::editPage(const QString& historyId,std::function<void(Error)> callback,std::optional<bool> asNew){
 // Each request answers once, whatever repeats its replies carry.
 auto once=std::make_shared<bool>(false);
 const std::function<void(Error)> done=[callback,once](Error error){if(!std::exchange(*once,true)&&callback)callback(error);};
 // Nothing replaces the draft while Share or Discard is outstanding.
 if(locked()){const Error busyNow{"control_unavailable",sharing_?putgd::strings::ui::page_composer::the_album_is_being_shared():putgd::strings::ui::page_composer::the_album_is_being_discarded(),{}};setStatus(busyNow.message);done(busyNow);return;}
 const auto rows=draft_.value("rows").toArray();
 // The refusal names the action the page's row has: Edit as new page for a shared page, Edit page for one that wasn't.
 const auto busy=[this,done](bool shared){setStatus(shared?putgd::strings::ui::page_composer::busy_edit_as_new():putgd::strings::ui::page_composer::busy_edit());done({});};
 // Any draft with items or typed text is another draft, even one made from this page whose items were removed: Edit
 // page never replaces typed work (the case of this page's own draft, items and all, opens it as it is, below).
 const bool otherDraft=!rows.isEmpty()||typed();
 // The page replaces the draft only if it is still the revision this request saw: another Edit page (or a saved
 // edit) that landed meanwhile makes it a conflict, never silently replaced (#2179 Sol S10).
 auto go=[this,historyId,done,asNew,busy,otherDraft,seen=revision_,once]{
  session_.request("history.detail",{{"id",historyId}},this,[this,historyId,done,asNew,busy,otherDraft,seen,once](Error error,QJsonObject record){
   if(*once)return;
   if(error){setStatus(error.message,true);done(error);return;}
   // Another draft with items opens instead: pages are never changed in place, and one draft at a time.
   if(otherDraft){busy(asNew.value_or(record.value("uploadStatus").toString()=="uploaded"));return;}
   session_.request("page.inspect",{{"id",historyId}},this,[this,historyId,record,done,asNew,busy,seen,once,sent=std::make_shared<bool>(false)](Error error,QJsonObject page){
    if(*once||std::exchange(*sent,true))return;
    if(error){setStatus(error.message,true);done(error);return;}
    const bool shared=asNew.value_or(record.value("uploadStatus").toString()=="uploaded");
    // Items that reached the draft while the page was read make it another draft: a conflict (#2179 Sol S11). A title
    // typed meanwhile is the person's edit and rides on the page's draft.
    if(!draft_.value("rows").toArray().isEmpty()){busy(shared);return;}
    // Rebuilt from the page's own manifest, so no row goes missing; the resident resolves each row's bytes from the
    // page's bundle, else from the item's sources only when they match what the page holds.
    // The rows carry no rowIds: the resident gives each one a new rowId (Sol S35), and the window keys them by the
    // draft this set answers.
    QJsonArray rows;for(const auto& value:page.value("items").toArray()){const auto item=value.toObject();
     QJsonObject row{{"historyId",item.value("historyId").toString()},{"caption",item.value("caption").toString()},{"name",item.value("name").toString()},{"type",item.value("type").toString()},{"bytes",item.value("size").toInteger()},{"sha256",item.value("sha256").toString()},{"pageSource",historyId}};
     rows.append(row);}
    // Edit as new page for a shared page, Edit page for one that failed before it was shared; an agent may say which.
    const auto profile=record.value("profileId").toString(record.value("operation").toObject().value("destination").toObject().value("profileId").toString());
    QJsonObject draft{{"title",page.value("title").toString()},{"profileId",profile},{"encrypt",page.value("encryptRequested").toBool(page.value("encrypted").toBool())},{"rows",rows},{"fromPage",historyId},{"editKind",shared?"editAsNew":"edit"}};
    // The album it came from, for the quiet line ("… · from Reset a destination"): its title, or its name in History.
    draft["fromTitle"]=(page.value("title").toString().trimmed().isEmpty()?HistoryModel::shownName(record):page.value("title").toString()).left(titleLimit);
    session_.request("page.draft",{{"action","set"},{"draft",draft},{"revision",double(seen)}},this,[this,done,busy,shared,once](Error error,QJsonObject answer){
     if(*once){if(!error)adopt(answer);return;}
     if(error.code=="page_draft_conflict"){const auto current=error.details.value("current").toObject();if(current.contains("draft"))adopt(current);busy(shared);return;}
     if(error){setStatus(error.message,true);done(error);return;}
     // The page's draft was saved. An answer older than the draft shown (another writer changed it since) changes
     // nothing here: the window already shows the newer draft, and that draft's notices (a caption that couldn't be
     // kept) stay (#2280 Sol).
     if(answer.value("revision").toInteger(-1)>=revision_){marked_.clear();earlier_.clear();clearAddStatus();adopt(answer);}
     done({});
    });
   });
  });
 };
 if(!loaded_){
  // An earlier read may have loaded the window meanwhile and the person may be typing: their edits ride on whatever
  // is adopted (#2179 Sol S9).
  readDraft([this,historyId,done,asNew](Error error,const QJsonObject& answer,quint64 read){if(error){setStatus(error.message,true);done(error);return;}
   adopt(answer,read);editPage(historyId,done,asNew);});return;
 }
 if(!rows.isEmpty()&&draft_.value("fromPage").toString()==historyId){done({});return;}
 go();
}
QJsonArray PageComposer::rowsState()const{
 QJsonArray out;const auto rows=draft_.value("rows").toArray();
 for(int i=0;i<rows.size();++i){const auto r=rows.at(i).toObject();const auto resolved=rows_.at(i).toObject();const bool available=resolved.value("available").toBool(true);
  QJsonObject row{{"index",i},{"number",i+1},{"rowId",rowIdOf(r,i)},{"historyId",r.value("historyId").toString()},{"name",resolved.value("uploadedName").toString(r.value("name").toString())},{"bytes",r.value("bytes").toInteger()},{"caption",r.value("caption").toString()},{"available",available},{"captionReadOnly",!available},{"marked",marked_.contains(i)}};
  // An image added from this computer names put.gd's own copy of it, never a path.
  if(const auto copy=r.value("copyId").toString();!copy.isEmpty())row["copyId"]=copy;
  if(!available){row["problem"]=i<rowWidgets_.size()?rowWidgets_[i]->problem():putgd::strings::ui::page_composer::no_copy_left_on_computer();row["reason"]=resolved.value("reason").toString();if(i<rowWidgets_.size())row["why"]=rowWidgets_[i]->toolTip();}
  if(i<rowWidgets_.size()){row["moveUpEnabled"]=rowWidgets_[i]->moveUp()->isEnabled();row["moveDownEnabled"]=rowWidgets_[i]->moveDown()->isEnabled();}
  out.append(row);}
 return out;
}
QJsonObject PageComposer::destinationState()const{
 QJsonArray choices;for(const auto& v:destinations_){const auto o=v.toObject();QJsonObject c{{"profileId",o.value("profileId").toString()},{"name",destinationName(o)},{"check",o.value("check").toObject()}};if(!o.value("pageUnavailable").toString().isEmpty())c["pageUnavailable"]=o.value("pageUnavailable").toString();choices.append(c);}
 const auto dest=destination(chosenProfile());const auto named=anyDestination(chosenProfile());QJsonObject out{{"profileId",chosenProfile()},{"usable",!dest.isEmpty()},{"name",named.isEmpty()?QString():destinationName(named)},{"check",dest.value("check").toObject()},{"choices",choices},{"chosenByUser",!draft_.value("profileId").toString().isEmpty()}};
 return out;
}
QJsonObject PageComposer::encryptState()const{
 const auto dest=destination(chosenProfile());const auto encrypt=dest.value("encrypt").toObject();
 QJsonObject out{{"shown",!dest.isEmpty()},{"available",canEncrypt()},{"checked",encryptOn()},{"label",encrypt_->text()},{"userChoice",draft_.value("encrypt").isBool()}};
 if(!canEncrypt()&&!encrypt.value("reason").toString().isEmpty())out["reason"]=encrypt.value("reason").toString();return out;
}
QJsonObject PageComposer::state()const{
 const auto line=[](const Line& l){QJsonObject o{{"text",l.text}};if(!l.actionLabel.isEmpty()){o["action"]=l.action;o["actionLabel"]=l.actionLabel;}return o;};
 QJsonArray blocking,notes;for(const auto& l:blocking_)blocking.append(line(l));for(const auto& l:notes_)notes.append(line(l));
 const auto rows=draft_.value("rows").toArray();const qint64 total=totalBytes();
 const auto blocker=shareBlocker();
 QJsonObject out{{"open",isVisible()},{"loaded",loaded_},{"revision",double(revision_)},{"title",draft_.value("title").toString()},{"rows",rowsState()},{"destination",destinationState()},{"encrypt",encryptState()},
  {"blocking",blocking},{"notes",notes},{"total",QJsonObject{{"items",rows.size()},{"contentBytes",total},{"text",total_->text()},{"uploadBytes",uploadBytes(draft_.value("title").toString(),total,encryptOn())}}},
  {"shareEnabled",share_->isEnabled()},{"discard",QJsonObject{{"label",discard_->text()},{"enabled",discard_->isEnabled()},{"asks",typed()}}},{"fromPage",draft_.value("fromPage").toString()},{"editKind",draft_.value("editKind").toString()},{"bandWrapped",bandWrapped_}};
 // #2288: the window's size, whether the person chose it, and whether the item list scrolls at it.
 out["window"]=QJsonObject{{"width",width()},{"height",height()},{"sizeChosen",personSized()},{"listScrolls",stack_->currentWidget()==scroll_&&scroll_->verticalScrollBar()->maximum()>0}};
 if(!blocker.isEmpty())out["shareReason"]=blocker;
 if(const auto earlier=earlierRows();!earlier.isEmpty())out["earlier"]=int(earlier.size());
 // Council 2026-12-02: the quiet line while unshared, Add images… where it shows, and an add of images under way.
 out["unfinished"]=unfinished_->isVisibleTo(this)?unfinished_->text():QString();
 out["addImages"]=QJsonObject{{"shown",stack_->currentWidget()==empty_||addImages_->isVisibleTo(this)},{"where",stack_->currentWidget()==empty_?"empty":"header"}};
 out["adding"]=adding_>0;
 return out;
}
void PageComposer::command(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply){
 const auto action=params.value("action").toString();
 const QHash<QString,QStringList> allowed{{"open",{}},{"inspect",{}},{"add",{"historyIds"}},{"move",{"from","to"}},{"remove",{"index","confirm"}},{"removeUnavailable",{"confirm"}},{"replaceEarlier",{"confirm"}},
  {"caption",{"index","text"}},{"title",{"text"}},{"destination",{"profileId"}},{"encrypt",{"on"}},{"discard",{"confirm"}},{"share",{}},{"close",{}},{"editPage",{"id","asNew"}}};
 const Error invalid{"invalid_request",putgd::strings::ui::page_composer::ui_page_takes_action_that(),{}};
 // add takes images on this computer (paths) in place of History items, as Add images… and a drop do.
 if(action=="add"&&params.contains("paths")){
  const auto paths=params.value("paths").toArray();if(params.contains("historyIds")||params.size()!=2||paths.isEmpty()||paths.size()>500){reply(invalid,{});return;}
  QStringList list;for(const auto& path:paths){if(!path.isString()||path.toString().isEmpty()){reply(invalid,{});return;}list<<path.toString();}
  addImages(list,reply);return;
 }
 if(!allowed.contains(action)){reply(invalid,{});return;}
 for(auto it=params.begin();it!=params.end();++it)if(it.key()!="action"&&!allowed.value(action).contains(it.key())){reply(invalid,{});return;}
 if(params.contains("confirm")&&!params.value("confirm").isBool()){reply(invalid,{});return;}
 const bool confirmed=params.value("confirm").toBool();
 const int count=int(draft_.value("rows").toArray().size());
 const auto index=[&](const char* key,int& out){const auto v=params.value(key);if(!v.isDouble()||v.toDouble()!=std::floor(v.toDouble()))return false;out=v.toInt();return out>=0&&out<count;};
 // Answers once local edits reached the resident, with the window's state.
 auto answer=[this,reply](QJsonObject extra={}){flush([this,reply,extra](Error error){auto out=state();for(auto it=extra.begin();it!=extra.end();++it)out[it.key()]=it.value();reply(error,out);});};
 auto question=[this,reply](const QString& text,const QString& button){reply({},QJsonObject{{"confirm",QJsonObject{{"text",text},{"action",button}}},{"state",state()}});};
 // open and inspect answer from a fresh page.draft get, after the window's own edits reach the resident.
 if(action=="open"||action=="inspect"){
  if(!live_){reply({},state());return;}
  flush([this,reply](Error flushed){if(flushed){reply(flushed,state());return;}
   refreshing_=true;updateBand();
   readDraft([this,reply](Error error,const QJsonObject& a,quint64 read){if(!error)adopt(a,read);else updateBand();reply(error,state());});});
  return;
 }
 if(action=="close"){close();reply({},state());return;}
 // While Share or Discard is outstanding the draft can't be edited, by agents either (#2179 Sol S13).
 if(locked()&&QStringList{"add","editPage","move","remove","removeUnavailable","replaceEarlier","caption","title","destination","encrypt","discard","share"}.contains(action)){
  reply({"control_unavailable",sharing_?putgd::strings::ui::page_composer::the_album_is_being_shared():putgd::strings::ui::page_composer::the_album_is_being_discarded(),{}},state());return;}
 // Sol U1: nor are Share and Discard while images are still being added.
 if(adding_>0&&(action=="share"||action=="discard")){reply({"operation_busy",putgd::strings::ui::page_composer::still_adding(),{}},state());return;}
 // Before the window has read the draft, an agent's edit would only reach the window's own state, and could be
 // answered as done without having been saved: it is refused, as Share and Discard are (Sol S37). add and editPage
 // go to the resident themselves and adopt the draft it answers.
 if(!loaded_&&QStringList{"move","remove","removeUnavailable","replaceEarlier","caption","title","destination","encrypt"}.contains(action)){
  reply({"control_unavailable",putgd::strings::ui::page_composer::the_album_hasnt_been_read(),{}},state());return;}
 if(action=="editPage"){if(!params.value("id").isString()||params.value("id").toString().isEmpty()||(params.contains("asNew")&&!params.value("asNew").isBool())){reply(invalid,{});return;}
  const std::optional<bool> asNew=params.contains("asNew")?std::optional<bool>(params.value("asNew").toBool()):std::nullopt;editPage(params.value("id").toString(),[this,reply](Error error){reply(error,state());},asNew);return;}
 if(action=="add"){
  const auto ids=params.value("historyIds").toArray();if(ids.isEmpty()||ids.size()>500){reply(invalid,{});return;}for(const auto& id:ids)if(!id.isString()){reply(invalid,{});return;}
  flush([this,ids,reply](Error flushed){if(flushed){reply(flushed,state());return;}session_.request("page.addToDraft",{{"historyIds",ids}},this,[this,reply,answered=std::make_shared<bool>(false)](Error error,QJsonObject a){if(std::exchange(*answered,true)){if(!error)adopt(a);return;}
   // A conflict (another writer moved the draft while the items were added) brings that draft: it is shown (#2179 Sol S23).
   if(error){if(error.code=="page_draft_conflict"&&error.details.value("current").toObject().contains("draft"))adopt(error.details.value("current").toObject());reply(error,state());return;}showAdded(a);auto out=state();for(const auto* key:{"added","leftOut","overLimit"})if(a.contains(key))out[key]=a.value(key);reply({},out);});});return;
 }
 if(action=="move"){int from=0,to=0;if(!index("from",from)||!index("to",to)){reply(invalid,{});return;}if(!moveRow(from,to,false)&&from!=to){reply({"control_unavailable",putgd::strings::ui::page_composer::item_cant_move_it_has(),{}},state());return;}answer();return;}
 if(action=="remove"){int at=0;if(!index("index",at)){reply(invalid,{});return;}if(!confirmed&&captioned({at})){question(putgd::strings::ui::page_composer::remove_item_its_caption_is_2(),putgd::strings::ui::page_composer::remove_2());return;}removeRows({at},false);answer();return;}
 if(action=="removeUnavailable"||action=="replaceEarlier"){
  QList<int> rows;if(action=="replaceEarlier")rows=earlierRows();else for(int i=0;i<rows_.size();++i)if(!rows_.at(i).toObject().value("available").toBool(true))rows<<i;
  if(rows.isEmpty()){reply({"control_unavailable",action=="replaceEarlier"?putgd::strings::ui::page_composer::there_are_no_earlier_items():putgd::strings::ui::page_composer::every_item_has_a_copy(),{}},state());return;}
  if(!confirmed&&captioned(rows)){question(putgd::strings::ui::page_composer::remove_items_question_line(rows.size()),putgd::strings::ui::page_composer::remove_2());return;}
  removeRows(rows,false);answer();return;
 }
 if(action=="caption"){int at=0;if(!index("index",at)||!params.value("text").isString()){reply(invalid,{});return;}
  if(!rows_.at(at).toObject().value("available").toBool(true)){reply({"control_unavailable",putgd::strings::ui::page_composer::item_has_no_copy_left(),{}},state());return;}
  rowWidgets_[at]->caption()->setPlainText(params.value("text").toString().left(captionLimit));answer();return;}
 if(action=="title"){if(!params.value("text").isString()){reply(invalid,{});return;}title_->setText(params.value("text").toString().left(titleLimit));setTitle(title_->text());answer();return;}
 if(action=="destination"){const auto id=params.value("profileId").toString();if(!params.value("profileId").isString()||destination(id).isEmpty()){reply({"page_unavailable",putgd::strings::ui::page_composer::that_destination_cant_show_albums(),{}},state());return;}setDestination(id,true);answer();return;}
 if(action=="encrypt"){if(!params.value("on").isBool()){reply(invalid,{});return;}const bool on=params.value("on").toBool();
  if(on&&!canEncrypt()){reply({"control_unavailable",destination(chosenProfile()).value("encrypt").toObject().value("reason").toString(putgd::strings::ui::page_composer::destination_cant_encrypt_albums()),{}},state());return;}setEncrypt(on,true);answer();return;}
 if(action=="discard"){if(!confirmed&&typed()){question(putgd::strings::ui::page_composer::discard_album_its_title_captions_2(),putgd::strings::ui::page_composer::discard());return;}discard(false,[this,reply](Error error){reply(error,state());});return;}
 if(action=="share"){share(reply);return;}
 reply(invalid,{});
}
}
