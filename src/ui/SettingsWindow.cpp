#include <limits>
#include <numeric>
#include <algorithm>
#include <cmath>
#include "SettingsWindow.h"
#include "AnnotationPreferences.h"
#include "core/StringsList.h"
#include "core/SaveFile.h"
#include "ErrorLogPage.h"
#include "CustomUploaderPanel.h"
#include "DavDestinationPanel.h"
#include "storage/dav/DavCommon.h"
#include "SftpPanel.h"
#include "GcsPanel.h"
#include "GDrivePanel.h"
#include "DropboxPanel.h"
#include "UguuPanel.h"
#include "CatboxPanel.h"
#include "ImgurPanel.h"
#include "OtherUploadsCard.h"
#include "ShortenersPanel.h"
#include "core/Shorteners.h"
#include "EncryptedLinksPanel.h"
#include "core/CommandText.h"
#include "MainWindow.h"
#include "storage/proton/ProtonProvider.h"
#include "storage/s3/PublicUrl.h"
#include "storage/s3/R2Settings.h"
#include "storage/b2/B2Common.h"
#include "storage/gcs/GcsCommon.h"
#include "storage/gdrive/GDriveCommon.h"
#include "storage/dropbox/DropboxCommon.h"
#include "storage/uguu/UguuCommon.h"
#include "storage/catbox/CatboxCommon.h"
#include "storage/imgur/ImgurCommon.h"
#include "platform/HostOpen.h"
#include "ui/OpenLink.h"
#include "core/HostEnvironment.h"
#include "core/DestinationCheck.h"
#include <QUrl>
#include "ViewState.h"
#include <QElapsedTimer>
#include <QTimer>
#include <QSignalBlocker>
#include "ShortcutEditor.h"
#include "PreferenceRows.h"
#include "core/ByteSize.h"
#include "core/PaddleModel.h"
#include "core/TextJobProtocol.h"
#include <QLocale>
#include <QProgressBar>
#include "Ui.h"
#include "ActivityStrip.h"
#include <QApplication>
#include <QAbstractItemModel>
#include <QListWidget>
#include <QStackedWidget>
#include <QToolButton>
#include <QCheckBox>
#include <QComboBox>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QCompleter>
#include "FileDialog.h"
#include "core/CaptureStyleRender.h"
#include "Theme.h"
#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QImageWriter>
#include <QPainter>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QStandardPaths>
#include <QFormLayout>
#include <QGridLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTabWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <QClipboard>
#include <QMenu>
#include <QActionGroup>
#include <QButtonGroup>
#include <QRadioButton>
#include <QMessageBox>
#include <memory>
#include <QStyle>
#include <QAbstractSpinBox>
#include <utility>
#include <tuple>
#include <QTabBar>
#include <QRegularExpression>
#include <QDrag>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QKeyEvent>
#include <QPainter>
#include <QStyledItemDelegate>
#include <QMouseEvent>
#include <QFileInfo>
#include <QDir>
#include <QLocale>
#include <QDateTime>
#include <QDialog>
#include <QContextMenuEvent>
#include <QToolTip>
#include <QHelpEvent>
#include <QStyleOptionFrame>
#include <QStyleOptionButton>
#include <QWidgetItem>
#include <QFontMetricsF>
#include <QtMath>
#include <QTextLayout>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextCursor>
#include <QAbstractTextDocumentLayout>
#include <QDoubleValidator>
#include <QScreen>
#include <QWindow>
#include <QGuiApplication>
#include <QScopedValueRollback>
#include <QCoreApplication>
#include "putgd/strings/core.h"
#include "putgd/strings/settings.h"
#include "putgd/strings/storage.h"

namespace putgd {
using Ui::Space;
using Ui::space;
namespace {
// A retention field whose combo shows its Forever choice (property forever: set when that choice puts its
// words in the field, cleared by any other text).
bool showsForever(const QLineEdit* edit){return edit->property("forever").toBool();}
// The value a number field saves. The words of a choice in its own list ("30 days", "No limit") stand for that
// choice's value: Qt puts them in the field before put.gd hears of the pick, and completes typed text to them (#2855).
QString numberText(const QLineEdit* edit){const auto* combo=qobject_cast<const QComboBox*>(edit->parentWidget());const int index=combo?combo->findText(edit->text()):-1;return index<0?edit->text():combo->itemData(index).toString();}
// Give feedback the full row once its recovery actions would squeeze it.
class SettingsStatusRow final:public Ui::Surface {
public:
 explicit SettingsStatusRow(QWidget* message,bool destination=false):Ui::Surface("bg",Qt::TopEdge){line_=new QBoxLayout(QBoxLayout::LeftToRight,this);line_->setContentsMargins(space(destination?Space::xxl:Space::l),space(Space::s),space(Space::l),space(Space::s));setMinimumHeight(Ui::scaled(56));line_->setSpacing(space(Space::m));line_->addWidget(message,1);buttons_=new QWidget(this);actions_=new QHBoxLayout(buttons_);actions_->setContentsMargins(0,0,0,0);actions_->setSpacing(space(Space::s));line_->addWidget(buttons_,0,Qt::AlignTop|Qt::AlignRight);}
 QHBoxLayout* actions()const{return actions_;}
 // A conflict takes the row as a warning banner that carries its own Reload action.
 void addBanner(QWidget* banner){line_->insertWidget(0,banner,1);}
protected:
 bool event(QEvent* event)override{if(event->type()==QEvent::Resize||event->type()==QEvent::LayoutRequest){int visible=0;for(int i=0;i<actions_->count();++i)if(auto* widget=actions_->itemAt(i)->widget();widget&&!widget->isHidden())++visible;const bool stack=width()-2*space(Space::l)-buttons_->sizeHint().width()-space(Space::m)<Ui::scaled(visible>1?480:300);const auto direction=stack?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight;if(line_->direction()!=direction)line_->setDirection(direction);setProperty("stacked",stack);}return Ui::Surface::event(event);}
private:QBoxLayout* line_;QWidget* buttons_;QHBoxLayout* actions_;
};
class CompactPageHeading final:public QObject {
public:
 CompactPageHeading(QScrollArea* scroll,QWidget* heading,QLabel* description,bool provider=false,int fixedGap=-1):QObject(scroll),scroll_(scroll),heading_(heading),description_(description),provider_(provider),fixedGap_(fixedGap){scroll->viewport()->installEventFilter(this);apply();}
 void refresh(){apply();}
protected:
 bool eventFilter(QObject*,QEvent* event)override{if(event->type()==QEvent::Resize||event->type()==QEvent::Show)apply();return false;}
private:
 void apply(){const bool compact=scroll_->viewport()->height()<Ui::scaled(560);auto* body=scroll_->widget();const QMargins insets(space(Space::xxl),qMin(Ui::pageHeaderTop(),space(Space::l)),space(Space::xxl),space(Space::xl));if(body->layout()->contentsMargins()!=insets)body->layout()->setContentsMargins(insets);body->layout()->setSpacing(space(Space::xxl));const int gap=fixedGap_>=0?fixedGap_:space(compact?Space::l:Space::xl);if(!provider_)for(auto* column:body->findChildren<QWidget*>(Qt::FindDirectChildrenOnly))if(auto* box=qobject_cast<QVBoxLayout*>(column->layout());box&&box->count()>1&&box->itemAt(1)->spacerItem()&&box->itemAt(1)->spacerItem()->sizeHint().height()!=gap){box->itemAt(1)->spacerItem()->changeSize(0,gap,QSizePolicy::Minimum,QSizePolicy::Fixed);box->invalidate();}if(provider_){description_->setVisible(true);description_->setText(description_->property(compact?"compactText":"fullText").toString());}else description_->hide();if(heading_->property("compactHeading").toBool()!=compact){heading_->setProperty("compactHeading",compact);Ui::role(heading_,provider_?"editableTitle":"title");}}
 QScrollArea* scroll_;QWidget* heading_;QLabel* description_;bool provider_;int fixedGap_;
};
constexpr int protonFolderNameRole=Qt::UserRole+1;
// A destination row's chip, such as "Images only" for one that takes only some types.
constexpr int DestinationChipRole=Qt::UserRole+2;
void addProtonFolder(QComboBox* combo,const QString& uid,const QString& name){
 combo->addItem(name.isEmpty()?(uid.isEmpty()?putgd::strings::settings::settings_window::choose_a_folder_after_connecting():putgd::strings::settings::settings_window::saved_proton_folder()):name,uid);
 combo->setItemData(combo->count()-1,name,protonFolderNameRole);
}
QString title(const QString& s){return s.left(1).toUpper()+s.mid(1);}
const QString themePath=QStringLiteral("/preferences/appearance/theme");
// The shared command names (main window, menu, tray and shortcuts).
QString actionLabel(const QString& action){return Settings::actionLabel(action);}
// Sharing and link copying live together under the default capture output.
QString sharingLabel(const QString& mode){return mode=="share"?putgd::strings::settings::settings_window::create_a_share_link():mode=="private"?putgd::strings::settings::settings_window::keep():putgd::strings::settings::settings_window::destination();}
QString storageClassLabel(const QString& value){
 static const QHash<QString,QString> labels{{"STANDARD",putgd::strings::settings::settings_window::standard_storage()},{"REDUCED_REDUNDANCY",putgd::strings::settings::settings_window::reduced_redundancy_storage()},{"STANDARD_IA",putgd::strings::settings::settings_window::standard_infrequent_access()},{"ONEZONE_IA",putgd::strings::settings::settings_window::one_zone_infrequent_access()},{"INTELLIGENT_TIERING",putgd::strings::settings::settings_window::intelligent_tiering_storage()},{"GLACIER",putgd::strings::settings::settings_window::glacier_flexible_retrieval()},{"DEEP_ARCHIVE",putgd::strings::settings::settings_window::glacier_deep_archive()},{"GLACIER_IR",putgd::strings::settings::settings_window::glacier_instant_retrieval()},{"EXPRESS_ONEZONE",putgd::strings::settings::settings_window::s3_express_one_zone()},{"OUTPOSTS",putgd::strings::settings::settings_window::s3_outposts_storage()},{"SNOW",putgd::strings::settings::settings_window::s3_snow_storage()},{"FSX_OPENZFS",putgd::strings::settings::settings_window::fsx_openzfs_storage()}};return labels.value(value,value);
}
QComboBox* choices(QWidget* parent,const QString& name,const QStringList& values){auto* c=Ui::choiceBox(parent);c->setObjectName(name);c->setAccessibleName(name);c->addItems(values);return c;}
// QFormLayout keeps the row split it cached across changes it isn't told about: after a row moved
// out of a card or a wrapped row settled at a new width, the card laid its rows out from the old
// split, one row too tall and the next clipped, at a size that already fitted them (#2403). After
// arranging, a card checks its full-width rows got the heights they ask for and, if not, drops the
// cache and arranges them again. A split that a fresh arrangement gives is kept, so a card whose
// rows rightly differ is arranged once more, not on every pass, until a row asks for another height.
class PreferenceForm final:public QFormLayout {
public:
 void setGeometry(const QRect& rect)override{
  QFormLayout::setGeometry(rect);
  if(!stale(rect)||(rect==freshRect_&&split()==freshSplit_))return;
  invalidate();QFormLayout::setGeometry(rect);freshRect_=rect;freshSplit_=split();
 }
private:
 QRect freshRect_;QList<int> freshSplit_;
 // Each shown full-width row's wanted and given height.
 QList<int> split()const{QList<int> list;for(int row=0;row<rowCount();++row){auto* item=itemAt(row,QFormLayout::SpanningRole);auto* widget=item?item->widget():nullptr;if(!widget||widget->isHidden())continue;list<<wanted(item)<<widget->height();}return list;}
 static int wanted(QLayoutItem* item){auto* widget=item->widget();return qBound(widget->minimumHeight(),item->hasHeightForWidth()?item->heightForWidth(widget->width()):item->sizeHint().height(),widget->maximumHeight());}
 bool stale(const QRect& rect)const{
  int total=0,shown=0;bool off=false;
  for(int row=0;row<rowCount();++row){auto* item=itemAt(row,QFormLayout::SpanningRole);auto* widget=item?item->widget():nullptr;if(!widget||widget->isHidden())continue;
   const int height=wanted(item);total+=height;++shown;off|=widget->height()!=height;}
  return off&&total+qMax(0,shown-1)*qMax(0,verticalSpacing())<=rect.height();
 }
};
// QFormLayout can compress a wrapped field below its layout's minimum height.
class FormRow final:public QWidget {
protected:
 bool event(QEvent* event)override{const bool handled=QWidget::event(event);if(layout()&&(event->type()==QEvent::Resize||event->type()==QEvent::LayoutRequest||event->type()==QEvent::Show)){const int floor=property("preferenceRow").toBool()&&!property("preferenceNaturalHeight").toBool()?Ui::scaled(Ui::Metric::control)+2*space(Space::s):0;const int height=std::max({floor,layout()->totalMinimumSize().height(),layout()->totalHeightForWidth(width())});if(minimumHeight()!=height)setMinimumHeight(height);}return handled;}
};
// Endpoint display wraps long host names without changing selectable text.
class EndpointLabel final:public QLabel {
public:
 int heightForWidth(int width)const override{auto document=makeDocument(width);return qCeil(document->size().height());}
 QSize minimumSizeHint()const override{return {0,fontMetrics().height()};}
protected:
 void paintEvent(QPaintEvent*)override{auto document=makeDocument(width());QPainter painter(this);QAbstractTextDocumentLayout::PaintContext context;context.palette=palette();context.palette.setColor(QPalette::Text,palette().color(QPalette::WindowText));if(hasSelectedText()){QAbstractTextDocumentLayout::Selection selection;selection.cursor=QTextCursor(document.get());selection.cursor.setPosition(selectionStart());selection.cursor.setPosition(selectionStart()+selectedText().size(),QTextCursor::KeepAnchor);selection.format.setBackground(palette().highlight());selection.format.setForeground(palette().highlightedText());context.selections.append(selection);}document->documentLayout()->draw(&painter,context);}
 void mousePressEvent(QMouseEvent* event)override{if(event->button()!=Qt::LeftButton){QLabel::mousePressEvent(event);return;}anchor_=position(event->position());setSelection(anchor_,0);selecting_=true;update();}
 void mouseMoveEvent(QMouseEvent* event)override{if(!selecting_){QLabel::mouseMoveEvent(event);return;}const int end=position(event->position());setSelection(qMin(anchor_,end),qAbs(end-anchor_));update();}
 void mouseReleaseEvent(QMouseEvent* event)override{if(event->button()==Qt::LeftButton&&selecting_){selecting_=false;if(qApp->clipboard()->supportsSelection())qApp->clipboard()->setText(selectedText(),QClipboard::Selection);return;}QLabel::mouseReleaseEvent(event);}
private:
 int anchor_=0;bool selecting_=false;
 int position(const QPointF& point)const{auto document=makeDocument(width());document->size();return qBound(0,document->documentLayout()->hitTest(point,Qt::FuzzyHit),int(text().size()));}
 std::unique_ptr<QTextDocument> makeDocument(int width)const{auto document=std::make_unique<QTextDocument>();document->setDocumentMargin(0);document->setDefaultFont(font());QTextOption option;option.setWrapMode(QTextOption::WrapAnywhere);option.setAlignment(alignment());document->setDefaultTextOption(option);document->setPlainText(text());document->setTextWidth(qMax(1,width));return document;}
};
// Multi-line terminal commands: wrap at spaces so paths stay whole where the width allows,
// breaking inside an overlong token (preferring '/' in paths) only when it exceeds the width,
// while keeping text(), selection, Ctrl+C, context menu and X11 selection as the exact commands.
class CommandLabel final:public QLabel {
public:
 explicit CommandLabel(QWidget* parent=nullptr):QLabel(parent){
  setTextFormat(Qt::PlainText);setWordWrap(true);
  QSizePolicy policy(QSizePolicy::Expanding,QSizePolicy::Preferred);policy.setHeightForWidth(true);setSizePolicy(policy);
 }
 bool hasHeightForWidth()const override{return true;}
 int heightForWidth(int width)const override{
  const auto margins=contentsMargins();const int inner=qMax(1,width-margins.left()-margins.right());
  return qCeil(layoutFor(inner).document->size().height())+margins.top()+margins.bottom();
 }
 QSize sizeHint()const override{
  const auto margins=contentsMargins();const QFontMetricsF fm(font());
  qreal natural=0;for(const auto& line:text().split(QLatin1Char('\n')))natural=qMax(natural,fm.horizontalAdvance(line));
  const int w=qCeil(natural)+margins.left()+margins.right()+1;
  const int measure=width()>0?width():qMax(Ui::scaled(280),w);
  return {w,heightForWidth(measure)};
 }
 QSize minimumSizeHint()const override{return {0,fontMetrics().height()+contentsMargins().top()+contentsMargins().bottom()};}
protected:
 void resizeEvent(QResizeEvent* event)override{QLabel::resizeEvent(event);if(event->size().width()!=event->oldSize().width())updateGeometry();}
 void changeEvent(QEvent* event)override{QLabel::changeEvent(event);if(event->type()==QEvent::FontChange||event->type()==QEvent::StyleChange)updateGeometry();}
 void paintEvent(QPaintEvent*)override{
  const auto area=contentsRect();if(area.width()<=0||area.height()<=0)return;
  const auto built=layoutFor(area.width());
  QPainter painter(this);painter.translate(area.topLeft());
  QAbstractTextDocumentLayout::PaintContext context;context.palette=palette();context.palette.setColor(QPalette::Text,palette().color(QPalette::WindowText));
  if(hasSelectedText()){
   const int selStart=qBound(0,selectionStart(),int(text().size()));
   const int selEnd=qBound(selStart,selStart+int(selectedText().size()),int(text().size()));
   int dispStart=built.toDisplay.value(selStart,0),dispEnd=built.toDisplay.value(selEnd,0);
   if(selEnd>selStart&&dispEnd>dispStart&&built.toSource.value(dispEnd-1,-1)==selEnd)--dispEnd;
   QAbstractTextDocumentLayout::Selection selection;selection.cursor=QTextCursor(built.document.get());
   selection.cursor.setPosition(dispStart);selection.cursor.setPosition(dispEnd,QTextCursor::KeepAnchor);
   selection.format.setBackground(palette().highlight());selection.format.setForeground(palette().highlightedText());
   context.selections.append(selection);
  }
  built.document->documentLayout()->draw(&painter,context);
 }
 void mousePressEvent(QMouseEvent* event)override{if(event->button()!=Qt::LeftButton){QLabel::mousePressEvent(event);return;}anchor_=position(event->position());setSelection(anchor_,0);selecting_=true;update();}
 void mouseMoveEvent(QMouseEvent* event)override{if(!selecting_){QLabel::mouseMoveEvent(event);return;}const int end=position(event->position());setSelection(qMin(anchor_,end),qAbs(end-anchor_));update();}
 void mouseReleaseEvent(QMouseEvent* event)override{if(event->button()==Qt::LeftButton&&selecting_){selecting_=false;if(qApp->clipboard()->supportsSelection())qApp->clipboard()->setText(selectedText(),QClipboard::Selection);return;}QLabel::mouseReleaseEvent(event);}
 void mouseDoubleClickEvent(QMouseEvent* event)override{
  if(event->button()!=Qt::LeftButton){QLabel::mouseDoubleClickEvent(event);return;}
  const int at=position(event->position()),n=int(text().size());
  if(at>=n)return;
  int start=at,end=at;
  if(text()[at]==QLatin1Char(' ')||text()[at]==QLatin1Char('\n'))end=qMin(n,at+1);
  else{while(start>0&&text()[start-1]!=QLatin1Char(' ')&&text()[start-1]!=QLatin1Char('\n'))--start;while(end<n&&text()[end]!=QLatin1Char(' ')&&text()[end]!=QLatin1Char('\n'))++end;}
  setSelection(start,end-start);if(qApp->clipboard()->supportsSelection())qApp->clipboard()->setText(selectedText(),QClipboard::Selection);update();
 }
private:
 struct Layout { std::unique_ptr<QTextDocument> document; QVector<int> toSource; QVector<int> toDisplay; };
 int anchor_=0;bool selecting_=false;
 int position(const QPointF& point)const{
  const auto area=contentsRect();if(area.width()<=0)return 0;
  const auto built=layoutFor(area.width());built.document->size();
  const QPointF local=point-QPointF(area.topLeft());
  const int disp=qBound(0,built.document->documentLayout()->hitTest(local,Qt::FuzzyHit),int(built.toSource.size())-1);
  return qBound(0,built.toSource.value(disp,0),int(text().size()));
 }
 Layout layoutFor(int width)const{
  const QString original=text();const int n=int(original.size());
  const QFontMetricsF fm(font());const qreal limit=qMax<qreal>(1.0,width-1.0);
  QString shown;shown.reserve(n+16);QVector<int> toSource;toSource.reserve(n+17);QVector<int> toDisplay(n+1,0);
  const auto emitOrig=[&](int i){toDisplay[i]=int(shown.size());toSource.append(i);shown.append(original[i]);};
  const auto emitReplaceNewline=[&](int i){toDisplay[i]=int(shown.size());toSource.append(i);shown.append(QLatin1Char('\n'));};
  const auto emitSoftNewline=[&](int nextOrig){toSource.append(nextOrig);shown.append(QLatin1Char('\n'));};
  int pStart=0;
  while(pStart<=n){
   int pEnd=original.indexOf(QLatin1Char('\n'),pStart);if(pEnd<0)pEnd=n;
   int lineStart=-1;int i=pStart;
   while(i<pEnd){
    const int spaceStart=i;while(i<pEnd&&original[i]==QLatin1Char(' '))++i;
    const int tokenStart=i;while(i<pEnd&&original[i]!=QLatin1Char(' '))++i;
    const int tokenEnd=i;
    if(tokenStart==tokenEnd){for(int k=spaceStart;k<tokenStart;++k)emitOrig(k);break;}
    if(lineStart>=0){
     if(fm.horizontalAdvance(original.mid(lineStart,tokenEnd-lineStart))<=limit){
      for(int k=spaceStart;k<tokenEnd;++k)emitOrig(k);
      continue;
     }
     emitReplaceNewline(spaceStart);
     for(int k=spaceStart+1;k<tokenStart;++k)emitOrig(k);
     lineStart=tokenStart;
    }else{
     for(int k=spaceStart;k<tokenStart;++k)emitOrig(k);
     lineStart=spaceStart;
    }
    if(fm.horizontalAdvance(original.mid(lineStart,tokenEnd-lineStart))<=limit){
     for(int k=tokenStart;k<tokenEnd;++k)emitOrig(k);
     continue;
    }
    int pos=tokenStart;
    while(pos<tokenEnd&&fm.horizontalAdvance(original.mid(lineStart,tokenEnd-lineStart))>limit){
     int cut=pos+1;
     while(cut<tokenEnd&&fm.horizontalAdvance(original.mid(lineStart,cut+1-lineStart))<=limit)++cut;
     const int slash=original.lastIndexOf(QLatin1Char('/'),cut-1);
     if(slash>pos&&slash+1<cut)cut=slash+1;
     for(int k=pos;k<cut;++k)emitOrig(k);
     pos=cut;
     if(pos<tokenEnd){emitSoftNewline(pos);lineStart=pos;}
    }
    for(int k=pos;k<tokenEnd;++k)emitOrig(k);
   }
   if(pEnd<n){emitOrig(pEnd);pStart=pEnd+1;}else break;
  }
  toDisplay[n]=int(shown.size());toSource.append(n);
  auto document=std::make_unique<QTextDocument>();document->setDocumentMargin(0);document->setDefaultFont(font());
  QTextOption option;option.setWrapMode(QTextOption::NoWrap);option.setAlignment(alignment()&Qt::AlignHorizontal_Mask);
  document->setDefaultTextOption(option);document->setPlainText(shown);document->setTextWidth(qMax(1,width));
  return {std::move(document),std::move(toSource),std::move(toDisplay)};
 }
};
class ShrinkableLink final:public QPushButton {
public:
 using QPushButton::QPushButton;
 QSize minimumSizeHint()const override{return {0,QPushButton::minimumSizeHint().height()};}
};
// Captions request their painted height after the row assigns the wrap width. The text is measured
// directly: QLabel::heightForWidth never answers less than the label's own minimum height, so a
// height set while the row was narrow, or for a longer text, would never shrink again (#2403).
class PreferenceCaption final:public QLabel {
public:
 explicit PreferenceCaption(const QString& text):QLabel(text){setProperty("uiStatus",true);setWordWrap(true);Ui::role(this,"secondary");}
 void refreshHeight(){const auto margins=contentsMargins();const int room=qMax(1,width()-margins.left()-margins.right()-2*margin());const int text=fontMetrics().boundingRect(QRect(0,0,room,QWIDGETSIZE_MAX),Qt::TextWordWrap,this->text()).height()+margins.top()+margins.bottom()+2*margin();const int needed=qMax(fontMetrics().height(),text);if(minimumHeight()!=needed)setMinimumHeight(needed);}
protected:
 void resizeEvent(QResizeEvent* event)override{QLabel::resizeEvent(event);refreshHeight();}
};
// Keep the real checkbox's text and accessibility contract while placing its indicator at the row edge.
// Real radio buttons keep Tab, arrow navigation and the accessibility roles.
// The miniature uses the same scheme tokens as the window it represents.
class SchemeCard final : public QRadioButton {
public:
 SchemeCard(QComboBox* setting,int index,QWidget* group)
     :QRadioButton(setting->itemText(index),group),mode_(setting->itemData(index).toString()){
  setObjectName("schemeCard_"+mode_);
  setAccessibleName(text());
  setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
  setChecked(setting->currentIndex()==index);
  connect(this,&QRadioButton::clicked,setting,[setting,index]{setting->setCurrentIndex(index);});
  connect(setting,&QComboBox::currentIndexChanged,this,[this,index](int value){setChecked(value==index);});
  connect(&Theme::Notifier::instance(),&Theme::Notifier::changed,this,[this]{update();});
 }
 QSize sizeHint()const override{return {Ui::scaled(168),Ui::scaled(70)+fontMetrics().height()};}
 QSize minimumSizeHint()const override{return {Ui::scaled(90),sizeHint().height()};}
 // Minimum card width that paints the full label beside the check mark without elision.
 int fullLabelWidth()const{return fontMetrics().horizontalAdvance(text())+2*space(Space::s)+2+Ui::scaled(15)+6;}
protected:
 bool hitButton(const QPoint& p)const override{return rect().contains(p);}
 void paintEvent(QPaintEvent*)override{
  QPainter p(this);
  const auto& colors=Theme::current();
  const int pad=space(Space::s),line=fontMetrics().height();
  const auto edge=hasFocus()||isChecked()?colors.accent:underMouse()?colors.textMuted:colors.borderStrong;
  Ui::paintRoundedBox(&p,QRectF(rect()).adjusted(1,1,-1,-1),colors.surface,edge,8,hasFocus()?2:1);
  const QRect sample=rect().adjusted(pad,pad,-pad,-2*pad-line);
  const auto draw=[&](Theme::Scheme scheme,int left,int right){
   const auto& ink=Theme::palette(scheme);
   p.save();
   p.setClipPath(Ui::roundedClip(&p,sample,4));
   p.setClipRect(QRect(left,0,right-left,height()),Qt::IntersectClip);
   p.fillRect(sample,ink.well);
   auto bar=sample;bar.setHeight(sample.height()/4);
   p.fillRect(bar,ink.surfaceRaised);
   p.fillRect(bar.left()+pad,bar.center().y()-1,bar.width()/6,2,ink.accent);
   const int rail=sample.width()/4;
   p.fillRect(sample.right()-rail+1,bar.bottom()+1,rail,sample.bottom()-bar.bottom(),ink.surface);
   const int x=sample.right()-rail+4;
   p.fillRect(x,bar.bottom()+5,rail-8,3,ink.textSecondary);
   p.fillRect(x,bar.bottom()+11,(rail-8)*2/3,2,ink.textMuted);
   p.fillRect(x,sample.bottom()-7,rail-8,4,ink.primary);
   p.restore();
  };
  const int split=mode_=="system"?width()/2:mode_=="light"?width():0;
  draw(Theme::Scheme::Light,0,split);
  draw(Theme::Scheme::Dark,split,width());
  const int check=Ui::scaled(15);
  const QRect caption(pad+2,height()-pad-line,width()-2*pad-check-6,line);
  p.setPen(isChecked()?colors.text:colors.textSecondary);
  p.drawText(caption,Qt::AlignVCenter|Qt::AlignLeft,fontMetrics().elidedText(text(),Qt::ElideRight,caption.width()));
  if(isChecked())Ui::icon("check",colors.accent).paint(&p,QRect(width()-pad-check,caption.center().y()-check/2,check,check));
 }
private:
 QString mode_;
};

class PreferenceCheck final:public QCheckBox {
public:
 using QCheckBox::QCheckBox;
 QSize sizeHint()const override{return property("preferenceIndicator").toBool()?QSize(Ui::scaled(24),Ui::scaled(Ui::Metric::control)):QCheckBox::sizeHint();}
protected:
 void paintEvent(QPaintEvent* event)override{if(!property("preferenceIndicator").toBool()){QCheckBox::paintEvent(event);return;}QStyleOptionButton option;initStyleOption(&option);option.text.clear();const int side=style()->pixelMetric(QStyle::PM_IndicatorWidth,&option,this);option.rect=QRect((width()-side)/2,(height()-side)/2,side,side);QPainter p(this);style()->drawPrimitive(QStyle::PE_IndicatorCheckBox,&option,&p,this);if(hasFocus()&&Ui::keyboardFocus(this)){Ui::paintRoundedBox(&p,rect(),{},Theme::current().accent,4);}}
 bool hitButton(const QPoint& point)const override{return rect().contains(point);}
};
// Moving a widget between layouts: delete its old item before adding it to the new layout.
// A QWidgetItemV2 only registers with a widget that has no item, and deleting the old item
// afterwards unregisters the widget, so the new item's height-for-width cache never clears and
// a wrapped row keeps an old height (#1721).
// These containers change minimum height while hidden; avoid QWidgetItemV2's stale width cache.
void addPreferenceWidget(QBoxLayout* layout,QWidget* widget){layout->addWidget(widget);delete layout->takeAt(layout->count()-1);layout->addItem(new QWidgetItem(widget));}
// The page's content follows the viewport up to one readable column, or two where the page splits
// and both columns fit (Ui::contentWidth).
class PreferenceColumnSizer final:public QObject {
public:
 // sections, when given, is watched too: a section shown or hidden can change whether the page splits.
 PreferenceColumnSizer(QWidget* column,QWidget* viewport,std::function<bool(int)> splits,Ui::ColumnRule rule={},QWidget* sections=nullptr):QObject(column),column_(column),viewport_(viewport),splits_(std::move(splits)),rule_(rule){viewport->installEventFilter(this);if(sections)sections->installEventFilter(this);apply();}
protected:
 bool eventFilter(QObject*,QEvent* event)override{if(event->type()==QEvent::Resize||event->type()==QEvent::Show||event->type()==QEvent::LayoutRequest)apply();return false;}
private:
 // Two columns only where the page's sections really split at that width (CardColumns::splitsAt).
 void apply(){const int room=viewport_->width()-2*space(Space::xxl);const int wide=Ui::contentWidth(room,true,rule_);const bool split=splits_&&Ui::splitsInto2(qMax(0,room),rule_)&&splits_(wide);const int width=split?wide:Ui::contentWidth(room,false,rule_);if(column_->width()!=width||column_->minimumWidth()!=width)column_->setFixedWidth(width);}
 QWidget* column_;QWidget* viewport_;std::function<bool(int)> splits_;Ui::ColumnRule rule_;
};
class PreferenceLabel final:public QLabel {
public:
 QSize sizeHint()const override{return {fontMetrics().horizontalAdvance(text()),fontMetrics().height()};}
 PreferenceLabel(PreferenceCheck* check):QLabel(check->text()),check_(check){setBuddy(check);setWordWrap(true);check->installEventFilter(this);setEnabled(check->isEnabled());}
protected:
 bool eventFilter(QObject*,QEvent* event)override{if(event->type()==QEvent::EnabledChange)setEnabled(check_->isEnabled());return false;}
private:PreferenceCheck* check_;
};
// The whole checkbox row activates on a completed click; help keeps its own target.
class PreferenceCheckRow final:public QObject {
public:
 PreferenceCheckRow(PreferenceCheck* check,QWidget* row):QObject(row),check_(check),row_(row){row_->installEventFilter(this);for(auto* child:row_->findChildren<QWidget*>())child->installEventFilter(this);}
protected:
 bool eventFilter(QObject* watched,QEvent* event)override{
  auto* widget=qobject_cast<QWidget*>(watched);if(!widget)return false;
  if(event->type()==QEvent::UngrabMouse||event->type()==QEvent::Hide)pressed_=false;
  if(event->type()!=QEvent::MouseButtonPress&&event->type()!=QEvent::MouseButtonRelease)return false;
  auto* mouse=static_cast<QMouseEvent*>(event);if(mouse->button()!=Qt::LeftButton)return false;
  const auto point=row_->mapFromGlobal(mouse->globalPosition().toPoint());auto* target=row_->childAt(point);bool button=false;for(auto* child=target;child&&child!=row_;child=child->parentWidget())button|=qobject_cast<QAbstractButton*>(child)!=nullptr;
  if(event->type()==QEvent::MouseButtonPress){pressed_=check_->isEnabled()&&!button&&row_->rect().contains(point);press_=point;return pressed_;}
  const bool activate=pressed_&&check_->isEnabled()&&!button&&row_->rect().contains(point)&&(point-press_).manhattanLength()<=QApplication::startDragDistance();const bool handled=pressed_;pressed_=false;if(activate){check_->setFocus(Qt::MouseFocusReason);check_->click();}return handled;
 }
private:PreferenceCheck* check_;QWidget* row_;bool pressed_=false;QPoint press_;
};
// Measure the caption before wrapping; its help stays beside the first line.
class PreferenceCheckCaption final:public QWidget {
public:
 PreferenceCheckCaption(QWidget* label,QWidget* help):label_(static_cast<QLabel*>(label)),help_(help){label_->setParent(this);help_->setParent(this);label_->show();help_->show();label_->installEventFilter(this);help_->installEventFilter(this);label_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Preferred);setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Preferred);auto policy=sizePolicy();policy.setHeightForWidth(true);setSizePolicy(policy);}
 QSize sizeHint()const override{return {label_->fontMetrics().horizontalAdvance(label_->text())+space(Space::xs)+help_->size().width(),qMax(label_->fontMetrics().height(),help_->size().height())};}
 QSize minimumSizeHint()const override{return {help_->size().width()+space(Space::xs),sizeHint().height()};}
 int heightForWidth(int width)const override{const int available=qMax(1,width-space(Space::xs)-help_->width());const auto metrics=label_->fontMetrics();const int height=available>=metrics.horizontalAdvance(label_->text())?metrics.height():metrics.boundingRect(QRect(0,0,available,10000),Qt::TextWordWrap,label_->text()).height();return qMax(help_->height(),height);}
protected:
 bool event(QEvent* event)override{const bool handled=QWidget::event(event);if(event->type()==QEvent::LayoutRequest)updateGeometry();return handled;}
 bool eventFilter(QObject*,QEvent* event)override{if(event->type()==QEvent::FontChange||event->type()==QEvent::StyleChange)updateGeometry();return false;}
 void resizeEvent(QResizeEvent* event)override{QWidget::resizeEvent(event);const auto helpSize=help_->size();const int advance=label_->fontMetrics().horizontalAdvance(label_->text());const int available=qMax(1,width()-helpSize.width()-space(Space::xs));const int textWidth=qMin(advance,available);label_->setWordWrap(available<advance);const int textHeight=qMax(label_->fontMetrics().height(),label_->heightForWidth(textWidth));const int textY=qMax(0,(height()-textHeight)/2);label_->setGeometry(0,textY,textWidth,textHeight);QTextLayout text(label_->text(),label_->font());QTextOption option;option.setWrapMode(QTextOption::WordWrap);text.setTextOption(option);text.beginLayout();auto line=text.createLine();line.setLineWidth(textWidth);text.endLayout();const int firstLine=available>=advance?advance:qRound(line.naturalTextWidth());help_->setGeometry(firstLine+space(Space::xs),qMax(0,textY+(label_->fontMetrics().height()-helpSize.height())/2),helpSize.width(),helpSize.height());}
private:QLabel* label_;QWidget* help_;
};
void boxPreferenceRows(QFormLayout* form){
 form->setVerticalSpacing(0);form->setHorizontalSpacing(0);
 for(int i=0;i<form->rowCount();++i){
  auto* item=form->itemAt(i,QFormLayout::FieldRole);if(!item)continue;if(item->layout()){const bool shown=form->isRowVisible(i);auto taken=form->takeRow(i);auto* wrapper=new FormRow;wrapper->setLayout(taken.fieldItem->layout());delete taken.labelItem;form->insertRow(i,wrapper);form->setRowVisible(wrapper,shown);item=form->itemAt(i,QFormLayout::FieldRole);}if(!item->widget())continue;auto* field=item->widget();auto* labelItem=form->itemAt(i,QFormLayout::LabelRole);auto* label=labelItem?labelItem->widget():nullptr;
  auto* check=dynamic_cast<PreferenceCheck*>(field->findChild<QCheckBox*>());
  auto* column=qobject_cast<QVBoxLayout*>(field->layout());
  if(label&&!field->layout()){const bool shown=form->isRowVisible(i);auto taken=form->takeRow(i);delete taken.labelItem;delete taken.fieldItem;auto* wrapper=new FormRow;auto* box=new QVBoxLayout(wrapper);box->addWidget(field);field->setProperty("preferenceRowContainer",QVariant::fromValue(static_cast<QObject*>(wrapper)));wrapper->setProperty("preferenceReadout",true);wrapper->setProperty("preferenceResponsive",field->property("preferenceResponsive"));field=wrapper;form->insertRow(i,field);form->setRowVisible(field,shown);labelItem=nullptr;column=box;}
  if(label||check){
   if(!column){auto* value=new QWidget;value->setLayout(field->layout());column=new QVBoxLayout(field);column->addWidget(value);}
   auto* value=new FormRow;value->setObjectName(field->objectName()+"PreferenceValue");QList<QWidget*> fullRows,errors;auto* values=new QVBoxLayout(value);values->setContentsMargins(0,0,0,0);values->setSpacing(space(Space::xs));while(auto* part=column->takeAt(0)){if(auto* widget=part->widget()){delete part;if(widget->property("visualRole")=="error")errors.append(widget);else if(widget->objectName()=="captureOutputBlock")fullRows.append(widget);else values->addWidget(widget);}else if(auto* nested=part->layout())values->addLayout(nested);else values->addItem(part);}
   if(check){label=new PreferenceLabel(check);check->setProperty("preferenceIndicator",true);check->setFixedWidth(Ui::scaled(24));if(auto* line=qobject_cast<QHBoxLayout*>(values->itemAt(0)->layout())){for(int n=line->count()-1;n>=0;--n){auto* part=line->itemAt(n);if(part->spacerItem()){delete line->takeAt(n);continue;}if(auto* help=part->widget();help&&help!=check){line->removeWidget(help);label=new PreferenceCheckCaption(label,help);}}line->insertStretch(0,1);}}
   if(label){field->setProperty("preferenceLabel",QVariant::fromValue(static_cast<QObject*>(label)));label->setMinimumWidth(0);label->setMaximumWidth(QWIDGETSIZE_MAX);label->setMinimumHeight(0);label->setMaximumHeight(QWIDGETSIZE_MAX);for(auto* text:label->findChildren<QLabel*>())text->setWordWrap(true);}
   if(labelItem){const bool shown=form->isRowVisible(i);auto taken=form->takeRow(i);delete taken.labelItem;delete taken.fieldItem;form->insertRow(i,field);form->setRowVisible(field,shown);}
   auto* captions=new QWidget;auto* captionBox=new QVBoxLayout(captions);captionBox->setContentsMargins(0,0,0,0);captionBox->setSpacing(space(Space::xs));captionBox->addWidget(label);captionBox->setAlignment(Qt::AlignTop);label->show();// #2151: a preferenceNote (a row's own note) is placed like a hint: under a checkbox row at full
   // width, under a field's value left-aligned, never in the 24 px indicator column.
   for(auto* hint:value->findChildren<QLabel*>(Qt::FindDirectChildrenOnly))if((check&&(hint->objectName().endsWith("Hint")||hint->property("preferenceNote").toBool()))||hint->objectName()=="debugLoggingStatus"){values->removeWidget(hint);captionBox->addWidget(hint);}label=captions;
   const auto edits=value->findChildren<QLineEdit*>();const bool numeric=!value->findChildren<QAbstractSpinBox*>().isEmpty()||std::any_of(edits.cbegin(),edits.cend(),[](auto* edit){return edit->property("defaultText").isValid()||edit->property("hasUnit").toBool();});
   const bool technicalField=field->property("preferenceStacked").toBool()||(!field->property("preferenceInline").toBool()&&!check&&!edits.isEmpty()&&!numeric&&value->findChildren<QComboBox*>().isEmpty());
   const bool stacked=false;
   if(!stacked)while(captionBox->count()>1){auto* hint=captionBox->takeAt(1);fullRows.append(hint->widget());delete hint;}
   captions->layout()->itemAt(0)->widget()->setMinimumHeight(stacked?0:Ui::scaled(Ui::Metric::control));
   const bool choice=!check&&!stacked&&(!value->findChildren<QComboBox*>().isEmpty()||field->property("preferenceInline").toBool());const bool compactValue=numeric&&!choice&&value->findChildren<QAbstractSpinBox*>().isEmpty();if(compactValue){for(auto* edit:edits)if(!qobject_cast<QComboBox*>(edit->parentWidget())&&!qobject_cast<QAbstractSpinBox*>(edit->parentWidget())){edit->setFixedWidth(Ui::scaled(120));edit->setAlignment(Qt::AlignRight);}value->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Preferred);for(auto* suffix:value->findChildren<QLabel*>())if(suffix->property("visualRole")=="unitSuffix")suffix->parentWidget()->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Preferred);}
   field->setProperty("preferenceStacked",stacked);value->setProperty("preferenceChoiceValue",choice);value->setProperty("preferenceInlineValue",!stacked&&!check&&!compactValue);
   if(choice)for(auto* line:value->findChildren<QHBoxLayout*>()){for(int n=line->count()-1;n>=0;--n)if(line->itemAt(n)->spacerItem())delete line->takeAt(n);for(int n=0;n<line->count();++n)if(auto* part=line->itemAt(n)->widget();part&&(qobject_cast<QComboBox*>(part)||part->findChild<QComboBox*>()))line->setStretch(n,1);}
   if(stacked){column->addWidget(label);column->addWidget(value);}
   else{auto* line=new QHBoxLayout;line->setContentsMargins(0,0,0,0);line->setSpacing(space(Space::l));line->addWidget(label,check||choice||compactValue?1:0,Qt::AlignTop);line->addWidget(value,check||choice||compactValue?0:1,compactValue?Qt::AlignRight|Qt::AlignTop:Qt::AlignTop);if(check)value->setFixedWidth(Ui::scaled(24));column->addLayout(line);}
   for(auto* full:fullRows)column->addWidget(full);for(auto* error:errors)column->addWidget(error);label->show();value->show();if(check)new PreferenceCheckRow(check,field);
   for(auto* control:value->findChildren<QWidget*>())if((qobject_cast<QLineEdit*>(control)&&!qobject_cast<QAbstractSpinBox*>(control->parentWidget()))||qobject_cast<QComboBox*>(control)){control->setProperty("uiFullWidth",true);control->setMinimumWidth(0);if(!numeric||qobject_cast<QComboBox*>(control))control->setMaximumWidth(QWIDGETSIZE_MAX);if(technicalField&&qobject_cast<QLineEdit*>(control)&&control->property("visualRole")!="body")Ui::role(control,"technical");if(auto* combo=qobject_cast<QComboBox*>(control)){combo->setProperty("preferenceChoice",choice);combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);}for(auto* line:value->findChildren<QLayout*>())line->setAlignment(control,{});control->show();}
   if(!check&&!choice&&!stacked&&!numeric)for(auto* text:value->findChildren<QLabel*>()){{const bool left=text->objectName()=="archiveRootHint"||text->objectName()=="updateStatus"||text->objectName().endsWith("Applicability")||text->property("preferenceNote").toBool();text->setAlignment((left?Qt::AlignLeft:Qt::AlignRight)|Qt::AlignVCenter);text->setProperty("preferenceReadoutText",!left);}if(text->property("visualRole")!="technical")Ui::role(text,"secondary");}
  }
  if(field->property("preferenceRowInset").toBool())continue;if(field->findChild<QFormLayout*>())continue;
  if(column){column->setSizeConstraint(QLayout::SetMinimumSize);column->setContentsMargins(space(Space::l),space(Space::s),space(Space::l),space(Space::s));column->setSpacing(space(field->property("preferenceStacked").toBool()?Space::s:Space::xs));}else if(!field->findChild<QFormLayout*>())field->setContentsMargins(space(Space::l),space(Space::m),space(Space::l),space(Space::m));
  if(auto* disclosure=qobject_cast<QToolButton*>(field);disclosure&&disclosure->property("uiDisclosure").toBool()){disclosure->setProperty("preferenceDisclosure",true);disclosure->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);}
  field->setProperty("preferenceRow",true);field->setMinimumHeight(std::max({field->minimumHeight(),Ui::scaled(Ui::Metric::control)+2*space(Space::s),field->layout()?field->layout()->totalMinimumSize().height():0}));
 }
}
// Connection settings are bounded by the provider's integer millisecond/count limits.
qint64 connectionUnit(const QString& key){return key.endsWith("Ms")?1000:key=="lowSpeedBytesPerSecond"?1024:1;}
// Any progress (0 KB/s) is the provider's lowest stall threshold, 1 byte per second.
QJsonValue connectionValue(const QString& key,const QString& text){const auto value=ByteSize::fromDecimal(text,connectionUnit(key));if(key=="lowSpeedBytesPerSecond"&&value.isDouble()&&value.toInteger()==0)return 1;return value;}

class ConnectionSpin final:public QDoubleSpinBox {
public:
 // Rates are whole KB/s; the lowest reads "Any progress" rather than a byte fraction.
 explicit ConnectionSpin(qint64 factor,QWidget* parent=nullptr):QDoubleSpinBox(parent){Ui::leaveWheelToPane(this);setLocale(QLocale::c());setDecimals(factor==1000?3:0);setRange(factor==1024?0.0:1.0/factor,factor==1024?std::floor(2147483647.0/factor):2147483647.0/factor);if(factor==1024)setSpecialValueText(putgd::strings::settings::settings_window::any_progress());setKeyboardTracking(false);}
 QLineEdit* editor()const{return lineEdit();}
protected:
 QString textFromValue(double value)const override{auto text=QString::number(value,'f',decimals());if(text.contains('.')){while(text.endsWith('0'))text.chop(1);if(text.endsWith('.'))text.chop(1);}return text;}
};
// A shown value that still matches the loaded one keeps the stored, possibly finer, value.
QString inputText(QLineEdit* field){if(auto* spin=qobject_cast<QDoubleSpinBox*>(field->parentWidget())){const auto text=spin->cleanText();if(spin->property("exactText").isValid()&&text==spin->property("exactShown").toString())return spin->property("exactText").toString();return !spin->specialValueText().isEmpty()&&text==spin->specialValueText()?QString::number(spin->minimum()):text;}return field->text();}
void setInputText(QLineEdit* field,const QString& text){if(auto* spin=qobject_cast<QDoubleSpinBox*>(field->parentWidget())){bool valid=false;const double number=text.toDouble(&valid);// Round to the shown precision first: Qt 6.10 keeps unrounded values that cleanText then prints in full.
 spin->setProperty("exactText",QVariant());if(valid){const double scale=std::pow(10.0,spin->decimals());const double shown=std::max(spin->minimum(),std::round(number*scale)/scale);if(shown<=spin->maximum()){spin->setValue(shown);spin->setProperty("exactText",text);spin->setProperty("exactShown",spin->cleanText());return;}}}field->setText(text);}
class FieldActionsSizer final:public QObject {
public:
 FieldActionsSizer(QWidget* owner,QBoxLayout* line,QWidget* value,QWidget* actions):QObject(owner),line_(line),actions_(actions){owner->installEventFilter(this);value->installEventFilter(this);actions->installEventFilter(this);}
protected:
 bool eventFilter(QObject*,QEvent* event)override{if(event->type()==QEvent::Resize||event->type()==QEvent::Show||event->type()==QEvent::LayoutRequest){auto* parent=line_->parentWidget();if(parent&&parent!=widthOwner_){widthOwner_=parent;parent->installEventFilter(this);}const int room=parent?parent->contentsRect().width():line_->geometry().width();const bool stacked=room<Ui::scaled(240)+actions_->sizeHint().width()+space(Space::s);line_->setDirection(stacked?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight);line_->setStretch(0,1);line_->setStretch(1,0);line_->setAlignment(actions_,Qt::AlignRight);}return false;}
private:QBoxLayout* line_;QWidget* actions_;QWidget* widthOwner_=nullptr;
};
class AccountActionSizer final:public QObject {
public:
 AccountActionSizer(QWidget* row,QBoxLayout* line,QLayout* captions,QWidget* action):QObject(row),row_(row),line_(line),captions_(captions),action_(action){row->installEventFilter(this);action->installEventFilter(this);}
protected:
 bool eventFilter(QObject*,QEvent* event)override{if(event->type()==QEvent::Resize||event->type()==QEvent::Show||event->type()==QEvent::LayoutRequest||event->type()==QEvent::FontChange){const auto margins=row_->layout()->contentsMargins();const int room=row_->width()-margins.left()-margins.right();const int needed=captions_->sizeHint().width()+action_->sizeHint().width()+space(Space::l);line_->setDirection(room>=needed?QBoxLayout::LeftToRight:QBoxLayout::TopToBottom);}return false;}
private:QWidget* row_;QBoxLayout* line_;QLayout* captions_;QWidget* action_;
};
// #2151: a row of buttons side by side while their measured widths fit, stacked under each
// other when they don't. Labels can change (Choose a destination / Add a destination…), so it
// measures on every Resize, Show, LayoutRequest and FontChange, as AccountActionSizer does.
class ButtonStackSizer final:public QObject {
public:
 ButtonStackSizer(QWidget* owner,QBoxLayout* line,QList<QWidget*> buttons):QObject(owner),owner_(owner),line_(line),buttons_(std::move(buttons)){owner->installEventFilter(this);for(auto* button:buttons_)button->installEventFilter(this);}
protected:
 bool eventFilter(QObject*,QEvent* event)override{if(event->type()==QEvent::Resize||event->type()==QEvent::Show||event->type()==QEvent::LayoutRequest||event->type()==QEvent::FontChange){const auto margins=owner_->layout()?owner_->layout()->contentsMargins():QMargins{};const int room=owner_->width()-margins.left()-margins.right();int needed=0,shown=0;for(auto* button:buttons_)if(!button->isHidden()){needed+=button->sizeHint().width();++shown;}needed+=qMax(0,shown-1)*line_->spacing();const auto direction=room>=needed?QBoxLayout::LeftToRight:QBoxLayout::TopToBottom;if(line_->direction()!=direction){line_->setDirection(direction);
   // The block's height changes with the direction: every row above it measures again.
   for(auto* widget=owner_;widget;widget=widget->parentWidget()){if(widget->layout())widget->layout()->invalidate();widget->updateGeometry();if(widget->property("preferenceCard").toBool())break;}}}return false;}
private:QWidget* owner_;QBoxLayout* line_;QList<QWidget*> buttons_;
};
class PreferenceChoiceRow final:public QObject {
public:
 PreferenceChoiceRow(QWidget* value,QWidget* field,QBoxLayout* line,int width,int gutter,bool compact):QObject(value),value_(value),field_(field),line_(line),compact_(compact){field->installEventFilter(this);setWidths(width,gutter);}
 void setWidths(int width,int gutter,bool stacked=false){width_=width;gutter_=gutter;stacked_=stacked;apply();}
protected:
 bool eventFilter(QObject*,QEvent* event)override{if(event->type()==QEvent::Resize||event->type()==QEvent::Show)apply();return false;}
private:
 void apply(){const auto margins=field_->layout()->contentsMargins();const int available=qMax(0,field_->width()-margins.left()-margins.right());const bool stacked=!compact_&&stacked_;const auto direction=stacked?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight;if(line_->direction()!=direction)line_->setDirection(direction);auto* captions=line_->itemAt(0)->widget();captions->setMinimumWidth(stacked||compact_?0:gutter_-space(Space::l));captions->setMaximumWidth(stacked||compact_?QWIDGETSIZE_MAX:gutter_-space(Space::l));if(auto* label=qobject_cast<QWidget*>(field_->property("preferenceLabel").value<QObject*>()))label->setMinimumHeight(stacked?0:Ui::scaled(Ui::Metric::control));value_->setMinimumWidth(0);value_->setMaximumWidth(compact_?qMin(width_,available):QWIDGETSIZE_MAX);
 if(compact_)value_->setMinimumWidth(qMin(width_,available));line_->setStretch(0,compact_?1:0);line_->setStretch(1,compact_?0:1);field_->setProperty("stacked",stacked);// A read-only value sits under its label when stacked, at the row's end inline.
 for(auto* text:value_->findChildren<QLabel*>())if(text->property("preferenceReadoutText").toBool())text->setAlignment((stacked?Qt::AlignLeft:Qt::AlignRight)|Qt::AlignVCenter);line_->setSpacing(space(stacked?Space::s:Space::l));line_->setAlignment(value_,compact_?Qt::AlignRight|Qt::AlignTop:Qt::AlignTop);
  // A newly shown hint can leave an existing value rectangle with undersized
  // child geometry. Refresh the inner layout once it has enough room.
  if(auto* layout=value_->layout();layout&&value_->isVisible()&&value_->height()>=layout->totalMinimumSize().height())
   for(int i=0;i<layout->count();++i)if(auto* item=layout->itemAt(i);!item->isEmpty()&&item->geometry().height()<item->minimumSize().height()){layout->invalidate();break;}
 }
 QWidget* value_;QWidget* field_;QBoxLayout* line_;bool compact_;bool stacked_=false;int width_=0,gutter_=0;
};
// Keep half the row for the captions and permit two helper lines before stacking.
class ConnectionTestSizer final:public QObject {
public:
 ConnectionTestSizer(QWidget* row,QBoxLayout* line,QLabel* caption,QWidget* control):QObject(row),row_(row),line_(line),caption_(caption),control_(control){row->installEventFilter(this);caption->installEventFilter(this);control->installEventFilter(this);}
protected:
 bool eventFilter(QObject*,QEvent* event)override{if(event->type()==QEvent::Resize||event->type()==QEvent::Show||event->type()==QEvent::LayoutRequest){const int available=row_->width()-2*space(Space::l),gap=space(Space::l),control=control_->sizeHint().width(),width=available-gap-control;const bool stack=width<(available-gap)/2||caption_->heightForWidth(qMax(1,width))>2*caption_->fontMetrics().height();const auto direction=stack?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight;if(line_->direction()!=direction)line_->setDirection(direction);row_->setProperty("stacked",stack);}return false;}
private:QWidget* row_;QBoxLayout* line_;QLabel* caption_;QWidget* control_;
};
class PreferenceRadio final:public QRadioButton {
public:using QRadioButton::QRadioButton;
 QSize sizeHint()const override{return QSize(Ui::scaled(24),Ui::scaled(Ui::Metric::control));}
protected:
 void paintEvent(QPaintEvent*)override{QStyleOptionButton option;initStyleOption(&option);option.text.clear();option.rect=QRect(contentsRect().topLeft(),QSize(width(),Ui::scaled(18)));QPainter painter(this);style()->drawControl(QStyle::CE_RadioButton,&option,&painter,this);}
 bool hitButton(const QPoint& point)const override{return rect().contains(point);}
};
class FormInput final:public QLineEdit {
public:using QLineEdit::QLineEdit;
 QSize sizeHint()const override{auto size=QLineEdit::sizeHint();if(!qobject_cast<QComboBox*>(parentWidget()))size.setWidth(qMin(maximumWidth(),Ui::scaled(480)));return size;}
};
QLineEdit* input(QWidget* parent,const QString& name){auto* e=new FormInput(parent);e->setObjectName(name);e->setAccessibleName(name);return e;}
// #1699: Cloudflare R2's Account ID, Jurisdiction and Bucket, which name one account endpoint and its
// bucket: a bucket never saves beside an account it wasn't entered with. An S3 or B2 destination has
// no Account ID or Jurisdiction, so for it this group is its Bucket alone.
QJsonObject destinationDefaults(const QString& provider,const QString& id);
const QStringList& r2Group(){static const QStringList group{"settings/accountId","settings/jurisdiction","settings/bucket"};return group;}
// Backblaze B2 settings edited through the S3 panel's shared rows (#282).
const QStringList& b2SharedKeys(){static const QStringList keys{"bucket","objectPrefix","publicUrlBase","connectTimeoutMs","requestTimeoutMs"};return keys;}
QJsonObject s3Profile(const QString& id){
 return {{"id",id},{"label",putgd::strings::settings::settings_window::s3_destination()},{"provider","s3"},
  {"settings",QJsonObject{{"bucket",""},{"region","us-east-1"},{"endpoint","https://s3.us-east-1.amazonaws.com"},{"objectPrefix",""},{"storageClass","STANDARD"},{"aclMode","omit"},{"linkMode","public"},{"linkValidityDays",7},{"publicUrlBase",QJsonValue::Null},{"addressing","auto"},{"connectTimeoutMs",5000},{"requestTimeoutMs",60000},{"lowSpeedBytesPerSecond",1},{"lowSpeedTimeSeconds",30}}},
  {"credentials",QJsonObject{{"mode","keychain"},{"reference","putgd/"+id}}}};
}
// Drag and drop only proposes a move; the window reorders its draft and rebuilds
// the rows, so Qt never moves or removes items itself.
// Names get two lines; status wraps independently below them.
class DestinationRowDelegate final:public QStyledItemDelegate {
public:
 using QStyledItemDelegate::QStyledItemDelegate;
 QStringList nameLines(const QString& name,int width)const{const QFontMetrics metrics(Ui::labelFont(true));if(metrics.horizontalAdvance(name)<=width)return {name};int split=0;while(split<name.size()&&metrics.horizontalAdvance(name.left(split+1))<=width)++split;split=qMax(1,split);const int space=name.lastIndexOf(' ',split);if(space>0)split=space;return {name.left(split).trimmed(),metrics.elidedText(name.mid(split).trimmed(),Qt::ElideRight,width)};}
 QStyleOptionViewItem shown(const QStyleOptionViewItem& base,const QModelIndex& index)const{auto option=base;initStyleOption(&option,index);return option;}
 int textWidth(int width)const{return qMax(24,width-28-Ui::scaled(Ui::Metric::icon)-10);}
 int blockHeight(const QStringList& lines,int width,const QString& chip={})const{const QFontMetrics body(Ui::labelFont(true)),meta(Ui::font(Ui::Type::metadata));return int(nameLines(lines.value(0),width).size())*body.height()+(lines.value(1).isEmpty()?0:space(Space::xs)+PreferenceRows::destinationStateLines(lines.value(1),width).size()*meta.height())+(chip.isEmpty()?0:space(Space::xs)+Ui::chipSize(chip).height());}
 QSize sizeHint(const QStyleOptionViewItem& option,const QModelIndex& index)const override{const int width=textWidth(option.rect.width()>0?option.rect.width():option.widget?option.widget->contentsRect().width():Ui::railWidth()-2*space(Space::l));return {0,qMax(Ui::scaled(56),blockHeight(index.data().toString().split('\n'),width,index.data(DestinationChipRole).toString())+2*space(Space::m))};}
 void paint(QPainter* p,const QStyleOptionViewItem& base,const QModelIndex& index)const override{
  auto option=shown(base,index);const auto lines=option.text.split(QChar::LineSeparator);const auto& t=Theme::current();
  const bool selected=option.state&QStyle::State_Selected,hover=option.state&QStyle::State_MouseOver,enabled=option.state&QStyle::State_Enabled;
  p->save();p->setRenderHint(QPainter::Antialiasing);const QRectF box=QRectF(option.rect).adjusted(2,2,-2,-2);
  if(selected||hover)Ui::paintRoundedBox(p,box,selected?t.selected:Ui::mix(t.surface,t.surfaceRaised,0.7),{},6);
  if(selected)p->fillRect(QRectF(box.left(),box.top()+8,2,box.height()-16),t.accent);
  if(selected&&option.widget&&Ui::keyboardFocus(option.widget))Ui::paintRoundedBox(p,box,{},t.accent,6);
  const auto chip=index.data(DestinationChipRole).toString();const int width=textWidth(option.rect.width()),block=blockHeight(lines,width,chip);const qreal top=option.rect.center().y()+0.5-block/2.0;
  qreal x=box.left()+12;if(!option.icon.isNull()){const int side=Ui::scaled(Ui::Metric::icon);option.icon.paint(p,QRect(int(x),qRound(top+block/2.0-side/2.0),side,side),Qt::AlignCenter,!enabled?QIcon::Disabled:selected?QIcon::Selected:QIcon::Normal);x+=Ui::scaled(Ui::Metric::icon)+10;}
  const QRectF text(x,top,width,block);const QFontMetrics body(Ui::labelFont(selected));
  const auto names=nameLines(lines.value(0),width);for(int line=0;line<names.size();++line)Ui::paintText(*p,QRectF(text.left(),top+line*body.height(),text.width(),body.height()),names[line],enabled?(selected?t.text:t.textSecondary):t.textDisabled,Ui::labelFont(selected),Qt::AlignLeft|Qt::AlignVCenter);
  const auto states=PreferenceRows::destinationStateLines(lines.value(1),width);const auto meta=Ui::font(Ui::Type::metadata);const int metaHeight=QFontMetrics(meta).height();for(int line=0;line<states.size();++line)Ui::paintText(*p,QRectF(text.left(),top+names.size()*body.height()+space(Space::xs)+line*metaHeight,text.width(),metaHeight),states[line],enabled?t.textMuted:t.textDisabled,meta,Qt::AlignLeft|Qt::AlignVCenter);
  if(!chip.isEmpty())Ui::paintChip(*p,QPointF(text.left(),top+names.size()*body.height()+(lines.value(1).isEmpty()?0:space(Space::xs)+states.size()*metaHeight)+space(Space::xs)),chip,enabled);
  p->restore();
 }
protected:
 void initStyleOption(QStyleOptionViewItem* option,const QModelIndex& index)const override{
  QStyledItemDelegate::initStyleOption(option,index);
  // displayText() has already turned the label/state newline into a line separator.
  auto lines=option->text.split(QChar::LineSeparator);if(lines.size()<2)return;
  option->features&=~QStyleOptionViewItem::WrapText;

  option->text=lines.join(QChar::LineSeparator);
 }
};
// Configuration metadata: shown with display-only break points (after a slash
// and every 16 hex digits), but anything copied from it, by keyboard, menu or
// the X11 selection, is the exact original text.
class MetadataLabel final:public QLabel {
public:
 using QLabel::QLabel;
 void setExact(const QString& original){
  original_=original;inserted_.clear();QString shown;static const QRegularExpression hex(QStringLiteral("[0-9a-fA-F]"));int run=0;
  for(int i=0;i<original.size();++i){const auto c=original[i];shown+=c;inserted_.append(false);run=hex.match(QString(c)).hasMatch()?run+1:0;
   const bool nextHex=i+1<original.size()&&hex.match(QString(original[i+1])).hasMatch();
   if(c=='/'||(run==16&&nextHex)){shown+=QChar(0x200B);inserted_.append(true);if(run==16)run=0;}}
  setText(shown);setAccessibleName(original);setToolTip(original);
 }
 QString exactSelection()const{
  const int start=selectionStart();if(start<0)return {};const int length=selectedText().size();QString out;
  for(int i=start;i<start+length&&i<inserted_.size();++i)if(!inserted_[i])out+=text().at(i);
  return out;
 }
protected:
 void keyPressEvent(QKeyEvent* event)override{if(event->matches(QKeySequence::Copy)&&hasSelectedText()){QApplication::clipboard()->setText(exactSelection());return;}QLabel::keyPressEvent(event);}
 void mouseReleaseEvent(QMouseEvent* event)override{QLabel::mouseReleaseEvent(event);if(hasSelectedText()&&QApplication::clipboard()->supportsSelection())QApplication::clipboard()->setText(exactSelection(),QClipboard::Selection);}
 void contextMenuEvent(QContextMenuEvent* event)override{
  QMenu menu(this);auto* copy=menu.addAction(putgd::strings::settings::settings_window::copy(),[this]{QApplication::clipboard()->setText(hasSelectedText()?exactSelection():original_);});copy->setShortcut(QKeySequence::Copy);
  menu.addAction(putgd::strings::settings::settings_window::select_all(),[this]{setSelection(0,text().size());});menu.exec(event->globalPos());
 }
private:
 QString original_;QVector<bool> inserted_;
};
class DestinationList final:public QListWidget {
public:
 std::function<void(int from,int to)> moveRequested;
 DestinationList(){setDragEnabled(true);setAcceptDrops(true);setDragDropMode(QAbstractItemView::InternalMove);setDefaultDropAction(Qt::MoveAction);setDropIndicatorShown(false);setItemDelegate(new DestinationRowDelegate(this));setTextElideMode(Qt::ElideRight);}
 // A slim, slightly translucent label beside and below the pointer, so the drop
 // line within half a row of it stays visible (#133).
 static QPixmap dragImage(const QListWidgetItem& item,const QFont& font,qreal ratio){
  const QFontMetrics metrics(font);const auto label=item.text().section('\n',0,0);
  const int height=metrics.height()+16,width=qMin(220,8+16+8+metrics.horizontalAdvance(label)+12);
  QPixmap image(QSize(width,height)*ratio);image.setDevicePixelRatio(ratio);image.fill(Qt::transparent);
  QPainter painter(&image);painter.setRenderHint(QPainter::Antialiasing);painter.setOpacity(0.86);
  Ui::paintRoundedBox(&painter,QRectF(0,0,width,height),Theme::current().surfaceRaised,{},7);
  item.icon().paint(&painter,QRect(8,(height-16)/2,16,16));
  painter.setFont(font);painter.setPen(Theme::current().text);
  painter.drawText(QRect(32,0,width-32-8,height),Qt::AlignVCenter|Qt::AlignLeft,metrics.elidedText(label,Qt::ElideRight,width-32-8));
  return image;
 }
 static constexpr QPoint dragOffset{14,12};
protected:
 void startDrag(Qt::DropActions)override{
  auto* item=currentItem();if(!item)return;dragRow_=row(item);
  auto* drag=new QDrag(this);drag->setMimeData(model()->mimeData(selectedIndexes()));
  drag->setPixmap(dragImage(*item,font(),devicePixelRatioF()));drag->setHotSpot(-dragOffset);
  drag->exec(Qt::MoveAction);
  dragRow_=-1;setGap(-1);
 }
 void dragEnterEvent(QDragEnterEvent* event)override{if(event->source()!=this){event->ignore();return;}QListWidget::dragEnterEvent(event);event->acceptProposedAction();}
 void dragMoveEvent(QDragMoveEvent* event)override{
  if(event->source()!=this){event->ignore();return;}
  QListWidget::dragMoveEvent(event);event->setDropAction(Qt::MoveAction);event->accept();setGap(gapAt(event->position().toPoint()));
 }
 void dragLeaveEvent(QDragLeaveEvent* event)override{QListWidget::dragLeaveEvent(event);setGap(-1);}
 void dropEvent(QDropEvent* event)override{
  stopAutoScroll();setState(NoState);const int gap=gapAt(event->position().toPoint()),from=dragRow_;setGap(-1);
  if(event->source()!=this||from<0){event->ignore();return;}
  event->setDropAction(Qt::MoveAction);event->accept();
  const int to=gap>from?gap-1:gap;
  // Rebuild the rows after the drag has finished with them.
  if(to!=from&&moveRequested)QTimer::singleShot(0,this,[this,from,to]{if(moveRequested)moveRequested(from,to);});
 }
 void keyPressEvent(QKeyEvent* event)override{
  if(event->modifiers()==Qt::AltModifier&&(event->key()==Qt::Key_Up||event->key()==Qt::Key_Down)){
   const int from=currentRow(),to=from+(event->key()==Qt::Key_Up?-1:1);
   if(from>=0&&to>=0&&to<count()&&moveRequested)moveRequested(from,to);
   event->accept();return;
  }
  QListWidget::keyPressEvent(event);
 }
 void paintEvent(QPaintEvent* event)override{
  QListWidget::paintEvent(event);
  if(gap_<0||!count())return;
  // A theme-accent insertion line between rows, with end caps like a caret.
  const auto above=gap_>0?visualItemRect(item(gap_-1)):QRect{},below=gap_<count()?visualItemRect(item(gap_)):QRect{};
  const int y=gap_==0?below.top():gap_==count()?above.bottom()+1:(above.bottom()+1+below.top())/2;
  const auto rect=gap_<count()?below:above;
  QPainter painter(viewport());painter.setRenderHint(QPainter::Antialiasing);painter.setPen(QPen(Theme::current().accent,2,Qt::SolidLine,Qt::RoundCap));
  painter.drawLine(rect.left()+6,y,rect.right()-6,y);painter.setBrush(Theme::current().accent);painter.drawEllipse(QPoint(rect.left()+5,y),3,3);
 }
private:
 int gapAt(const QPoint& point)const{
  const auto index=indexAt(point);if(!index.isValid())return point.y()<0||!count()?0:visualItemRect(item(0)).top()>point.y()?0:count();
  const auto rect=visualRect(index);return point.y()<rect.center().y()?index.row():index.row()+1;
 }
 void setGap(int gap){if(gap_==gap)return;gap_=gap;viewport()->update();}
 int dragRow_=-1,gap_=-1;
};
// The destination name as a page title. Unfocused, a name wider than the field
// is painted elided with the full name in its tooltip; focused, it is an
// ordinary QLineEdit, with Qt's selection, caret and scrolling. Its preferred
// width follows the name while the page actions keep their trailing edge.
class DestinationTitle final:public QLineEdit {
public:
 QSize minimumSizeHint()const override{return {0,QLineEdit::minimumSizeHint().height()};}
 explicit DestinationTitle(QWidget* parent):QLineEdit(parent){setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Fixed);connect(this,&QLineEdit::textChanged,this,[this]{updateGeometry();update();});}
 bool elided()const{return !text().isEmpty()&&fontMetrics().horizontalAdvance(text())>textArea().width();}
 QSize sizeHint()const override{
  QStyleOptionFrame option;initStyleOption(&option);const auto shown=text().isEmpty()?placeholderText():text();const auto margins=textMargins();
  const QSize contents(fontMetrics().horizontalAdvance(shown)+8+margins.left()+margins.right(),QLineEdit::sizeHint().height());
  return {style()->sizeFromContents(QStyle::CT_LineEdit,&option,contents,this).width(),QLineEdit::sizeHint().height()};
 }
protected:
 void paintEvent(QPaintEvent* event)override{
  if(hasFocus()||!elided()){QLineEdit::paintEvent(event);return;}
  QStyleOptionFrame option;initStyleOption(&option);QPainter painter(this);
  style()->drawPrimitive(QStyle::PE_PanelLineEdit,&option,&painter,this);
  const auto area=textArea();painter.setFont(font());painter.setPen(palette().color(isEnabled()?QPalette::Active:QPalette::Disabled,QPalette::Text));
  painter.drawText(area,Qt::AlignLeft|Qt::AlignVCenter,fontMetrics().elidedText(text(),Qt::ElideRight,area.width()));
 }
 bool event(QEvent* event)override{
  if(event->type()==QEvent::ToolTip&&!hasFocus()&&elided()){QToolTip::showText(static_cast<QHelpEvent*>(event)->globalPos(),Ui::tooltipText(text()),this);return true;}
  return QLineEdit::event(event);
 }
private:
 // QLineEdit's own text rectangle: the style's contents, the text margins and its 2 px side margin.
 QRect textArea()const{QStyleOptionFrame option;initStyleOption(&option);return style()->subElementRect(QStyle::SE_LineEditContents,&option,this).marginsRemoved(textMargins()).adjusted(2,1,-2,-1);}
};
// What a chooser that could not open says, before what stays as it was.
// An exception's Remove button names its action mid-sentence: one whole entry per routed action.
QString removeExceptionName(const QString& action){
 static const QHash<QString,QString(*)()> names{{"region",[]{return putgd::strings::settings::settings_window::remove_exception_for::region();}},{"window",[]{return putgd::strings::settings::settings_window::remove_exception_for::window();}},{"monitor",[]{return putgd::strings::settings::settings_window::remove_exception_for::monitor();}},{"desktop",[]{return putgd::strings::settings::settings_window::remove_exception_for::desktop();}},{"scroll",[]{return putgd::strings::settings::settings_window::remove_exception_for::scroll();}},{"edit",[]{return putgd::strings::settings::settings_window::remove_exception_for::edit();}},{"record",[]{return putgd::strings::settings::settings_window::remove_exception_for::record();}},{"clipboard",[]{return putgd::strings::settings::settings_window::remove_exception_for::clipboard();}}};
 if(const auto name=names.value(action))return name();
 return putgd::strings::settings::settings_window::remove_exception(Settings::actionLabel(action));
}
// The chooser's reason comes as its clause form (FileDialog::Result::clause), never re-cased here.
QString chooserFailureText(const FileDialog::Result& result){return result.clause.isEmpty()?putgd::strings::settings::settings_window::chooser_failed():putgd::strings::settings::settings_window::chooser_failed_reason(result.clause);}
// An update channel inside a sentence, and at its start: stable and nightly have catalog words; another id shows as it is.
QString channelWord(const QString& id){return id=="stable"?putgd::strings::settings::settings_window::channel_word::stable():id=="nightly"?putgd::strings::settings::settings_window::channel_word::nightly():id;}
// Show or Hide and the secret's name, by the kind of secret the field holds (secretKind).
QString revealName(const QWidget* secret,bool hide){const auto kind=secret?secret->property("secretKind").toString():QString();return kind=="b2"?(hide?putgd::strings::settings::settings_window::mask_application_key():putgd::strings::settings::settings_window::reveal_application_key()):kind=="nextcloud"?(hide?putgd::strings::settings::settings_window::mask_app_password():putgd::strings::settings::settings_window::reveal_app_password()):kind=="webdav"?(hide?putgd::strings::settings::settings_window::mask_password():putgd::strings::settings::settings_window::reveal_password()):(hide?putgd::strings::settings::settings_window::mask_secret_access_key():putgd::strings::settings::settings_window::reveal_secret_access_key());}
QString channelTitle(const QString& id){return id=="stable"?putgd::strings::settings::settings_window::channel_title::stable():id=="nightly"?putgd::strings::settings::settings_window::channel_title::nightly():id;}
QString localTime(const QString& iso){const auto time=QDateTime::fromString(iso,Qt::ISODateWithMs);return time.isValid()?QLocale().toString(time.toLocalTime(),QLocale::ShortFormat):iso;}
QString operationLine(const QJsonObject& op){
 static const QHash<QString,QString> actions{{"region",putgd::strings::settings::settings_window::region_capture()},{"window",putgd::strings::settings::settings_window::window_capture()},{"monitor",putgd::strings::settings::settings_window::monitor_capture()},{"desktop",putgd::strings::settings::settings_window::desktop_capture()},{"clipboard",putgd::strings::settings::settings_window::clipboard_upload()},{"edit",putgd::strings::settings::settings_window::edited_capture()},{"record",putgd::strings::settings::settings_window::screen_recording()},{"file",putgd::strings::settings::settings_window::file_upload()}};
 const int items=op["items"].toInt();
 const auto action=actions.value(op["action"].toString(),op["action"].toString());
 namespace status = putgd::strings::settings::diagnostics_state;
 static const QHash<QString,QString> states{
  {"accepted",status::accepted()},
  {"acquiring",status::acquiring()},
  {"editing",status::editing()},
  {"recording",status::recording()},
  {"recognizing",status::recognizing()},
  {"stored",status::stored()},
  {"running",status::running()},
  {"completed",status::completed()},
  {"partial",status::partial()},
  {"failed",status::failed()},
  {"cancelled",status::cancelled()},
  {"interrupted",status::interrupted()},
 };
 const auto state=states.value(op["state"].toString(),status::unknown());
 return items>1?putgd::strings::settings::settings_window::operation_line_files(action,state,localTime(op["created"].toString()),items):putgd::strings::settings::settings_window::operation_line(action,state,localTime(op["created"].toString()));
}
// Create diagnostics package (#122): previews what diagnostics.bundle would save,
// where, and with which redaction, then saves it locally. When a working upload
// destination exists it can also upload the saved package and copy a link (#123, #158).
class DiagnosticsPackageDialog final:public QDialog {
public:
 using Reply=std::function<void(Error,QJsonObject)>;
 std::function<void(const QString&)> folderChosen; // an empty folder means the default
 DiagnosticsPackageDialog(UiSession& session,QWidget* parent):QDialog(parent),session_(session){
  setObjectName("diagnosticsPackageDialog");setWindowTitle(putgd::strings::core::window::title(putgd::strings::settings::settings_window::create_diagnostics_package_topic()));setAccessibleName(putgd::strings::settings::settings_window::create_diagnostics_package());setModal(true);const auto* display=parent?parent->screen():QGuiApplication::primaryScreen();setMinimumWidth(qMin(Ui::scaled(560),display?display->availableGeometry().width():Ui::scaled(560)));
  // The body scrolls inside the screen's height; Cancel and Save stay pinned below it.
  Ui::frameDialog(this);
  auto* root=new QVBoxLayout(this);root->setContentsMargins(0,0,0,0);root->setSpacing(0);
  scroll_=new QScrollArea(this);scroll_->setObjectName("diagnosticsPackageScroll");scroll_->setWidgetResizable(true);scroll_->setFocusPolicy(Qt::NoFocus);Ui::transparentView(scroll_);scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);root->addWidget(scroll_,1);
  auto* body=new QWidget;body->setObjectName("diagnosticsPackageBody");scroll_->setWidget(body);
  auto* layout=new QVBoxLayout(body);layout->setContentsMargins(space(Space::xl),space(Space::xl),space(Space::xl),space(Space::xl));layout->setSpacing(space(Space::m));
  auto* heading=new QLabel(putgd::strings::settings::settings_window::create_diagnostics_package(),this);Ui::role(heading,"sectionTitle");layout->addWidget(heading);
  auto* intro=new QLabel(putgd::strings::settings::settings_window::saves_a_zip_file_to(),this);intro->setWordWrap(true);Ui::role(intro,"muted");layout->addWidget(intro);
  auto* form=new QFormLayout;Ui::styleForm(form);form->setVerticalSpacing(space(Space::m));layout->addLayout(form);
  auto label=[this](const char* name){auto* l=new QLabel(this);l->setObjectName(name);l->setWordWrap(true);l->setTextFormat(Qt::PlainText);l->setTextInteractionFlags(Qt::TextSelectableByMouse);return l;};
  scope_=label("packageScope");form->addRow(putgd::strings::settings::settings_window::covers(),scope_);
  contents_=label("packageContents");contents_->setTextFormat(Qt::RichText);
  operations_=label("packageOperations");
  never_=new QLabel(neverText(0),this);never_->setObjectName("packageNever");never_->setWordWrap(true);Ui::role(never_,"muted");form->addRow(putgd::strings::settings::settings_window::never(),never_);
  auto* names=new QWidget(this);auto* namesLayout=new QVBoxLayout(names);namesLayout->setContentsMargins(0,0,0,0);namesLayout->setSpacing(space(Space::xs));
  includeNames_=new QCheckBox(putgd::strings::settings::settings_window::include_file_names(),this);includeNames_->setObjectName("includeFileNames");includeNames_->setAccessibleName(putgd::strings::settings::settings_window::include_file_names());namesLayout->addWidget(includeNames_);
  redaction_=label("packageRedaction");Ui::role(redaction_,"muted");namesLayout->addWidget(redaction_);form->addRow(putgd::strings::settings::settings_window::names(),names);
  auto* where=new QWidget(this);auto* whereLayout=new QHBoxLayout(where);whereLayout->setContentsMargins(0,0,0,0);whereLayout->setSpacing(space(Space::s));
  folder_=label("packageFolder");Ui::role(folder_,"technical");whereLayout->addWidget(folder_,1);
  auto* choose=new QPushButton(putgd::strings::settings::settings_window::choose_folder(),this);choose->setObjectName("choosePackageFolder");whereLayout->addWidget(choose);
  useDefault_=new QPushButton(putgd::strings::settings::settings_window::use_default(),this);useDefault_->setObjectName("defaultPackageFolder");useDefault_->setToolTip(putgd::strings::settings::settings_window::reset_to_the_diagnostics_folder());whereLayout->addWidget(useDefault_);
  form->addRow(putgd::strings::settings::settings_window::save_to(),where);
  // A chooser that could not open says so beside Save to, with Try again; the folder stays.
  chooserFailure_=new QWidget(this);chooserFailure_->setObjectName("packageFolderChooserFailure");auto* failureLayout=new QHBoxLayout(chooserFailure_);failureLayout->setContentsMargins(0,0,0,0);failureLayout->setSpacing(space(Space::s));
  chooserError_=label("packageFolderChooserError");Ui::role(chooserError_,"error");failureLayout->addWidget(chooserError_,1);
  auto* retry=new QPushButton(putgd::strings::settings::settings_window::again(),this);retry->setObjectName("retryPackageFolderChooser");failureLayout->addWidget(retry,0,Qt::AlignTop);form->addRow(QString(),chooserFailure_);chooserFailure_->hide();
  connect(retry,&QPushButton::clicked,this,[this]{chooseFolder();});
  // Also upload and copy a link (#123): offered only once diagnostics.uploadTarget
  // says the destination works; until then, or instead, a line says why not.
  auto* extras=new QWidget(this);extras->setObjectName("diagnosticsPackageExtras");auto* extrasLayout=new QVBoxLayout(extras);extrasLayout->setContentsMargins(0,0,0,0);extrasLayout->setSpacing(space(Space::xs));layout->addWidget(extras);
  upload_=new QCheckBox(putgd::strings::settings::settings_window::also_upload_copy_a_link(),this);upload_->setObjectName("uploadPackage");upload_->setAccessibleName(putgd::strings::settings::settings_window::also_upload_copy_a_link());upload_->hide();extrasLayout->addWidget(upload_);
  uploadNote_=label("packageUploadNote");Ui::role(uploadNote_,"muted");extrasLayout->addWidget(uploadNote_);
  auto* inventory=new QToolButton(this);inventory->setObjectName("packageContentsToggle");inventory->setText(putgd::strings::settings::settings_window::package_contents());Ui::disclosure(inventory);layout->addWidget(inventory);layout->addWidget(contents_);layout->addWidget(operations_);contents_->hide();operations_->hide();connect(inventory,&QToolButton::toggled,contents_,&QWidget::setVisible);connect(inventory,&QToolButton::toggled,operations_,&QWidget::setVisible);connect(inventory,&QToolButton::toggled,this,[this,inventory](bool open){fit();if(open)bringIntoView({operations_,inventory});});
  result_=label("packageResult");Ui::role(result_,"status");result_->hide();layout->addWidget(result_);
  rule_=Ui::rule(this);root->addWidget(rule_);
  auto* buttons=footer_=new QHBoxLayout;buttons->setContentsMargins(space(Space::xl),space(Space::s),space(Space::xl),space(Space::l));buttons->setSpacing(space(Space::s));buttons->addStrut(Ui::scaled(56)-2*space(Space::s));show_=new QPushButton(putgd::strings::settings::settings_window::show_in_folder(),this);show_->setObjectName("showPackageInFolder");show_->hide();buttons->addWidget(show_);buttons->addStretch();
  close_=new QPushButton(putgd::strings::settings::settings_window::cancel(),this);close_->setObjectName("closePackage");buttons->addWidget(close_);
  save_=new QPushButton(putgd::strings::settings::settings_window::save_package(),this);save_->setObjectName("savePackage");Ui::role(save_,"primary");save_->setDefault(true);buttons->addWidget(save_);root->addLayout(buttons);
  connect(includeNames_,&QCheckBox::toggled,this,[this]{refreshPreview();});
  connect(upload_,&QCheckBox::toggled,this,[this]{if(saved_.isEmpty()&&!saving_)save_->setText(saveLabel());});
  chooser_=new FileDialog(this);
  connect(choose,&QPushButton::clicked,this,[this]{chooseFolder();});
  connect(useDefault_,&QPushButton::clicked,this,[this]{setFolder({},true);});
  connect(close_,&QPushButton::clicked,this,&QDialog::reject);
  connect(save_,&QPushButton::clicked,this,[this]{save({});});
  connect(show_,&QPushButton::clicked,this,[this]{reveal({});});
  // Qt takes the keyboard mark off when the desktop activates a window, so it goes on once the focus is there (#2986).
  connect(qApp,&QApplication::focusChanged,this,[this](QWidget*,QWidget* now){if(now&&now->window()==this&&std::exchange(markFocus_,false))setAttribute(Qt::WA_KeyboardFocusChange);});
 }
 // Each opening starts with names hashed and without uploading, the privacy defaults.
 // So do the keyboard focus, on the first control and with its frame (#2986), and the height (#2970).
 void setScope(const QString& operation,const QString& folder){if(!isVisible()){openedHeight_=0;includeNames_->setFocus();markFocus_=true;scroll_->verticalScrollBar()->setValue(0);}operation_=operation;custom_=QFileInfo(folder).isDir()?folder:QString{};{const QSignalBlocker block(includeNames_);includeNames_->setChecked(false);}{const QSignalBlocker block(upload_);upload_->setChecked(false);}chooserFailure_->hide();saved_={};error_={};result_->hide();show_->hide();close_->setText(putgd::strings::settings::settings_window::cancel());checkUploadTarget();save_->setText(saveLabel());refreshPreview();if(!isVisible()&&windowHandle())fit(true);}
 void setIncludeNames(bool include){if(includeNames_->isChecked()!=include)includeNames_->setChecked(include);}
 Error setFolder(const QString& folder,bool remember){
  if(!folder.isEmpty()&&!QFileInfo(folder).isDir())return {"diagnostics_output_unavailable",putgd::strings::settings::settings_window::choose_an_existing_folder(),{{"path",folder}}};
  custom_=folder;if(remember&&folderChosen)folderChosen(folder);refreshPreview();return {};
 }
 // Choose folder…: the desktop's folder chooser (#259); false while it is open.
 bool chooseFolder(){return chooser_->open({FileDialog::Mode::Folder,putgd::strings::core::window::title(putgd::strings::settings::settings_window::save_diagnostics_packages_to_topic()),folder_->text(),{},{}},[this](const FileDialog::Result& result){chooserFinished(result);});}
 // A cancel changes nothing and says nothing; a failure keeps the folder and offers Try again.
 void chooserFinished(const FileDialog::Result& result){
  chooserFailure_->setVisible(result.failed());if(result.failed())chooserError_->setText(chooserFailureText(result));
  if(result.chosen())setFolder(result.path,true);fit();
 }
 FileDialog& folderDialog(){return *chooser_;}
 // Ticks Also upload and copy a link; only a destination that passed the check can.
 Error setUpload(bool upload){
  if(upload&&!uploadAvailable())return checkingTarget_?Error{"diagnostics_upload_checking",putgd::strings::settings::settings_window::still_checking_the_upload_destination(),{}}
   :Error{"diagnostics_upload_unavailable",target_["message"].toString(putgd::strings::settings::settings_window::no_working_upload_destination()),{{"reason",target_["reason"]}}};
  upload_->setChecked(upload);return {};
 }
 bool uploading()const{return uploadAvailable()&&upload_->isChecked();}
 // Answers once the preview that is current when it arrives has come back.
 void whenPreviewed(Reply reply){if(!previewing_)reply(error_,state());else previewReplies_.append(std::move(reply));}
 QJsonObject params(bool preview)const{
  QJsonObject p{{"includeNames",includeNames_->isChecked()}};if(!operation_.isEmpty())p["operation"]=operation_;if(!custom_.isEmpty())p["output"]=custom_;
  if(preview)p["preview"]=true;else p["notify"]=true;
  // #2134: the preview asks what reports there are, for the notice; the package holds only the reports the preview
  // named (fewer when one is gone or no longer whole by then), never one the notice didn't count.
  if(preview)p["falseAlarmReports"]=true;
  else{QJsonArray names;for(const auto& name:preview_.value("falseAlarmReports").toObject().value("names").toArray())names.append(name);p["falseAlarmReports"]=names;}
  if(!preview&&uploading()){p["upload"]=true;p["copyLink"]=true;p["profileId"]=target_["profileId"].toString();}
  return p;
 }
 // Where the package would upload, and whether that destination works now. The
 // check can take minutes (a Test connection); the dialog stays usable meanwhile.
 void checkUploadTarget(){
  const auto sequence=++targetSequence_;checkingTarget_=true;target_={};
  upload_->hide();uploadNote_->setText(putgd::strings::settings::settings_window::checking_the_upload_destination());uploadNote_->show();
  session_.request("diagnostics.uploadTarget",{},this,[this,sequence](Error error,QJsonObject target){
   if(sequence!=targetSequence_)return;
   checkingTarget_=false;target_=error?QJsonObject{{"available",false},{"reason",error.code},{"message",error.message}}:target;
   if(uploadAvailable()&&saved_.isEmpty()&&!saving_){
    upload_->setText(putgd::strings::settings::settings_window::also_upload_to(target_["label"].toString()));upload_->show();
    uploadNote_->setText(target_["warning"].toString());
   } else if(!uploadAvailable()){upload_->hide();uploadNote_->setText(putgd::strings::settings::settings_window::upload_unavailable(unavailableReason()));}
   if(saved_.isEmpty()&&!saving_)save_->setText(saveLabel());
   fit();
  });
 }
 void refreshPreview(){
  const auto sequence=++previewSequence_;previewing_=true;save_->setEnabled(false);
  redaction_->setText(includeNames_->isChecked()?putgd::strings::settings::settings_window::file_names_object_keys_links():putgd::strings::settings::settings_window::diagnostics_hashing());
  session_.request("diagnostics.bundle",params(true),this,[this,sequence](Error error,QJsonObject preview){
   if(sequence!=previewSequence_)return;
   previewing_=false;error_=error;preview_=error?QJsonObject{}:preview;showPreview();
   const auto replies=std::exchange(previewReplies_,{});for(const auto& reply:replies)reply(error_,state());
  });
 }
 void save(Reply reply){
  if(saving_||previewing_||!saved_.isEmpty()){if(reply)reply({"diagnostics_busy",saving_?putgd::strings::settings::settings_window::the_package_is_being_saved():previewing_?putgd::strings::settings::settings_window::the_preview_is_still_loading():putgd::strings::settings::settings_window::package_is_already_saved(),{}},state());return;}
  saving_=true;save_->setEnabled(false);uploadRequested_=uploading();upload_->setEnabled(false);save_->setText(uploadRequested_?putgd::strings::settings::settings_window::saving_uploading():putgd::strings::settings::settings_window::saving());
  session_.request("diagnostics.bundle",params(false),this,[this,reply](Error error,QJsonObject saved){
   saving_=false;error_=error;upload_->setEnabled(true);
   if(error){save_->setText(saveLabel());save_->setEnabled(true);Ui::feedback(result_,error.message,true);result_->show();}
   else {
    saved_=saved;save_->setText(putgd::strings::settings::settings_window::saved_button());close_->setText(putgd::strings::settings::settings_window::close());show_->show();
    auto text=putgd::strings::settings::settings_window::saved_package(QFileInfo(saved["path"].toString()).fileName(),ByteSize::summary(saved["bytes"].toInteger()),QDir::toNativeSeparators(QFileInfo(saved["path"].toString()).absolutePath()));
    // #2134: what this package holds, as saved: only the reports the preview named, and fewer if one was gone by then.
    if(const int reports=saved.value("falseAlarmReports").toObject().value("included").toInt();reports>0)
     text+=QLatin1Char('\n')+putgd::strings::settings::settings_window::package_holds_reports(reports);
    // The local copy is kept whatever happens to the upload.
    const auto uploadError=saved["uploadError"].toObject();
    if(uploadError["code"]=="diagnostics_link_unavailable")text+=QLatin1Char('\n')+putgd::strings::settings::settings_window::uploaded_no_link(saved["upload"].toObject()["label"].toString());
    // The diagnostics_* messages already say the package wasn't uploaded; a provider's doesn't.
    else if(!uploadError.isEmpty()){const auto message=uploadError["message"].toString();text+=QLatin1Char('\n')+(uploadError["code"].toString().startsWith("diagnostics_")?message:putgd::strings::settings::settings_window::not_uploaded(message));}
    else if(saved.contains("link"))text+=QLatin1Char('\n')+(saved["linkCopied"].toBool()?putgd::strings::settings::settings_window::uploaded_link_copied(saved["upload"].toObject()["label"].toString(),saved["link"].toString()):putgd::strings::settings::settings_window::uploaded_link_not_copied(saved["upload"].toObject()["label"].toString(),saved["link"].toString()));
    if(uploadError.isEmpty()||uploadError["code"]=="diagnostics_link_unavailable")Ui::success(result_,text);else Ui::feedback(result_,text,true);
    result_->setTextInteractionFlags(Qt::TextSelectableByMouse);result_->show();
   }
   fit();bringIntoView({result_});if(reply)reply(error,state());
  });
 }
 void reveal(Reply reply){
  if(saved_.isEmpty()){if(reply)reply({"diagnostics_not_saved",putgd::strings::settings::settings_window::save_the_package_first(),{}},state());return;}
  session_.request("diagnostics.reveal",{{"path",saved_["path"]}},this,[this,reply](Error error,QJsonObject result){if(error){Ui::feedback(result_,error.message,true);result_->show();fit();bringIntoView({result_});}if(reply)reply(error,result);});
 }
 // Grow with the wrapped body up to the screen's height; past that the body scrolls.
 // shrink: drop height the body no longer needs, before the desktop places the window again.
 // #3223: the desktop centers it over put.gd's window once, when it opens; after that it grows downward, and
 // Wayland never says where it is. So while open it stays above that window's lower edge.
 // #3311: Hyprland keeps the size an open window has unless its minimum grows past it, so the minimum goes along.
 void fit(bool shrink=false){
  auto* body=scroll_->widget();body->layout()->activate();const int bodyWidth=scroll_->viewport()->width()>0?scroll_->viewport()->width():width();
  const int bodyHeight=body->layout()->hasHeightForWidth()?body->layout()->totalHeightForWidth(bodyWidth):body->layout()->totalSizeHint().height();
  body->setMinimumHeight(bodyHeight);const int footer=footer_->totalSizeHint().height()+1;
  const auto* screen=windowHandle()&&windowHandle()->screen()?windowHandle()->screen():parentWidget()&&parentWidget()->screen()?parentWidget()->screen():QGuiApplication::primaryScreen();
  // Room for the desktop's title bar and panels around the dialog.
  const int cap=screen?qMax(1,screen->availableGeometry().height()-Ui::scaled(64)):QWIDGETSIZE_MAX;
  const auto* over=parentWidget()?parentWidget()->window():nullptr;
  const int room=openedHeight_>0&&over?qMax(openedHeight_,(openedHeight_+over->height())/2-Ui::scaled(32)):cap;
  const int wanted=qMin(qMin(cap,room),bodyHeight+footer);
  // On a shorter screen the old minimum can be past the new maximum, so it comes down first.
  if(wanted<minimumHeight())setMinimumHeight(wanted);
  setMaximumHeight(cap);setMinimumHeight(wanted);
  if(height()<wanted||height()>cap||(shrink&&height()>wanted))resize(width(),wanted);
  rule_->setVisible(bodyHeight+footer>height());
 }
 // Once shown, the body knows its width and the dialog its screen: the height the desktop centers.
 // The minimum fits one screen, so on another the window is fitted again.
 void openToFit(){
  if(auto* handle=windowHandle();handle&&handle!=handle_){handle_=handle;connect(handle,&QWindow::screenChanged,this,[this]{if(isVisible())fit();});}
  if(openedHeight_>0){fit();return;}fit();openedHeight_=height();QTimer::singleShot(0,this,[this]{fit();});
 }
 QJsonObject state()const{
  QJsonObject state{{"open",isVisible()},{"includeNames",includeNames_->isChecked()},{"folder",folder_->text()},{"defaultFolder",custom_.isEmpty()},{"previewing",previewing_},{"saving",saving_},
   {"scope",scope_->text()},{"contents",contents_->text()},{"operations",operations_->text()},{"redaction",redaction_->text()},{"preview",preview_}};
  if(!operation_.isEmpty())state["operation"]=operation_;
  auto target=target_;target["checking"]=checkingTarget_;state["uploadTarget"]=target;state["upload"]=saving_?uploadRequested_:uploading();
  if(!saved_.isEmpty())state["saved"]=saved_;
  if(error_)state["error"]=error_.toJson();
  return state;
 }
private:
 void showPreview(){
  useDefault_->setVisible(!custom_.isEmpty());
  if(preview_.isEmpty()){
   scope_->setText(error_?error_.message:QString{});contents_->clear();operations_->clear();folder_->setText(custom_);fit();return;
  }
  const auto scope=preview_["scope"].toObject();const int count=preview_["operations"].toInt(),records=preview_["logRecords"].toInt();
  scope_->setText(scope.contains("operationId")?putgd::strings::settings::settings_window::upload_with_the_log_from():
   putgd::strings::settings::settings_window::failed_since(localTime(scope["from"].toString())));
  QStringList files;
  const QHash<QString,QString> about{{"manifest.json",putgd::strings::settings::settings_window::contents_checksums()},{"environment.json",putgd::strings::settings::settings_window::system_desktop_qt_versions()},{"diagnostics.json",putgd::strings::settings::settings_window::put_gds_current_state()},
   {"config.redacted.json",putgd::strings::settings::settings_window::settings_without_credentials()},{"coredumps.json",putgd::strings::settings::settings_window::system_crash_reports_stack_traces()},{"operations.json",putgd::strings::settings::settings_window::uploads_count(count)},{"logs/putgd.jsonl",preview_["droppedLogRecords"].toInt()?putgd::strings::settings::settings_window::log_records_dropped(records,preview_["droppedLogRecords"].toInt()):putgd::strings::settings::settings_window::log_records(records)}};
  const auto fileLine=[](const QString& name,const QString& text){return QString(R"(<span style="font-family: '%1'; font-size: %2px">%3</span>: %4)").arg(Ui::monoFamily().toHtmlEscaped()).arg(Ui::scaled(Ui::Type::metadata)).arg(name.toHtmlEscaped(),text.toHtmlEscaped());};
  for(const auto& name:preview_["files"].toArray())files.append(fileLine(name.toString(),about.value(name.toString())));
  // #2134: false-alarm reports hold real screen content, and the package says so before it is saved.
  const int reports=preview_.value("falseAlarmReports").toObject().value("included").toInt();
  if(reports>0)files.append(fileLine("false-alarms/",putgd::strings::settings::settings_window::false_alarm_reports(reports)));
  never_->setText(neverText(reports));Ui::role(never_,reports>0?"warning":"muted");
  contents_->setText(files.join("<br>"));
  QStringList lines;const auto list=preview_["operationList"].toArray();
  for(int i=0;i<list.size()&&i<5;++i)lines.append(operationLine(list[i].toObject()));
  if(list.size()>5)lines.append(putgd::strings::settings::settings_window::and_more(list.size()-5));
  operations_->setText(lines.isEmpty()?putgd::strings::settings::settings_window::no_failed_uploads_in_period():lines.join('\n'));
  folder_->setText(QDir::toNativeSeparators(preview_["folder"].toString()));
  save_->setEnabled(saved_.isEmpty()&&!saving_);fit();
 }
 bool uploadAvailable()const{return !checkingTarget_&&target_["available"].toBool();}
 // Scrolls to what just appeared below the fold; the last of several wins when they don't all fit.
 void bringIntoView(const QList<QWidget*>& widgets){
  QTimer::singleShot(0,this,[this,widgets]{for(auto* widget:widgets)if(widget->isVisible())scroll_->ensureWidgetVisible(widget,0,space(Space::s));});
 }
 // Why the package can't be uploaded now, as the dialog says it before saving.
 QString unavailableReason()const{
  const auto reason=target_["reason"].toString();const auto label=target_["label"].toString();
  if(reason=="diagnostics_no_destination")return putgd::strings::settings::settings_window::no_upload_destination_is_set();
  if(reason=="diagnostics_destination_failing")return putgd::strings::settings::settings_window::destination_failing(label);
  if(reason=="diagnostics_destination_unavailable"){const auto detail=target_["details"].toObject()["error"].toObject()["message"].toString();return detail.isEmpty()?putgd::strings::settings::settings_window::connection_test_failed(label):putgd::strings::settings::settings_window::connection_test_failed_details(label,detail);}
  return target_["message"].toString(putgd::strings::settings::settings_window::diagnostics_no_destination());
 }
 QString saveLabel()const{return uploading()?putgd::strings::settings::settings_window::save_upload():putgd::strings::settings::settings_window::save_package();}
 // What a package never holds, and the one exception, said before saving when the package will hold reports (#2134).
 static QString neverText(int reports){
  if(reports<1)return putgd::strings::settings::settings_window::credentials_tokens_links_file_contents();
  return putgd::strings::settings::settings_window::package_includes_reports(reports);
 }
 UiSession& session_;
 QLabel *scope_,*contents_,*operations_,*redaction_,*folder_,*result_,*never_=nullptr;QCheckBox* includeNames_;QPushButton *useDefault_,*show_,*close_,*save_;FileDialog* chooser_=nullptr;
 bool markFocus_=false; // the next focus here comes from opening the window
 int openedHeight_=0;QPointer<QWindow> handle_;QScrollArea* scroll_=nullptr;QFrame* rule_=nullptr;QHBoxLayout* footer_=nullptr;QWidget* chooserFailure_=nullptr;QLabel* chooserError_=nullptr;
 QCheckBox* upload_;QLabel* uploadNote_;QJsonObject target_;bool checkingTarget_=false,uploadRequested_=false;quint64 targetSequence_=0;
 QString operation_,custom_;QJsonObject preview_,saved_;Error error_;bool previewing_=false,saving_=false;quint64 previewSequence_=0;QList<Reply> previewReplies_;
};
// A status set directly, not from an Error: no error code behind it.
QLabel* plain(QLabel* label){label->setProperty("errorCode",{});label->setProperty("errorField",{});label->setProperty("setupProgress",{});label->setToolTip({});label->setAccessibleDescription({});return label;}
// Shows a status row only while its message or one of its actions is shown,
// so an empty row leaves no gap in the page's spacing.
// #1704: a paste, by key, middle click or the context menu's Paste, and leaving a field. Typed
// text waits for a pause; a paste saves at once, and leaving a multi-line box saves what it holds.
class TypingWatch final:public QObject {
public:
 TypingWatch(QWidget* field,std::function<void(QWidget*)> pasted,std::function<void(QWidget*)> left):QObject(field),field_(field),pasted_(std::move(pasted)),left_(std::move(left)){
  field->installEventFilter(this);if(auto* area=qobject_cast<QAbstractScrollArea*>(field))area->viewport()->installEventFilter(this);}
protected:
 bool eventFilter(QObject*,QEvent* event)override{
  switch(event->type()){
  case QEvent::KeyPress:if(static_cast<QKeyEvent*>(event)->matches(QKeySequence::Paste))pasted_(field_);break;
  case QEvent::MouseButtonRelease:if(static_cast<QMouseEvent*>(event)->button()==Qt::MiddleButton)pasted_(field_);break;
  case QEvent::FocusOut:left_(field_);break;
  case QEvent::ContextMenu:{
   QMenu* menu=nullptr;if(auto* line=qobject_cast<QLineEdit*>(field_))menu=line->createStandardContextMenu();else if(auto* text=qobject_cast<QPlainTextEdit*>(field_))menu=text->createStandardContextMenu();
   if(!menu)break;
   // Qt 6.4's line edit names no action, so Paste is also known by its shortcut or its label. The
   // field's own handler would paste before any later one runs, so this one marks it, then pastes.
   for(auto* action:menu->actions()){
    // Qt 6.4 puts the shortcut in the label ("&Paste\tCtrl+V") and sets none on the action.
    const auto label=action->text().section('\t',0,0);const bool paste=action->objectName()=="edit-paste"||action->shortcut().matches(QKeySequence(QKeySequence::Paste))==QKeySequence::ExactMatch||label==QCoreApplication::translate("QLineEdit","&Paste")||label==QCoreApplication::translate("QWidgetTextControl","&Paste");
    if(!paste)continue;
    QObject::disconnect(action,&QAction::triggered,nullptr,nullptr);
    QObject::connect(action,&QAction::triggered,this,[this]{pasted_(field_);if(auto* line=qobject_cast<QLineEdit*>(field_))line->paste();else if(auto* text=qobject_cast<QPlainTextEdit*>(field_))text->paste();});
   }
   menu->exec(static_cast<QContextMenuEvent*>(event)->globalPos());delete menu;return true;}
  default:break;
  }
  return false;
 }
private:
 QWidget* field_;std::function<void(QWidget*)> pasted_,left_;
};
class VisibleWithParts final:public QObject {
public:
 VisibleWithParts(QWidget* row,QList<QWidget*> parts):QObject(row),row_(row),parts_(std::move(parts)){for(auto* part:std::as_const(parts_))part->installEventFilter(this);update();}
protected:
 bool eventFilter(QObject* watched,QEvent* event)override{if(event->type()==QEvent::ShowToParent||event->type()==QEvent::HideToParent)update();return QObject::eventFilter(watched,event);}
private:
 void update(){bool shown=false;for(auto* part:std::as_const(parts_))shown|=part->isVisibleTo(row_);row_->setVisible(shown);}
 QWidget* row_;QList<QWidget*> parts_;
};
QString settingHelp(const QString& path,const QString& objectName){
 static const QHash<QString,QString> s3Help{
  {"endpoint",putgd::strings::settings::settings_window::https_address_of_the_s3()},
  {"storageClass",putgd::strings::settings::settings_window::s3_storage_uploads_standard_other()},
  {"publicUrlBase",putgd::strings::settings::settings_window::optional_https_base_url_copied()},
  {"connectTimeoutMs",putgd::strings::settings::settings_window::seconds_to_wait_when_opening()},
  {"requestTimeoutMs",putgd::strings::settings::settings_window::seconds_a_storage_request_can()},
  {"lowSpeedBytesPerSecond",putgd::strings::settings::settings_window::minimum_sustained_transfer_rate_in()},
  {"lowSpeedTimeSeconds",putgd::strings::settings::settings_window::seconds_a_transfer_can_stay()}};
 static const QHash<QString,QString> numberHelp{
  {"pendingImageBytes",putgd::strings::settings::settings_window::total_memory_uncompressed_images_waiting()},
  {"maxFiles",putgd::strings::settings::settings_window::maximum_files_accepted_in_one()},
  {"pendingOperations",putgd::strings::settings::settings_window::maximum_queued_captures_uploads_waiting()},
  {"concurrentUploads",putgd::strings::settings::settings_window::maximum_files_uploading_at_once()},
  {"maxFileBytes",putgd::strings::settings::settings_window::largest_single_file_to_upload()},
  {"maxBatchBytes",putgd::strings::settings::settings_window::maximum_total_size_of_one()},
  {"pendingArtifactBytes",putgd::strings::settings::settings_window::disk_limit_files_waiting_to()},
  {"clipboardTextBytes",putgd::strings::settings::settings_window::largest_plain_text_upload_accepted()},
  {"imagePixels",putgd::strings::settings::settings_window::maximum_image_area_in_megapixels()},
  {"imageBytes",putgd::strings::settings::settings_window::maximum_accepted_image_size_in()},
  {"failedArtifactDays",putgd::strings::settings::settings_window::days_to_keep_local_files()},
  {"recentActivityLimit",putgd::strings::settings::settings_window::maximum_recent_activity_items_kept()},
  {"previewCacheBytes",putgd::strings::settings::settings_window::disk_limit_cached_history_thumbnails()},
  {"historyRetentionDays",putgd::strings::settings::settings_window::days_to_keep_completed_history()}};
 static const QHash<QString,QString> descriptions{
  {"unlockCredentialsAtStartup",putgd::strings::settings::settings_window::reads_saved_credentials_from_your()},
  {"checkForUpdates",putgd::strings::settings::settings_window::checks_app_put_gd_once()},
  {"updateChannel",putgd::strings::settings::settings_window::release_channel_to_check_defaults()},
  {"sendVersionCount",putgd::strings::settings::settings_window::sends_app_put_gd_this()},
  {"updateStatus",putgd::strings::settings::settings_window::result_of_the_last_update()},
  {"updateInstall",putgd::strings::settings::settings_window::downloads_the_appimage_verifies_it()},
  {"otherChannel",putgd::strings::settings::settings_window::commands_to_your_systems_apt()},
  {"debugLogging",putgd::strings::settings::settings_window::writes_detailed_troubleshooting_logs_locally()},
  {"logSummary",putgd::strings::settings::settings_window::local_activity_logs_kept_up()},
  {"uncleanExit",putgd::strings::settings::settings_window::most_recent_unexpected_exit_detected()},
  {"unhingedMode",putgd::strings::settings::settings_window::uses_all_cpu_cores_at()},
  {"fileManagerMenu",putgd::strings::settings::settings_window::adds_upload_with_put_gd()},
  {"commandLineTools",putgd::strings::settings::settings_window::command_line_tools_help()},
  {"fileManagerFolders",putgd::strings::settings::settings_window::how_upload_with_put_gd()},
  {"regionSelectionMode",putgd::strings::settings::settings_window::live_desktop_keeps_the_screen()},
  {"captureDelaySeconds",putgd::strings::settings::settings_window::countdown_before_screenshots_copy_text()},
  {"captureDelayShortcuts",putgd::strings::settings::settings_window::applies_wait_before_capturing_to()},
  {"recordingMicrophoneDevice",putgd::strings::settings::settings_window::input_opened_by_the_recording()},
  {"recordingClickHighlights",putgd::strings::settings::settings_window::draws_a_ring_at_the()},
  {"recordingFrameRate",putgd::strings::settings::settings_window::recording_frame_rate()},
  {"linkFormat",putgd::strings::settings::settings_window::how_put_gd_writes_the()},
  {"uploadClipboardBehavior",putgd::strings::settings::settings_window::copies_each_link_as_it()},
  {"destination",putgd::strings::settings::settings_window::upload_destination_action_no_destination()},
  {"profileId",putgd::strings::settings::settings_window::destination_uploads_no_destination_to()},
  {"publicationMode",putgd::strings::settings::settings_window::use_the_destination_create_a()},
  {"mode",putgd::strings::settings::settings_window::how_uploaded_saved_files_are()},
  {"randomStyle",putgd::strings::settings::settings_window::format_random_file_names_uuid()},
  {"randomLength",putgd::strings::settings::settings_window::characters_before_the_extension_from()},
  {"collisionPolicy",putgd::strings::settings::settings_window::handles_remote_name_conflicts_add()},
  {"label",putgd::strings::settings::settings_window::local_label_shown_in_menus()},
  {"aclMode",putgd::strings::settings::settings_window::use_bucket_policy_sends_no()},
  {"addressing",putgd::strings::settings::settings_window::how_the_bucket_appears_in()},
  {"reference",putgd::strings::settings::settings_window::key_name_credentials_in_your()},
  {"protonExpiration",putgd::strings::settings::settings_window::days_before_share_links_expire()},
  {"protonRequestTimeout",putgd::strings::settings::settings_window::overall_proton_request_timeout_in()},
  {"protonSharePassword",putgd::strings::settings::settings_window::optional_password_future_proton_share()},
  {"linkMode",putgd::strings::settings::settings_window::bucket_links_never_expire_need()},
  {"customEndpoint",putgd::strings::settings::settings_window::show_the_endpoint_field_s3()}};
 const auto key=path.section('/',-1);


 if(objectName.startsWith("proton"))return descriptions.value(objectName);
 if(s3Help.contains(key))return s3Help.value(key);
 if(numberHelp.contains(key))return numberHelp.value(key);
 if(path.startsWith("/naming/")&&key.endsWith("Template")){const auto tokens=QStringLiteral("{name}, {ext}, {yyyy}, {MM}, {dd}, {HH}, {mm}, {ss}, {uuid}"),ext=QStringLiteral("{ext}");return objectName=="fileTemplate"?putgd::strings::settings::settings_window::template_help_files(tokens,ext):objectName=="captureTemplate"?putgd::strings::settings::settings_window::template_help_captures(tokens,ext):objectName=="imageTemplate"?putgd::strings::settings::settings_window::template_help_images(tokens,ext):putgd::strings::settings::settings_window::template_help_text(tokens,ext);}
 if(objectName=="credentialMode")return descriptions.value(objectName);
 return descriptions.value(key,descriptions.value(objectName));
}
QStringList s3Regions(){
 // Offline suggestions from the AWS S3 regional endpoint table, checked 2026-10-08.
 return {"us-east-1","us-east-2","us-west-1","us-west-2","af-south-1","ap-east-1","ap-east-2","ap-south-1","ap-south-2","ap-southeast-1","ap-southeast-2","ap-southeast-3","ap-southeast-4","ap-southeast-5","ap-southeast-6","ap-southeast-7","ap-northeast-1","ap-northeast-2","ap-northeast-3","ca-central-1","ca-west-1","eu-central-1","eu-central-2","eu-west-1","eu-west-2","eu-west-3","eu-south-1","eu-south-2","eu-north-1","il-central-1","mx-central-1","me-south-1","me-central-1","sa-east-1","us-gov-east-1","us-gov-west-1"};
}
}
namespace PreferenceRows {
// The painter uses fractional advances; reserve the rounding pixel before wrapping.
QStringList destinationStateLines(const QString& state,int width){QStringList escaped;for(const auto& fact:state.split(" · ",Qt::SkipEmptyParts))escaped.append(fact.toHtmlEscaped());QTextDocument text;text.setHtml(Ui::separatedLines(escaped,Ui::font(Ui::Type::metadata),qMax(0,width-1)));return text.toPlainText().split('\n');}
QLabel* caption(const QString& text){auto* label=Ui::label(text,"secondary");label->setProperty("uiStatus",true);label->setWordWrap(true);return label;}
QFormLayout* card(QVBoxLayout* page,const QString& heading,const QString& description,bool headingInside){
 auto* card=new Ui::Surface("surface");card->setProperty("preferenceCard",true);auto* box=new QVBoxLayout(card);box->setSizeConstraint(QLayout::SetMinimumSize);box->setContentsMargins(0,0,0,0);box->setSpacing(0);auto* section=new FormRow;section->setProperty("preferenceSection",true);section->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Minimum);auto* column=new QVBoxLayout(section);column->setSizeConstraint(QLayout::SetMinimumSize);column->setContentsMargins(0,0,0,0);column->setSpacing(space(Space::s));{auto* title=Ui::label(heading,"sectionTitle");title->setProperty("preferenceHeading",true);addPreferenceWidget(column,title);}if(!description.isEmpty()){auto* text=caption(description);text->setProperty("preferenceCaption",true);column->addWidget(text);}
 if(headingInside){column->setContentsMargins(space(Space::l),space(Space::l),space(Space::l),space(Space::s));box->addWidget(section);addPreferenceWidget(page,card);}else{addPreferenceWidget(column,card);page->addWidget(section);card->setProperty("preferenceSectionContainer",QVariant::fromValue(static_cast<QObject*>(section)));}
 auto* form=new PreferenceForm;Ui::styleForm(form);form->setContentsMargins(0,0,0,0);box->addLayout(form);return form;
}
QWidget* sectionFor(QFormLayout* form){auto* card=form->parentWidget();auto* section=card->property("preferenceSectionContainer").value<QObject*>();return section?static_cast<QWidget*>(section):card;}
QWidget* rowFor(QWidget* field){auto* row=field->property("preferenceRowContainer").value<QObject*>();return row?static_cast<QWidget*>(row):field;}
QWidget* labelFor(QFormLayout* form,QWidget* row){if(auto* label=form->labelForField(row))return label;return qobject_cast<QWidget*>(row->property("preferenceLabel").value<QObject*>());}

QWidget* action(QFormLayout* form,const QString& heading,const QString& hint,QWidget* control){
 auto* row=new FormRow;auto* column=new QVBoxLayout(row);column->setContentsMargins(0,0,0,0);auto* line=new QHBoxLayout;line->setSpacing(space(Space::l));auto* captions=new QVBoxLayout;captions->setSpacing(space(Space::xs));captions->setAlignment(Qt::AlignVCenter);auto* label=Ui::label(heading,"body");label->setWordWrap(true);captions->addWidget(label);if(!hint.isEmpty())captions->addWidget(caption(hint));line->addLayout(captions,1);line->addWidget(control,0,Qt::AlignRight|Qt::AlignVCenter);column->addLayout(line);row->setProperty("preferenceLabel",QVariant::fromValue(static_cast<QObject*>(label)));form->addRow(row);return row;
}
QWidget* disclosure(QFormLayout* form,const QString& heading,QLabel* summary,QToolButton* toggle,bool inlineSummary,QToolButton* help){
 // The toggle keeps its accessible name once its text is cleared.
 if(toggle->accessibleName().isEmpty())toggle->setAccessibleName(heading);
 auto* row=action(form,heading,{},toggle);auto* line=qobject_cast<QHBoxLayout*>(row->layout()->itemAt(0)->layout());auto* captions=qobject_cast<QVBoxLayout*>(line->itemAt(0)->layout());
 // The heading wraps only when the row is too narrow, with its help beside the first line.
 if(help){auto* title=captions->itemAt(0)->widget();captions->removeWidget(title);captions->insertWidget(0,new PreferenceCheckCaption(title,help));row->setProperty("inlineHelpRow",false);}
 if(summary){if(inlineSummary){summary->setAlignment(Qt::AlignRight|Qt::AlignVCenter);line->insertWidget(1,summary,0,Qt::AlignRight|Qt::AlignVCenter);}else captions->addWidget(summary);}
 toggle->setText({});toggle->setProperty("uiFlush",true);toggle->setProperty("uiRowFocus",true);toggle->setFixedSize(Ui::scaled(14),Ui::scaled(Ui::Metric::control));
 // A completed left click anywhere on the row toggles it, except on its help button or the help
 // text that button opens (added to the row later, so it is checked by position).
 class Click final:public QObject{public:Click(QWidget* row,QToolButton* toggle,QToolButton* help):QObject(row),row_(row),toggle_(toggle),help_(help){row->installEventFilter(this);toggle->installEventFilter(this);for(auto* label:row->findChildren<QLabel*>())label->installEventFilter(this);}
 private:bool pressed_=false;QPoint press_;
 protected:bool eventFilter(QObject* watched,QEvent* event)override{
  if(watched==toggle_){if(event->type()==QEvent::FocusIn||event->type()==QEvent::FocusOut)row_->update();return false;}
  if(watched==row_&&event->type()==QEvent::Paint){if(toggle_->hasFocus()&&Ui::keyboardFocus(toggle_)){QPainter painter(row_);painter.setRenderHint(QPainter::Antialiasing);Ui::paintRoundedBox(&painter,QRectF(row_->rect()).adjusted(1,1,-1,-1),{},Theme::current().accent,Ui::Metric::containerRadius);}return false;}
  if(event->type()==QEvent::UngrabMouse||event->type()==QEvent::Hide)pressed_=false;
  if((event->type()!=QEvent::MouseButtonPress&&event->type()!=QEvent::MouseButtonRelease)||static_cast<QMouseEvent*>(event)->button()!=Qt::LeftButton||!toggle_->isEnabled())return false;
  auto* source=qobject_cast<QWidget*>(watched);const auto at=source->mapTo(row_,static_cast<QMouseEvent*>(event)->position().toPoint());
  for(auto* hit=row_->childAt(at);hit&&hit!=row_;hit=hit->parentWidget())if(hit==help_||(help_&&hit->objectName()==toggle_->objectName()+"HelpText"))return false;
  // A completed click: pressed on the row and released on it without dragging.
  if(event->type()==QEvent::MouseButtonPress){pressed_=true;press_=at;return true;}
  const bool click=std::exchange(pressed_,false)&&row_->rect().contains(at)&&(at-press_).manhattanLength()<=QApplication::startDragDistance();if(click)toggle_->click();return click;}
 QWidget* row_;QToolButton* toggle_;QToolButton* help_;};new Click(row,toggle,help);return row;
}
QWidget* radio(QRadioButton* radio,const QString& explanation,const QString& detail){auto* row=new FormRow;row->setProperty("inlineHelpRow",true);auto* column=new QVBoxLayout(row);column->setContentsMargins(0,0,0,0);column->setSpacing(space(Space::s));auto* box=new QHBoxLayout;box->setSpacing(space(Space::m));auto* text=new QVBoxLayout;text->setSpacing(space(Space::xs));text->setAlignment(Qt::AlignTop);auto* heading=new QHBoxLayout;heading->setSpacing(space(Space::xs));auto* title=Ui::label(radio->text(),"body");title->setBuddy(radio);title->setWordWrap(true);heading->addWidget(title,0,Qt::AlignTop);auto* help=detail.isEmpty()?nullptr:Ui::helpButton(radio->text(),detail,radio,row);if(help){help->setFixedHeight(Ui::scaled(Ui::Type::bodyLine));help->setProperty("uiIconRaise",1);heading->addWidget(help,0,Qt::AlignTop);}radio->setAccessibleDescription(explanation+(detail.isEmpty()?QString{}:" "+detail));heading->addStretch(1);if(help)text->addLayout(heading);else{heading->removeWidget(title);delete heading;text->addWidget(title,0,Qt::AlignTop);}text->addWidget(new PreferenceCaption(explanation));box->addLayout(text,1);box->insertWidget(0,radio,0,Qt::AlignTop);radio->setContentsMargins(0,qMax(0,(QFontMetrics(Ui::font(Ui::Type::body)).height()-Ui::scaled(18))/2),0,0);column->addLayout(box);radio->setFixedWidth(Ui::scaled(24));radio->setAccessibleName(radio->text());if(help)QObject::connect(help,&QToolButton::toggled,row,[row,radio,column,text]{if(auto* note=row->findChild<QLabel*>(radio->objectName()+"HelpText")){column->removeWidget(note);text->addWidget(note);note->setProperty("uiStatus",true);Ui::role(note,"secondary");}});
 class Click final:public QObject{public:Click(QWidget* row,QRadioButton* radio,QToolButton* help):QObject(row),row_(row),radio_(radio),help_(help){row->installEventFilter(this);for(auto* label:row->findChildren<QLabel*>())label->installEventFilter(this);}protected:bool eventFilter(QObject* watched,QEvent* event)override{if(event->type()!=QEvent::MouseButtonPress&&event->type()!=QEvent::MouseButtonRelease)return false;auto* mouse=static_cast<QMouseEvent*>(event);if(mouse->button()!=Qt::LeftButton||!radio_->isEnabled())return false;auto* target=qobject_cast<QWidget*>(watched);const auto at=target->mapTo(row_,mouse->position().toPoint());if(help_&&help_->geometry().contains(at))return false;if(event->type()==QEvent::MouseButtonPress){pressed_=true;return true;}if(!std::exchange(pressed_,false))return false;if(target->rect().contains(mouse->position().toPoint())){radio_->setFocus(Qt::MouseFocusReason);radio_->click();}return true;}private:QWidget* row_;QRadioButton* radio_;QToolButton* help_;bool pressed_=false;};new Click(row,radio,help);return row;}
void box(QFormLayout* form){boxPreferenceRows(form);}
void alignChoices(QWidget* family,bool reserveHelp){
 class Family final:public QObject {
 public:
  explicit Family(QWidget* root,bool reserveHelp):QObject(root),root_(root),reserveHelp_(reserveHelp){if(reserveHelp_)root_->installEventFilter(this);for(auto* combo:root->findChildren<QComboBox*>())if(combo->property("preferenceChoice").toBool()){combo->installEventFilter(this);connect(combo->model(),&QAbstractItemModel::dataChanged,this,[this]{schedule();});connect(combo->model(),&QAbstractItemModel::rowsInserted,this,[this]{schedule();});connect(combo->model(),&QAbstractItemModel::rowsRemoved,this,[this]{schedule();});connect(combo->model(),&QAbstractItemModel::modelReset,this,[this]{schedule();});}for(auto* field:root->findChildren<QWidget*>())if(field->property("preferenceChoiceValue").toBool()||field->property("preferenceInlineValue").toBool()){auto* row=field->parentWidget();row->installEventFilter(this);if(auto* caption=row->property("preferenceLabel").value<QObject*>())caption->installEventFilter(this);
    // A preset row's own field or Reset appearing changes whether its choice is capped.
    if(field->property("preferenceChoiceValue").toBool()){for(auto* edit:field->findChildren<QLineEdit*>())if(!qobject_cast<QComboBox*>(edit->parentWidget()))edit->installEventFilter(this);for(auto* button:field->findChildren<QAbstractButton*>())button->installEventFilter(this);}if(field->property("preferenceShortcutValue").toBool())for(auto* edit:field->findChildren<QLineEdit*>())connect(edit,&QLineEdit::textChanged,this,[this]{schedule();});}
   for(auto* widget:root->findChildren<QWidget*>())if(auto* editor=dynamic_cast<ShortcutEditor*>(widget))editor->setPromptChanged([guard=QPointer<Family>(this)]{if(guard)guard->schedule();});
   schedule();}
 protected:
  // Model/text/prompt changes plus font, visibility and size events cover the sizing inputs.
  // LayoutRequest is also produced by apply itself, so observing it feeds the next pass forever.
  bool eventFilter(QObject*,QEvent* e)override{if(e->type()==QEvent::FontChange||e->type()==QEvent::Show||e->type()==QEvent::Hide||e->type()==QEvent::Resize)schedule();return false;}
 private:
  void schedule(){if(pending_)return;pending_=true;QTimer::singleShot(0,this,[this]{pending_=false;int captionWidth=0,shortcutWidth=0,helpWidth=0;
   const auto values=root_->findChildren<QWidget*>();
   // Only captions that sit in the label column measure it: checkbox rows and hotkeys don't use it.
   const auto inGutter=[](QWidget* row){for(auto* child:row->findChildren<QWidget*>(Qt::FindDirectChildrenOnly))if((child->property("preferenceChoiceValue").toBool()||child->property("preferenceInlineValue").toBool())&&!child->property("preferenceShortcutValue").toBool())return true;return false;};
   for(auto* row:values)if(auto* caption=qobject_cast<QWidget*>(row->property("preferenceLabel").value<QObject*>());caption&&row->property("preferenceRow").toBool()&&inGutter(row)&&(!reserveHelp_||row->property("preferenceCaption").isValid())){if(reserveHelp_){const QFontMetrics metrics(Ui::font());if(row->property("preferenceCaption").isValid())captionWidth=qMax(captionWidth,metrics.horizontalAdvance(row->property("preferenceCaption").toString()));else if(auto* text=qobject_cast<QLabel*>(caption))captionWidth=qMax(captionWidth,metrics.horizontalAdvance(text->text()));else for(auto* text:caption->findChildren<QLabel*>())captionWidth=qMax(captionWidth,metrics.horizontalAdvance(text->text()));}else{captionWidth=qMax(captionWidth,caption->sizeHint().width());if(auto* text=qobject_cast<QLabel*>(caption))captionWidth=qMax(captionWidth,text->fontMetrics().horizontalAdvance(text->text()));}for(auto* help:caption->findChildren<QToolButton*>())helpWidth=qMax(helpWidth,help->width()+space(Space::xs));}
   for(auto* value:values)if(value->property("preferenceShortcutValue").toBool())for(auto* edit:value->findChildren<QLineEdit*>()){auto* keycap=edit->parentWidget()->layout();const auto margins=keycap->contentsMargins();shortcutWidth=qMax(shortcutWidth,edit->fontMetrics().horizontalAdvance(edit->text().isEmpty()?edit->placeholderText():edit->text())+margins.left()+margins.right()+keycap->spacing()+Ui::scaled(24)+space(Space::xs));}
   // A card stays inline when every row fits: free text needs scaled(280), a fixed choice only its widest option.
   // The label column follows the text size where the rows have room for it beside a full value,
   // and keeps 220 px where they don't, so a narrow window at large text keeps its choices whole.
   int narrowest=std::numeric_limits<int>::max();for(auto* value:values)if((value->property("preferenceInlineValue").toBool()||value->property("preferenceChoiceValue").toBool())&&!value->property("preferenceShortcutValue").toBool()&&value->isVisibleTo(root_)){auto* field=value->parentWidget();const auto margins=field->layout()->contentsMargins();narrowest=qMin(narrowest,field->width()-margins.left()-margins.right());}
   const int gutterCap=narrowest==std::numeric_limits<int>::max()?Ui::Metric::labelGutter:qMax(Ui::Metric::labelGutter,qMin(Ui::scaled(Ui::Metric::labelGutter),narrowest-Ui::scaled(400)));
   const int gutter=qMin(gutterCap,qMax(0,captionWidth-(reserveHelp_?0:helpWidth)))+helpWidth+space(Space::l);QHash<QWidget*,bool> cardStacked;const auto cardFor=[](QWidget* value){for(auto* owner=value->parentWidget();owner;owner=owner->parentWidget())if(owner->property("preferenceCard").toBool())return owner;return static_cast<QWidget*>(nullptr);};for(auto* value:values)if(value->property("preferenceInlineValue").toBool()||value->property("preferenceChoiceValue").toBool()){auto* field=value->parentWidget();auto* card=cardFor(value);const auto margins=field->layout()->contentsMargins();const int room=field->width()-margins.left()-margins.right();const auto combos=value->findChildren<QComboBox*>();const bool fixedChoice=value->property("preferenceChoiceValue").toBool()&&!combos.isEmpty()&&std::none_of(combos.cbegin(),combos.cend(),[](auto* combo){return combo->isEditable();})&&value->findChildren<QLineEdit*>().isEmpty();const int need=qMax(value->minimumSizeHint().width(),fixedChoice?qMin(Ui::scaled(280),value->sizeHint().width()):Ui::scaled(280));if(value->isVisibleTo(root_))cardStacked[card]|=room<gutter+need;}
   for(auto* value:values)if(value->property("preferenceInlineValue").toBool()||value->property("preferenceChoiceValue").toBool()){const bool compact=value->property("preferenceShortcutValue").toBool();const int measured=compact?shortcutWidth:Ui::scaled(280);auto* row=static_cast<PreferenceChoiceRow*>(value->property("preferenceChoiceSizer").value<QObject*>());const bool created=!row;if(!row){auto* field=value->parentWidget();auto* line=qobject_cast<QBoxLayout*>(field->layout()->itemAt(0)->layout());if(!line)continue;row=new PreferenceChoiceRow(value,field,line,measured,gutter,compact);value->setProperty("preferenceChoiceSizer",QVariant::fromValue(static_cast<QObject*>(row)));}
    // On Settings pages a fixed choice (non-editable dropdowns only, nothing else shown beside them) is
    // as wide as its longest option, at least 320 px: Ui::alignChoices sizes a dropdown that isn't
    // full width from its formWidth, left at the label column, while hints under it keep the row.
    // Destinations keeps its full-width fields.
    {const auto combos=value->findChildren<QComboBox*>();const auto edits=value->findChildren<QLineEdit*>();const auto buttons=value->findChildren<QAbstractButton*>();const auto shown=[value](QWidget* w){return w->isVisibleTo(value)&&!qobject_cast<QComboBox*>(w->parentWidget());};
     const bool fixed=!reserveHelp_&&!compact&&value->property("preferenceChoiceValue").toBool()&&!combos.isEmpty()&&std::none_of(edits.cbegin(),edits.cend(),shown)&&std::none_of(buttons.cbegin(),buttons.cend(),shown)&&std::none_of(combos.cbegin(),combos.cend(),[](auto* combo){return combo->isEditable();});
     for(auto* combo:combos){int width=0;if(fixed){int longest=0;for(int i=0;i<combo->count();++i)longest=qMax(longest,combo->fontMetrics().horizontalAdvance(combo->itemText(i)));width=qMax(320,qCeil((longest+Ui::scaled(Ui::Metric::splitZone)+2*space(Space::m))*320.0/Ui::scaled(320)));}
      if(combo->property("formWidth").toInt()!=width||combo->property("uiFullWidth").toBool()==fixed){combo->setProperty("formWidth",width>0?QVariant(width):QVariant());combo->setProperty("uiFullWidth",!fixed);combo->updateGeometry();QCoreApplication::postEvent(combo,new QEvent(QEvent::LayoutRequest));
       // In a line with fields that show only sometimes (a custom count, Reset), it stays at the start.
       auto layouts=value->findChildren<QLayout*>();if(value->layout())layouts.append(value->layout());for(auto* line:layouts)if(line->indexOf(combo)>=0)line->setAlignment(combo,fixed?Qt::AlignLeft|Qt::AlignVCenter:Qt::Alignment{});}}}
        row->setWidths(measured,gutter,cardStacked.value(cardFor(value)));if(reserveHelp_&&created)value->parentWidget()->layout()->activate();}
   // Rows that stack or unstack change the sections' heights for a reason the user didn't cause
   // (a resize from a narrow window settling): let two-column pages choose their split again.
   // Only a card that was shown before and stacks differently now counts; a card a disclosure
   // reveals doesn't, so opening one never moves a section.
   // Only that card's own page chooses again.
   QSet<QWidget*> restacked;for(auto it=cardStacked.cbegin();it!=cardStacked.cend();++it)if(it.key()&&lastStacked_.contains(it.key())&&lastStacked_.value(it.key())!=it.value())for(auto* page=it.key()->parentWidget();page;page=page->parentWidget())if(qobject_cast<QScrollArea*>(page)){restacked.insert(page);break;}
   for(auto it=cardStacked.cbegin();it!=cardStacked.cend();++it)lastStacked_[it.key()]=it.value();
   for(auto* page:std::as_const(restacked))for(auto* owner:page->findChildren<QWidget*>())if(auto* flow=dynamic_cast<Ui::CardColumns*>(owner->layout()))flow->resetSplit();});}
  QWidget* root_;bool reserveHelp_;bool pending_=false;QHash<QWidget*,bool> lastStacked_;
 };
 new Family(family,reserveHelp);
}
}
SettingsWindow::SettingsWindow(UiSession& settings,QWidget* parent):RetainedWindow(parent),settings_(settings) {
 setObjectName("settingsPanel");Ui::apply(*qApp);
 // Since 2026-10-26 a sidebar names the categories; the pages stay one QTabWidget
 // (its tab bar hidden). #2151: each page has a stable ASCII key (pageKeys()), held in the
 // page widget's kPageKey property and its object-name suffix; callers find pages by key, never by index or text.
 auto* outer=new QHBoxLayout(this);outer->setContentsMargins(0,0,0,0);outer->setSpacing(0);
 auto* rail=new Ui::Surface("surface",Qt::RightEdge,this);rail->setObjectName("settingsRail");settingsRail_=rail;auto* railBox=new QVBoxLayout(rail);railBox->setContentsMargins(space(Space::l),space(Space::l),space(Space::l),space(Space::l));railBox->setSpacing(space(Space::m));
 // No title: the header navigation already names the page.
 
 auto* navigation=new QListWidget(rail);settingsNavigation_=navigation;navigation->setObjectName("settingsNavigation");navigation->setAccessibleName(putgd::strings::settings::settings_window::settings_categories());navigation->setFrameShape(QFrame::NoFrame);navigation->setItemDelegate(new Ui::NavigationDelegate(navigation));navigation->setMouseTracking(true);navigation->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);navigation->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);navigation->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);navigation->setResizeMode(QListView::Adjust);
 // Rows by key; a name too wide at large text wraps rather than eliding or widening the rail.
 const QHash<QString,QString> glyphs{{"General","preferences"},{"Capture","region"},{"Output","save"},{"Shorteners","open-external"},{"Text","redact"},{"Shortcuts","shortcuts"},{"Advanced","settings"},{"Errors","alert"}};
 for(const auto& key:pageKeys()){auto* item=new QListWidgetItem(Ui::icon(glyphs.value(key)),pageName(key),navigation);item->setData(Qt::UserRole,key);item->setData(Ui::NavigationDelegate::WrapLabelRole,true);}
 // The list takes the rail's height and scrolls when it can't fit (as History's sidebar
 // does), so the window's minimum height never grows with the rows.
 navigation->setMinimumHeight(Ui::scaled(Ui::Metric::navRow)+4);navigation->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Ignored);Ui::transparentView(navigation);railBox->addWidget(navigation,1);outer->addWidget(rail);
 auto* content=new QWidget(this);outer->addWidget(content,1);auto* layout=new QVBoxLayout(content);layout->setContentsMargins(0,0,0,0);layout->setSpacing(0);
 tabs_=Ui::wheelSafe<QTabWidget>(this);tabs_->setObjectName("settingsTabs");tabs_->setAccessibleName(putgd::strings::settings::settings_window::settings_categories());tabs_->tabBar()->hide();// The rail chooses pages: the hidden tab bar (the tab widget's focus proxy) must not take Tab, or Tab never leaves the rail.
 tabs_->tabBar()->setFocusPolicy(Qt::NoFocus);tabs_->setFocusPolicy(Qt::NoFocus);tabs_->setDocumentMode(true);layout->addWidget(tabs_,1);
 connect(navigation,&QListWidget::currentRowChanged,tabs_,[this](int row){if(row>=0)tabs_->setCurrentIndex(row);});connect(tabs_,&QTabWidget::currentChanged,this,[this](int index){clearCompletedFeedback();if(pageKeyAt(index)==QLatin1String("Text"))maybeRecheckOrtOnTextPage();});connect(tabs_,&QTabWidget::currentChanged,navigation,[navigation](int index){const QSignalBlocker block(navigation);navigation->setCurrentRow(index);});
 // Hidden on purpose (CompactPageHeading); kept true for agents and accessibility.
 const QHash<QString,QString> pageIntros{{"Shorteners",strings::settings::shorteners::intro()},{"General",putgd::strings::settings::settings_window::startup_notifications_appearance_updates()},{"Capture",putgd::strings::settings::settings_window::region_selection_capture_delay_scrolling()},{"Output",putgd::strings::settings::settings_window::where_captures_go_sharing_local()},{"Text",putgd::strings::settings::settings_window::text_recognition_languages_your_redaction()},{"Shortcuts",putgd::strings::settings::settings_window::global_shortcuts_captures_uploads()},{"Advanced",putgd::strings::settings::settings_window::limits_history_retention_diagnostics_configuration()}};
 // Pages keep their keys in object names (settingsPageHeadingShortcuts, settingsPageHeadingOutput)
 // and in the hidden tab bar's text, so "&" never reaches either; only the visible heading and rail name differ.
 QHash<QString,QHBoxLayout*> pageTitles;
 auto scrollPage=[&](const QString& title){auto* body=new Ui::Surface("preferencePage");auto* box=new QVBoxLayout(body);box->setContentsMargins(space(Space::xxl),qMin(Ui::pageHeaderTop(),space(Space::l)),space(Space::xxl),space(Space::xl));box->setSpacing(space(Space::xxl));box->setAlignment(Qt::AlignTop);auto* header=new QWidget(body);header->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Maximum);auto* headerBox=new QVBoxLayout(header);headerBox->setContentsMargins(0,0,0,0);headerBox->setSpacing(space(Space::s));auto* heading=new QLabel(pageName(title),header);Ui::role(heading,"title");heading->setMinimumHeight(Ui::scaled(Ui::Metric::control));heading->setAlignment(Qt::AlignLeft|Qt::AlignVCenter);auto* titleRow=pageTitles[title]=new QHBoxLayout;titleRow->setContentsMargins(0,0,0,0);titleRow->setSpacing(space(Space::l));titleRow->addWidget(heading,1,Qt::AlignVCenter);headerBox->addLayout(titleRow);auto* intro=new QLabel(pageIntros.value(title),header);intro->setWordWrap(true);Ui::role(intro,"muted");headerBox->addWidget(intro);addPreferenceWidget(box,header);auto* scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setFrameShape(QFrame::NoFrame);scroll->setWidget(body);heading->setObjectName("settingsPageHeading"+title);intro->setObjectName("settingsPageDescription"+title);new CompactPageHeading(scroll,heading,intro,false,title=="Shortcuts"?space(Space::s):-1);Ui::responsiveColumns(titleRow,scroll->viewport(),400);scroll->setProperty(kPageKey,title);tabs_->addTab(scroll,title);return box;};
 auto* general=scrollPage("General");auto* capture=scrollPage("Capture");auto* output=scrollPage("Output");auto* shortenersPage=scrollPage("Shorteners");auto* textPage=scrollPage("Text");auto* shortcutsPage=scrollPage("Shortcuts");auto* advancedPage=scrollPage("Advanced");
 // #1753: the Error log, a page of its own after Advanced.
 errorLogPage_=new ErrorLogPage(settings_,this);errorLogPage_->setProperty(kPageKey,QStringLiteral("Errors"));tabs_->addTab(errorLogPage_,"Errors");
 const auto preferencePages={general,capture,output,shortenersPage,textPage,shortcutsPage,advancedPage};
 connect(errorLogPage_,&ErrorLogPage::destinationRequested,this,&SettingsWindow::destinationSettingsRequested);
 connect(errorLogPage_,&ErrorLogPage::historyRequested,this,&SettingsWindow::historyItemRequested);
 connect(errorLogPage_,&ErrorLogPage::unresolvedChanged,navigation,[navigation](int open){QListWidgetItem* item=nullptr;for(int row=0;row<navigation->count()&&!item;++row)if(navigation->item(row)->data(Qt::UserRole)=="Errors")item=navigation->item(row);if(!item)return;item->setData(Ui::NavigationDelegate::TrailingRole,open>0?QString::number(open):QString{});item->setData(Qt::AccessibleDescriptionRole,open>0?putgd::strings::settings::settings_window::open_open(open):QString{});});
 // The rail counts open problems from the first snapshot, before the page has loaded.
 if(const int open=settings_.errorLog()["unresolved"].toInt();open>0)emit errorLogPage_->unresolvedChanged(open);
 navigation->setCurrentRow(0);
 QList<QFormLayout*> preferenceForms;
 auto section=[&](QVBoxLayout* box,const QString& heading,const QString& description=QString{}){if(box==general||box==capture||box==output||box==shortenersPage||box==textPage||box==advancedPage){auto* form=PreferenceRows::card(box,heading,description);preferenceForms.append(form);return form;}auto* card=Ui::card(heading,description,this);card->layout()->setSizeConstraint(QLayout::SetMinimumSize);box->addWidget(card);auto* form=new QFormLayout;Ui::styleForm(form);qobject_cast<QVBoxLayout*>(card->layout())->addLayout(form);return form;};
 auto bind=[&](QWidget* widget,const QString& path){widget->setProperty("configPath",path);};
 auto setting=[&](QFormLayout* form,const QString& label,QWidget* control,const QString& path,const QString& hint=QString{},const QString& unit=QString{}){
  if(!qobject_cast<QCheckBox*>(control))control->setAccessibleName(label);if(qobject_cast<QLineEdit*>(control)||qobject_cast<QComboBox*>(control)||qobject_cast<QAbstractSpinBox*>(control))control->setMinimumHeight(Ui::scaled(Ui::Metric::control));if(qobject_cast<QLineEdit*>(control))control->setMaximumWidth(Ui::scaled(480));if(qobject_cast<QAbstractSpinBox*>(control))control->setMaximumWidth(qMax(Ui::scaled(120),control->minimumSizeHint().width()));bind(control,path);const bool separateHints=form->property("separateFieldHints").toBool();QLabel* fieldHint=nullptr;auto* wrapper=new FormRow;wrapper->setProperty("preferenceCaption",label);wrapper->setProperty("visualRole","settingRow");auto* column=new QVBoxLayout(wrapper);column->setSizeConstraint(QLayout::SetMinimumSize);column->setContentsMargins(0,0,0,separateHints?space(Space::s):0);column->setSpacing(space(Space::xs));auto* row=new QHBoxLayout;row->setContentsMargins(0,0,0,0);row->setSpacing(space(Space::s));if(unit.isEmpty()){row->addWidget(control,1);if(qobject_cast<QLineEdit*>(control))row->setAlignment(control,Qt::AlignLeft|Qt::AlignVCenter);}
  else{auto* unitField=new QWidget;auto* unitLayout=new QHBoxLayout(unitField);unitLayout->setContentsMargins(0,0,0,0);unitLayout->setSpacing(0);control->setProperty("hasUnit",true);unitLayout->addWidget(control,1);auto* suffix=new QLabel(unit);suffix->setProperty("visualRole","unitSuffix");unitLayout->addWidget(suffix);row->addWidget(unitField,1);}
  row->addStrut(Ui::scaled(Ui::Metric::control));column->addLayout(row);auto* error=new QLabel;error->setWordWrap(true);error->setObjectName(control->objectName()+"Error");error->setProperty("visualRole","error");error->hide();column->addWidget(error);errors_[control]=error;
  if(!hint.isEmpty()){QLabel* text=control->objectName()=="s3Bucket"?new Ui::ElidedLabel:new QLabel; text->setText(hint);if(auto* elided=qobject_cast<Ui::ElidedLabel*>(text))elided->setElideMode(Qt::ElideMiddle);text->setObjectName(control->objectName()+"Hint");text->setWordWrap(control->objectName()!="s3Bucket");Ui::role(text,"meta");if(separateHints){fieldHint=text;text->setProperty("separateFieldHint",true);text->setContentsMargins(0,0,0,space(Space::s));column->setContentsMargins(0,0,0,0);}else{column->addWidget(text);text->ensurePolished();text->show();wrapper->setMinimumHeight(control->minimumHeight()+space(Space::xs)+text->minimumSizeHint().height());}}
  const auto help=settingHelp(path,control->objectName());const bool advancedRoutine=tabs_->widget(pageIndex("Advanced"))->isAncestorOf(form->parentWidget())&&path.section('/',-1)!="historyRetentionDays"&&control->objectName()!="debugLogging";const bool routine=(path.startsWith("/naming/")&&path.endsWith("Template"))||advancedRoutine||QStringList{"maxFileBytes","maxBatchBytes","maxFiles","pendingOperations","imageBytes","imagePixels","clipboardTextBytes","concurrentUploads"}.contains(path.section('/',-1));if(auto* check=qobject_cast<QCheckBox*>(control)){
   form->addRow(wrapper);check->setAccessibleName(check->text());if(!help.isEmpty()&&!routine&&control->objectName()!="debugLogging")row->addWidget(Ui::helpButton(check->text(),help,control,wrapper),0,Qt::AlignLeft);check->setAccessibleDescription(help.isEmpty()?hint:help+(hint.isEmpty()?QString{}:" "+hint));check->setProperty("settingDescription",check->accessibleDescription());row->setStretchFactor(check,0);row->addStretch(1);
  }else form->addRow(Ui::settingLabel(label,routine?QString{}:help,control,this),wrapper);if(routine){control->setToolTip(help);control->setAccessibleDescription(help);control->setProperty("settingDescription",help);}if(help.isEmpty()){const auto description=qobject_cast<QCheckBox*>(control)?label+(hint.isEmpty()?QString{}:". "+hint):hint;control->setAccessibleDescription(description);control->setProperty("settingDescription",description);}if(fieldHint)form->addRow(static_cast<QWidget*>(nullptr),fieldHint);return wrapper;
 };
 auto* savedShorteners=section(shortenersPage,strings::settings::shorteners::saved(),strings::settings::shorteners::intro());
 auto* shortenerForm=section(shortenersPage,strings::settings::shorteners::edit());
 shortenersPanel_=new ShortenersPanel(settings_,
  [this](const QJsonArray& defs,const QString& removed,std::function<void(Result)> done){saveShorteners(defs,removed,std::move(done));},
  savedShorteners,shortenerForm,[&](QFormLayout* form,const QString& label,QWidget* control,const QString& hint){return setting(form,label,control,{},hint);},this);
 auto* clipboardChoice=choices(this,"clipboardShortener",{});
 auto* clipboardForm=section(shortenersPage,Settings::actionLabel(Settings::shortenActionName()));
 setting(clipboardForm,strings::settings::shorteners::clipboard(),clipboardChoice,{},strings::settings::shorteners::clipboard_hint());
 const auto refreshClipboard=[this,clipboardChoice]{
  const QSignalBlocker block(clipboardChoice);
  clipboardChoice->clear();clipboardChoice->addItem(strings::settings::shorteners::none(),QString{});
  const auto document=settings_.document();
  for(const auto& value:document["shorteners"].toArray()){
   const auto def=value.toObject();clipboardChoice->addItem(def["label"].toString(),def["id"].toString());
  }
  clipboardChoice->setCurrentIndex(qMax(0,clipboardChoice->findData(document["clipboardShortener"].toString())));
  clipboardChoice->setEnabled(clipboardChoice->count()>1);
 };
 refreshClipboard();
 connect(&settings_,&UiSession::accepted,clipboardChoice,refreshClipboard);
 connect(clipboardChoice,&QComboBox::activated,this,[this,clipboardChoice,refreshClipboard]{
  clipboardChoice->setEnabled(false);
  saveShorteners(settings_.document()["shorteners"].toArray(),{},[this,refreshClipboard](Result result){
   refreshClipboard();if(result.error)status(result.error);
  },clipboardChoice->currentData().toString());
 });
 auto* preferences=section(general,putgd::strings::settings::settings_window::startup_notifications());
 login_=new PreferenceCheck(putgd::strings::settings::settings_window::launch_at_login());login_->setObjectName("launchAtLogin");setting(preferences,putgd::strings::settings::settings_window::startup(),login_,"/preferences/launchAtLogin");
 unlockAtStartup_=new PreferenceCheck(putgd::strings::settings::settings_window::unlock_saved_credentials_when_put());unlockAtStartup_->setObjectName("unlockCredentialsAtStartup");setting(preferences,putgd::strings::settings::settings_window::credentials_card(),unlockAtStartup_,"/preferences/unlockCredentialsAtStartup");
 notifications_=new PreferenceCheck(putgd::strings::settings::settings_window::show_desktop_notifications());notifications_->setObjectName("notifications");setting(preferences,putgd::strings::settings::settings_window::notifications(),notifications_,"/preferences/notifications",{});
 {
  auto* save=Ui::label(strings::settings::settings_window::changes_save_automatically_when_valid(),"muted",this);
  save->setObjectName("settingsAutosaveHint");
  save->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Preferred);
  auto* row=pageTitles["General"];
  row->addWidget(save,0,Qt::AlignRight|Qt::AlignVCenter);
  Ui::responsiveColumns(row,row->parentWidget(),480);
 }
 auto* look=section(general,putgd::strings::settings::settings_window::appearance());
 appearance_=choices(this,"appearanceTheme",{});appearance_->addItem(putgd::strings::settings::settings_window::match_the_desktop(),"system");appearance_->addItem(putgd::strings::settings::settings_window::dark(),"dark");appearance_->addItem(putgd::strings::settings::settings_window::light(),"light");
 {
  // Keep the bound choice as the one source of truth for preview and autosave.
  bind(appearance_,"/preferences/appearance/theme");
  appearance_->hide();
  auto* cards=new QWidget;
  cards->setObjectName("appearanceChoices");
  cards->setAccessibleName(strings::settings::settings_window::theme());
  auto* grid=new QGridLayout(cards);grid->setContentsMargins(0,0,0,0);grid->setSpacing(space(Space::m));
  QList<SchemeCard*> list;
  for(int i=0;i<appearance_->count();++i){auto* card=new SchemeCard(appearance_,i,cards);list.append(card);grid->addWidget(card,0,i);grid->setColumnStretch(i,1);}
  // Keep all three theme cards on one row while their full labels fit; at narrow half-tile widths,
  // give "Match the desktop" its own top row above Dark and Light (or stack 1-per-row at high scale).
  class AppearanceCardsFit final:public QObject{
  public:
   AppearanceCardsFit(QWidget* host,QGridLayout* grid,QList<SchemeCard*> cards):QObject(host),host_(host),grid_(grid),cards_(std::move(cards)){host->installEventFilter(this);}
  protected:
   bool eventFilter(QObject*,QEvent* event)override{if(event->type()==QEvent::Resize||event->type()==QEvent::Show||event->type()==QEvent::FontChange)fit();return false;}
  private:
   void fit(){
    if(cards_.size()!=3)return;
    const int room=host_->width(),gap=grid_->horizontalSpacing();
    if(room<=0)return;
    const int widest=std::max({cards_[0]->fullLabelWidth(),cards_[1]->fullLabelWidth(),cards_[2]->fullLabelWidth()});
    const int pairWidest=std::max(cards_[1]->fullLabelWidth(),cards_[2]->fullLabelWidth());
    const int mode=3*widest+2*gap<=room?3:2*pairWidest+gap<=room?2:1;
    if(mode==mode_)return;
    mode_=mode;
    for(auto* card:cards_)grid_->removeWidget(card);
    for(int c=0;c<3;++c)grid_->setColumnStretch(c,0);
    if(mode==3){
     for(int i=0;i<3;++i){grid_->addWidget(cards_[i],0,i);grid_->setColumnStretch(i,1);}
    }else if(mode==2){
     grid_->addWidget(cards_[0],0,0,1,2);
     grid_->addWidget(cards_[1],1,0);
     grid_->addWidget(cards_[2],1,1);
     grid_->setColumnStretch(0,1);grid_->setColumnStretch(1,1);
    }else{
     for(int i=0;i<3;++i)grid_->addWidget(cards_[i],i,0);
     grid_->setColumnStretch(0,1);
    }
    host_->setProperty("cardColumns",mode);
    host_->updateGeometry();
    if(auto* parent=host_->parentWidget())parent->updateGeometry();
   }
   QWidget* host_;QGridLayout* grid_;QList<SchemeCard*> cards_;int mode_=3;
  };
  new AppearanceCardsFit(cards,grid,list);
  look->addRow(cards);
 }
 // "Upload with put.gd" in file managers (#1105). DEB and RPM install system-wide
 // entries that are always on; only the AppImage's per-user entries switch off.
 auto* fileManager=section(general,putgd::strings::settings::settings_window::file_manager(),putgd::strings::settings::settings_window::upload_with_put_gd_upload());
 fileManagerMenu_=new PreferenceCheck(putgd::strings::settings::settings_window::add_the_put_gd_upload());fileManagerMenu_->setObjectName("fileManagerMenu");
 const bool appImage=host::installationClass()=="appimage";
 setting(fileManager,putgd::strings::settings::settings_window::file_manager_menu(),fileManagerMenu_,"/preferences/fileManagerMenu",appImage?QString{}:putgd::strings::settings::settings_window::always_on_because_the_installed());
 fileManagerMenu_->setEnabled(appImage);
 fileManagerFolders_=choices(this,"fileManagerFolders",{});fileManagerFolders_->addItem(putgd::strings::settings::settings_window::upload_as_a_zip(),"zip");fileManagerFolders_->addItem(putgd::strings::settings::settings_window::upload_each_file(),"files");setting(fileManager,putgd::strings::settings::settings_window::folders(),fileManagerFolders_,"/preferences/fileManagerFolders");
 // Command line (#2530): AppImage only. Manages putgd and putgd-cli shims in ~/.local/bin.
 auto* commandLine=section(general,putgd::strings::settings::settings_window::command_line(),putgd::strings::settings::settings_window::command_line_intro());
 commandLineTools_=new PreferenceCheck(putgd::strings::settings::settings_window::add_putgd_and_putgd_cli());commandLineTools_->setObjectName("commandLineTools");
 auto* commandLineRow=setting(commandLine,putgd::strings::settings::settings_window::command_line_tools(),commandLineTools_,"/preferences/commandLineTools");
 commandLineToolsStatus_=new PreferenceCaption({});commandLineToolsStatus_->setObjectName("commandLineToolsStatus");commandLineToolsStatus_->setProperty("preferenceNote",true);commandLineToolsStatus_->setWordWrap(true);Ui::role(commandLineToolsStatus_,"muted");qobject_cast<QVBoxLayout*>(commandLineRow->layout())->addWidget(commandLineToolsStatus_);commandLineToolsStatus_->hide();
 commandLineTools_->setEnabled(appImage);
 commandLineSection_=PreferenceRows::sectionFor(commandLine);
 commandLineSection_->setVisible(appImage);
 // Updates (#293): the daily check, its channel and the last result. The
 // resident runs the check; this page shows it and starts Check now.
 auto* updatesForm=section(general,putgd::strings::settings::settings_window::updates_title(),putgd::strings::settings::settings_window::nothing_installs_automatically());updatesIntro_=qobject_cast<QLabel*>(PreferenceRows::sectionFor(updatesForm)->layout()->itemAt(1)->widget());updatesIntro_->setObjectName("updatesIntro");
 auto* privacy=new QToolButton;privacy->setObjectName("updatePrivacyDetails");privacy->setText(putgd::strings::settings::settings_window::what_the_check_sends());Ui::disclosure(privacy);updatesForm->addRow(privacy);auto* privacyText=new QLabel(putgd::strings::settings::settings_window::requests_get_update_v1_stable());privacyText->setObjectName("updatePrivacyFields");privacyText->setWordWrap(true);Ui::role(privacyText,"muted");updatesForm->addRow(privacyText);privacyText->hide();connect(privacy,&QToolButton::toggled,privacyText,&QWidget::setVisible);
 updatesForm_=updatesForm;checkUpdates_=new PreferenceCheck(putgd::strings::settings::settings_window::check_updates_once_a_day());checkUpdates_->setObjectName("checkForUpdates");updateRows_.append(setting(updatesForm,putgd::strings::settings::settings_window::updates(),checkUpdates_,"/preferences/updates/check"));connect(checkUpdates_,&QCheckBox::toggled,this,[this]{updatesIntro_->setText(checkUpdates_->isChecked()?putgd::strings::settings::settings_window::daily_update_check():putgd::strings::settings::settings_window::checks_app_put_gd_when());});
 updateChannel_=choices(this,"updateChannel",{});updateChannel_->addItem(putgd::strings::settings::settings_window::stable(),"stable");updateChannel_->addItem(putgd::strings::settings::settings_window::nightly(),"nightly");auto* channelRow=setting(updatesForm,putgd::strings::settings::settings_window::channel(),updateChannel_,"/preferences/updates/channel");updateRows_.append(channelRow);
 // The anonymous version count: its own switch, and exactly what it sends.
 sendVersionCount_=new PreferenceCheck(putgd::strings::settings::settings_window::send_an_anonymous_version_count());sendVersionCount_->setObjectName("sendVersionCount");updateRows_.append(setting(updatesForm,putgd::strings::settings::settings_window::version_count(),sendVersionCount_,"/preferences/updates/versionCount"));
 auto* countDetails=new QToolButton;countDetails->setObjectName("versionCountDetails");countDetails->setText(putgd::strings::settings::settings_window::what_the_count_sends());Ui::disclosure(countDetails);updatesForm->addRow(countDetails);updateRows_.append(countDetails);auto* countText=new QLabel(putgd::strings::settings::settings_window::version_count_description());countText->setObjectName("versionCountFields");countText->setWordWrap(true);Ui::role(countText,"muted");updatesForm->addRow(countText);countText->hide();connect(countDetails,&QToolButton::toggled,countText,&QWidget::setVisible);
 // A repository install shows its repository's channel and can't choose (#386).
 updateChannelSource_=new QLabel;updateChannelSource_->setObjectName("updateChannelSource");updateChannelSource_->setWordWrap(true);Ui::role(updateChannelSource_,"muted");updateChannelSource_->hide();channelRow->layout()->addWidget(updateChannelSource_);
 auto* updateRow=new FormRow;auto* updateLayout=new QHBoxLayout(updateRow);updateLayout->setContentsMargins(0,0,0,0);updateLayout->setSpacing(space(Space::s));
 updateStatus_=new QLabel;updateStatus_->setObjectName("updateStatus");updateStatus_->setWordWrap(true);updateStatus_->setAlignment(Qt::AlignLeft|Qt::AlignTop);updateStatus_->setContentsMargins(0,qMax(0,(Ui::scaled(Ui::Metric::control)-QFontMetrics(Ui::font(Ui::Type::body)).height())/2),0,0);
 // Focusable, so a deep link can land on it when no update action applies.
 updateStatus_->setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);updateLayout->addWidget(updateStatus_,0,Qt::AlignTop);
 checkNow_=new QPushButton(putgd::strings::settings::settings_window::check_now());checkNow_->setObjectName("checkForUpdatesNow");updateLayout->addWidget(checkNow_,0,Qt::AlignTop);updateLayout->addStretch();
 updatesForm->addRow(Ui::settingLabel(putgd::strings::settings::settings_window::status(),settingHelp({},"updateStatus"),updateStatus_,this),updateRow);
 auto* updateActions=new QWidget;auto* updateActionsLayout=new QHBoxLayout(updateActions);updateActionsLayout->setContentsMargins(0,0,0,0);updateActionsLayout->setSpacing(space(Space::s));
 // A repository install (#293 phase 2) updates through the system's software
 // updater, so it gets that and the apt/dnf command instead of Download.
 openUpdates_=new QPushButton(Ui::icon("download"),putgd::strings::settings::settings_window::open_software_updates());openUpdates_->setObjectName("openSoftwareUpdates");Ui::role(openUpdates_,"primary");updateActionsLayout->addWidget(openUpdates_);
 // An AppImage installs the update itself (#293 phase 3): fetched, checked
 // against the release's SHA256SUMS and put in place of the running image.
 installUpdate_=new QPushButton(Ui::icon("download"),putgd::strings::settings::settings_window::download_install());installUpdate_->setObjectName("installUpdate");Ui::role(installUpdate_,"primary");updateActionsLayout->addWidget(installUpdate_);installUpdate_->hide();
 restartUpdate_=new QPushButton(Ui::icon("redo"),putgd::strings::settings::settings_window::restart_put_gd());restartUpdate_->setObjectName("restartAfterUpdate");Ui::role(restartUpdate_,"primary");updateActionsLayout->addWidget(restartUpdate_);restartUpdate_->hide();
 downloadUpdate_=new QPushButton(Ui::icon("download"),putgd::strings::settings::settings_window::download());downloadUpdate_->setObjectName("downloadUpdate");Ui::role(downloadUpdate_,"primary");updateActionsLayout->addWidget(downloadUpdate_);
 releaseNotes_=new QPushButton(putgd::strings::settings::settings_window::release_notes());releaseNotes_->setObjectName("updateReleaseNotes");Ui::role(releaseNotes_,"link");updateActionsLayout->addWidget(releaseNotes_);updateActionsLayout->addStretch();
 updateActionsRow_=updateActions;updatesForm->addRow(QString(),updateActions);updateActions->hide();
 auto* updateBrowser=new Ui::BrowserFeedback;updateBrowser->setObjectName("updateBrowserFeedback");updatesForm->addRow(QString(),updateBrowser);
 installRow_=new QWidget;auto* installLayout=new QVBoxLayout(installRow_);installLayout->setContentsMargins(0,0,0,0);installLayout->setSpacing(space(Space::s));
 installProgress_=new QProgressBar;installProgress_->setObjectName("updateInstallProgress");installProgress_->setAccessibleName(putgd::strings::settings::settings_window::update_install_progress());installProgress_->setTextVisible(false);installProgress_->setMaximumWidth(320);installLayout->addWidget(installProgress_);
 installStatus_=new QLabel;installStatus_->setObjectName("updateInstallStatus");installStatus_->setWordWrap(true);installStatus_->setTextInteractionFlags(Qt::TextSelectableByMouse);installLayout->addWidget(installStatus_);
 updatesForm->addRow(Ui::settingLabel(putgd::strings::settings::settings_window::install(),settingHelp({},"updateInstall"),installStatus_,this),installRow_);updatesForm->setRowVisible(installRow_,false);
 // #2803: where the settings from before a switch to an older version are, while that copy exists.
 olderVersionCopy_=new MetadataLabel;olderVersionCopy_->setObjectName("olderVersionCopy");olderVersionCopy_->setWordWrap(true);olderVersionCopy_->setTextFormat(Qt::PlainText);olderVersionCopy_->setTextInteractionFlags(Qt::TextSelectableByMouse);Ui::role(olderVersionCopy_,"secondary");updatesForm->addRow(olderVersionCopy_);updatesForm->setRowVisible(olderVersionCopy_,false);
 connect(installUpdate_,&QPushButton::clicked,this,[this]{
  // A channel switch (#344) names its channel; an older version is confirmed first.
  const auto offer=settings_.diagnostics()["update"].toObject()["install"].toObject()["switch"].toObject();
  QJsonObject params{{"confirm",true}};
  if(!offer.isEmpty()){
   params["channel"]=offer["to"];
   if(offer["older"].toBool()){
    const auto image=QFileInfo(settings_.diagnostics()["update"].toObject()["install"].toObject()["image"].toString()).fileName();
    const auto target=putgd::strings::settings::settings_window::channel_version(channelWord(offer["to"].toString()),offer["version"].toString());
    if(!Ui::confirm(this,putgd::strings::settings::settings_window::to_an_older_version_topic(),putgd::strings::settings::settings_window::switch_older_title_body(target,
       settings_.diagnostics()["update"].toObject()["build"].toObject()["version"].toString(),image,channelWord(offer["to"].toString())),putgd::strings::settings::settings_window::switch_to(target)))return;
    params["allowOlder"]=true;
   }
  }
  installUpdate_->setEnabled(false);Ui::feedback(installStatus_,putgd::strings::settings::settings_window::starting());updatesForm_->setRowVisible(installRow_,true);
  settings_.request("update.install",params,this,[g=QPointer<SettingsWindow>(this)](Error error,QJsonObject){
   if(!g)return;
   if(error){g->installUpdate_->setEnabled(true);Ui::feedback(g->installStatus_,error.message,true);return;}
   g->settings_.refreshSnapshot([g](Error){if(g)g->refreshUpdateStatus();});
  });
 });
 connect(restartUpdate_,&QPushButton::clicked,this,[this]{
  restartUpdate_->setEnabled(false);
  settings_.request("update.restart",{{"confirm",true}},this,[g=QPointer<SettingsWindow>(this)](Error error,QJsonObject){
   if(!g)return;g->restartUpdate_->setEnabled(true);
   if(error)Ui::feedback(g->installStatus_,error.message,true);else Ui::feedback(g->installStatus_,putgd::strings::settings::settings_window::restarting());
  });
 });
 auto* commandRow=new QWidget;auto* commandLayout=new QHBoxLayout(commandRow);commandLayout->setContentsMargins(0,0,0,0);commandLayout->setSpacing(space(Space::s));
 updateCommand_=new QLineEdit;updateCommand_->setObjectName("updateCommand");updateCommand_->setReadOnly(true);updateCommand_->setAccessibleName(putgd::strings::settings::settings_window::update_command());Ui::role(updateCommand_,"technical");commandLayout->addWidget(updateCommand_,1);
 auto* copyCommand=new QPushButton(putgd::strings::settings::settings_window::copy());copyCommand->setObjectName("copyUpdateCommand");copyCommand->setAccessibleName(putgd::strings::settings::settings_window::copy_the_update_command());commandLayout->addWidget(copyCommand);
 updateCommandRow_=commandRow;updatesForm->addRow(Ui::settingLabel(putgd::strings::settings::settings_window::in_a_terminal(),settingHelp({},"updateCommand"),updateCommand_,this),commandRow);updatesForm->setRowVisible(commandRow,false);
 // Moving a repository install to the other channel (#386): the commands to
 // run in a terminal. put.gd never runs a privileged command itself.
 otherChannelRow_=new FormRow;auto* otherLayout=new QVBoxLayout(otherChannelRow_);otherLayout->setContentsMargins(0,0,0,0);otherLayout->setSpacing(space(Space::s));
 otherChannelText_=Ui::label({},"secondary");otherChannelText_->setObjectName("otherChannelText");otherChannelText_->setWordWrap(true);otherChannelText_->setProperty("preferenceNote",true);otherLayout->addWidget(otherChannelText_);
 auto* commandsBlock=new FormRow;auto* commandsLine=new QBoxLayout(QBoxLayout::LeftToRight,commandsBlock);commandsLine->setContentsMargins(0,0,0,0);commandsLine->setSpacing(space(Space::s));
 otherChannelCommands_=new CommandLabel;otherChannelCommands_->setObjectName("otherChannelCommands");otherChannelCommands_->setProperty("preferenceNote",true);
 otherChannelCommands_->setTextInteractionFlags(Qt::TextSelectableByMouse);Ui::role(otherChannelCommands_,"technical");commandsLine->addWidget(otherChannelCommands_,1);
 auto* copyOther=new QPushButton(putgd::strings::settings::settings_window::copy());copyOther->setObjectName("copyOtherChannelCommands");copyOther->setAccessibleName(putgd::strings::settings::settings_window::copy_the_commands_that_move());commandsLine->addWidget(copyOther,0,Qt::AlignLeft|Qt::AlignTop);
 Ui::responsiveColumns(commandsLine,commandsBlock,440);
 otherLayout->addWidget(commandsBlock);
 auto* channelDocs=new ShrinkableLink(putgd::strings::settings::settings_window::how_switching_channels_works());channelDocs->setObjectName("otherChannelDocs");Ui::role(channelDocs,"link");channelDocs->setProperty("uiFlush",true);channelDocs->setToolTip(channelDocs->text());channelDocs->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);otherLayout->addWidget(channelDocs,0,Qt::AlignLeft);
 updatesForm->addRow(Ui::settingLabel(putgd::strings::settings::settings_window::other_channel(),settingHelp({},"otherChannel"),otherChannelText_,this),otherChannelRow_);updatesForm->setRowVisible(otherChannelRow_,false);
 connect(copyOther,&QPushButton::clicked,this,[this]{qApp->clipboard()->setText(otherChannelCommands_->text());});
 auto* channelBrowser=new Ui::BrowserFeedback;channelBrowser->setObjectName("channelBrowserFeedback");otherLayout->addWidget(channelBrowser);
 connect(channelDocs,&QPushButton::clicked,this,[this,channelBrowser]{const QUrl url(settings_.diagnostics()["update"].toObject()["action"].toObject()["otherChannel"].toObject()["docs"].toString());if(url.scheme()=="https")Ui::openLink(url,channelBrowser->opening(url));});
 connect(openUpdates_,&QPushButton::clicked,this,[this]{
  openUpdates_->setEnabled(false);
  settings_.request("update.openSoftwareUpdates",{},this,[g=QPointer<SettingsWindow>(this)](Error error,QJsonObject){if(!g)return;g->openUpdates_->setEnabled(true);if(error)Ui::feedback(g->updateStatus_,error.message);});
 });
 connect(copyCommand,&QPushButton::clicked,this,[this]{qApp->clipboard()->setText(updateCommand_->text());});
 connect(checkNow_,&QPushButton::clicked,this,[this]{checkForUpdates({});});
 connect(downloadUpdate_,&QPushButton::clicked,this,[this,updateBrowser]{const QUrl url(settings_.diagnostics()["update"].toObject()["result"].toObject()["downloadUrl"].toString());if(url.scheme()=="https")Ui::openLink(url,updateBrowser->opening(url));});
 connect(releaseNotes_,&QPushButton::clicked,this,[this,updateBrowser]{const QUrl url(settings_.diagnostics()["update"].toObject()["result"].toObject()["notesUrl"].toString());if(url.scheme()=="https")Ui::openLink(url,updateBrowser->opening(url));});

 auto* captureDefaults=section(output,putgd::strings::settings::settings_window::capture_output(),putgd::strings::settings::settings_window::where_captures_clipboard_uploads_go());
 captureProfile_=choices(this,"defaultCaptureDestination",{});auto* destinationRow=setting(captureDefaults,putgd::strings::settings::settings_window::destination_label(),captureProfile_,{});
 // With no destination and no local copy every capture fails: say so right under
 // Destination, where it is seen first, with the two ways out (#596 review). #2151: the
 // warning and its buttons stay one block, flush with Destination's label edge; the buttons
 // stack when their measured widths don't fit beside each other.
 captureOutputBlock_=new QWidget;captureOutputBlock_->setObjectName("captureOutputBlock");auto* blockLayout=new QVBoxLayout(captureOutputBlock_);blockLayout->setContentsMargins(0,space(Space::xs),0,0);blockLayout->setSpacing(space(Space::s));
 captureOutputNotice_=Ui::warningLabel({});captureOutputNotice_->setObjectName("captureOutputNotice");captureOutputNotice_->setWordWrap(true);blockLayout->addWidget(captureOutputNotice_);
 auto* blockActions=new QBoxLayout(QBoxLayout::LeftToRight);blockActions->setContentsMargins(0,0,0,0);blockActions->setSpacing(space(Space::s));blockActions->setAlignment(Qt::AlignLeft);
 auto* enableLocal=new QPushButton(putgd::strings::settings::settings_window::keep_a_local_copy());enableLocal->setObjectName("enableLocalCopies");enableLocal->setAccessibleName(putgd::strings::settings::settings_window::turn_on_keep_a_local());enableLocal->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);blockActions->addWidget(enableLocal,0,Qt::AlignLeft);
 chooseOutput_=new QPushButton(putgd::strings::settings::settings_window::choose_a_destination());chooseOutput_->setObjectName("chooseCaptureDestination");chooseOutput_->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);blockActions->addWidget(chooseOutput_,0,Qt::AlignLeft);blockLayout->addLayout(blockActions);
 new ButtonStackSizer(captureOutputBlock_,blockActions,{enableLocal,chooseOutput_});
 qobject_cast<QVBoxLayout*>(destinationRow->layout())->addWidget(captureOutputBlock_);captureOutputBlock_->hide();
 // Local copies is on this page too: the button turns the checkbox on and lands on it.
 connect(enableLocal,&QPushButton::clicked,this,[this]{keep_->setChecked(true);revealAndFocus(keep_);});
 connect(chooseOutput_,&QPushButton::clicked,this,[this]{if(captureProfile_->count()>1){captureProfile_->setFocus(Qt::OtherFocusReason);captureProfile_->showPopup();}else emit destinationsRequested();});
 captureSharing_=choices(this,"defaultCaptureSharing",{});for(const auto& mode:QStringList{"default","share","private"})captureSharing_->addItem(sharingLabel(mode),mode);setting(captureDefaults,putgd::strings::settings::settings_window::sharing(),captureSharing_,{});
 uploadClipboard_=choices(this,"uploadClipboardBehavior",{});uploadClipboard_->addItem(putgd::strings::settings::settings_window::copy_each_link_as_it(),"each_link");uploadClipboard_->addItem(putgd::strings::settings::settings_window::copy_a_list_when_uploads(),"list");setting(captureDefaults,putgd::strings::settings::settings_window::after_uploading(),uploadClipboard_,"/preferences/uploadClipboardBehavior");
 // #2180: how those copied links are written.
 linkFormat_=choices(this,"linkFormat",{});linkFormat_->addItem(putgd::strings::settings::settings_window::plain_link(),"link");linkFormat_->addItem(putgd::strings::settings::settings_window::markdown(),"markdown");linkFormat_->addItem(putgd::strings::settings::settings_window::html(),"html");setting(captureDefaults,putgd::strings::settings::settings_window::link_format(),linkFormat_,"/preferences/linkFormat");
 captureExceptions_=new QToolButton;captureExceptions_->setObjectName("captureExceptionsToggle");captureExceptions_->setAccessibleName(putgd::strings::settings::settings_window::different_output_some_actions());Ui::disclosure(captureExceptions_);auto* exceptionsSummary=Ui::label({},"secondary");exceptionsSummary->setObjectName("captureExceptionsSummary");PreferenceRows::disclosure(captureDefaults,putgd::strings::settings::settings_window::different_output_some_actions(),exceptionsSummary,captureExceptions_,true);
 // Only exceptions occupy rows; the hidden inheritance boxes keep the existing
 // config, view-state and agent paths.
 auto* exceptionBody=new QWidget;exceptionBody->setObjectName("captureExceptions");auto* exceptionBox=new QVBoxLayout(exceptionBody);exceptionBox->setContentsMargins(0,0,0,0);exceptionBox->setSpacing(space(Space::m));qobject_cast<QVBoxLayout*>(PreferenceRows::sectionFor(captureDefaults)->layout())->addWidget(exceptionBody);exceptionBox->setContentsMargins(0,space(Space::xs),0,0);exceptionBody->hide();
 auto* exceptionRows=captureExceptionRows_=new QGridLayout;exceptionRows->setContentsMargins(0,0,0,0);exceptionRows->setHorizontalSpacing(space(Space::m));exceptionRows->setVerticalSpacing(space(Space::s));exceptionBox->addLayout(exceptionRows);auto* addException=new QToolButton;addException->setObjectName("addCaptureException");addException->setText(putgd::strings::settings::settings_window::add_an_exception());addException->setIcon(Ui::icon("add"));addException->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);Ui::role(addException,"quiet");addException->setProperty("uiFlush",true);addException->setProperty("preferenceAddRow",true);addException->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);addException->setProperty("alignLeft",true);addException->setProperty("noChevron",true);addException->setPopupMode(QToolButton::InstantPopup);auto* exceptionMenu=new QMenu(addException);addException->setMenu(exceptionMenu);captureDefaults->addRow(addException);addException->hide();
 connect(captureExceptions_,&QToolButton::toggled,this,[=,this](bool open){bool overrides=false;for(auto* inherit:std::as_const(useCaptureDefault_))overrides|=!inherit->isChecked();exceptionBody->setVisible(open&&overrides);addException->setVisible(open);emit viewStateChanged();});
 for(const auto& action:Settings::presentationOrder()){
  auto* inherit=useCaptureDefault_[action]=new QCheckBox(action=="record"?putgd::strings::settings::settings_window::use_capture_region_output():putgd::strings::settings::settings_window::use_default(),exceptionBody);inherit->setObjectName("useDefault"+title(action));inherit->setAccessibleName(actionLabel(action)+(action=="record"?putgd::strings::settings::settings_window::region_output_suffix():putgd::strings::settings::settings_window::use_output()));inherit->hide();
  auto* line=new QWidget;line->setObjectName("captureRow"+title(action));auto* lineLayout=new QHBoxLayout(line);lineLayout->setContentsMargins(0,0,0,0);lineLayout->setSpacing(space(Space::m));
  auto* summary=captureSummary_[action]=Ui::warningLabel({});summary->setObjectName("captureSummary"+title(action));summary->setWordWrap(true);summary->setTextInteractionFlags(Qt::TextSelectableByMouse);Ui::role(summary,"secondary");
  auto* override=captureOverride_[action]=new QCheckBox(putgd::strings::settings::settings_window::use_a_different_output());override->setObjectName("override"+title(action));override->setAccessibleName(putgd::strings::settings::settings_window::use_different_output_for(actionLabel(action)));override->setParent(exceptionBody);override->hide();
  auto* name=new QLabel(QString(actionLabel(action)).replace('&',QStringLiteral("&&")));name->setObjectName("captureRowName"+title(action));name->setBuddy(override);Ui::role(name,"strong");lineLayout->addWidget(name);
  auto* editor=captureEditors_[action]=new QWidget;editor->setObjectName("captureEditor"+title(action));auto* fields=new QFormLayout(editor);Ui::styleForm(fields);preferenceForms.append(fields);fields->setContentsMargins(0,0,0,space(Space::s));
  actionProfiles_[action]=choices(this,"profile"+title(action),{});publicationModes_[action]=choices(this,"publication"+title(action),{});for(const auto& mode:QStringList{"default","share","private"})publicationModes_[action]->addItem(sharingLabel(mode),mode);
  for(auto [combo,caption,path]:{std::tuple{actionProfiles_[action],putgd::strings::settings::settings_window::destination_label(),"/actions/"+action+"/profileId"},std::tuple{publicationModes_[action],putgd::strings::settings::settings_window::sharing(),"/actions/"+action+"/publicationMode"}}){
   auto* wrapper=new QWidget(editor);auto* column=new QVBoxLayout(wrapper);column->setSizeConstraint(QLayout::SetMinimumSize);column->setContentsMargins(0,0,0,0);column->setSpacing(space(Space::s));column->addWidget(combo);fields->addRow(Ui::settingLabel(caption,{},combo,editor),wrapper);bind(combo,path);
   auto* error=new QLabel;error->setWordWrap(true);error->setObjectName(combo->objectName()+"Error");error->setProperty("visualRole","error");error->hide();column->addWidget(error);errors_[combo]=error;}
  // The explanation behind a failing output, for view state and agents; the row's summary says it.
  auto* status=captureStatus_[action]=new QLabel(editor);status->setObjectName("captureStatus"+title(action));status->setWordWrap(true);status->hide();
  QWidget* effective=summary;if(action=="record"){auto* inheritance=new QLabel(putgd::strings::settings::settings_window::record_screen_same_as_capture());inheritance->setObjectName("recordingOutputInheritance");inheritance->setWordWrap(true);Ui::role(inheritance,"muted");captureDefaults->addRow(inheritance);}

  auto* row=new Ui::Surface("surface",{},exceptionBody);row->setProperty("preferenceCard",true);row->setObjectName("captureException"+title(action));auto* box=new QVBoxLayout(row);box->setContentsMargins(0,0,0,0);box->setSpacing(0);auto* header=new QWidget;header->setProperty("preferenceRow",true);auto* heading=new QHBoxLayout(header);heading->setContentsMargins(space(Space::l),space(Space::m),space(Space::l),space(Space::m));heading->setSpacing(space(Space::l));auto* caption=new QVBoxLayout;caption->setContentsMargins(0,0,0,0);caption->setSpacing(space(Space::xs));caption->addWidget(line);caption->addWidget(effective);heading->addLayout(caption,1);auto* remove=new QPushButton(putgd::strings::settings::settings_window::remove(),row);remove->setObjectName("remove"+title(action)+"Exception");remove->setAccessibleName(removeExceptionName(action));Ui::role(remove,"quiet");heading->addWidget(remove);box->addWidget(header);box->addWidget(editor);exceptionRows->addWidget(row,exceptionRows->rowCount(),0);editor->hide();row->hide();
  auto* add=exceptionMenu->addAction(QString(actionLabel(action)).replace('&',QStringLiteral("&&")));add->setObjectName("add"+title(action)+"Exception");connect(add,&QAction::triggered,this,[this,inherit]{inherit->setChecked(false);captureExceptions_->setChecked(true);});connect(remove,&QPushButton::clicked,inherit,[inherit]{inherit->setChecked(true);});connect(inherit,&QCheckBox::toggled,add,[add](bool inherited){add->setVisible(inherited);});
  connect(override,&QCheckBox::toggled,this,[inherit](bool on){inherit->setChecked(!on);});
  connect(inherit,&QCheckBox::toggled,this,[this,inherit]{if(!loading_)queueCaptureEdit(inherit);});
 }
 captureProfile_->setModel(actionProfiles_["region"]->model());
 for(auto* combo:{captureProfile_,captureSharing_})connect(combo,&QComboBox::currentIndexChanged,this,[this,combo]{if(!loading_)queueCaptureEdit(combo);});
 // Local copies sit with the destination (one output decision on one page); the
 // config paths and autosave are unchanged.
 {
  namespace labels=putgd::strings::settings::settings_window;
  auto* mainForm=section(capture,labels::main_capture_button());
  mainCapture_=choices(this,"mainCaptureAction",{});
  for(const auto& action:Settings::mainCaptureChoices())mainCapture_->addItem(Settings::actionLabel(action),action);
  setting(mainForm,labels::main_capture_action(),mainCapture_,"/preferences/mainCaptureAction",labels::main_capture_hint());
 }
 // #629: Live desktop (default) or Screenshot first, for region screenshots.
 auto* selectionForm=section(capture,putgd::strings::settings::settings_window::region_selection(),putgd::strings::settings::settings_window::capture_region_capture_region_edit());
 regionSelection_=choices(this,"regionSelectionMode",{});regionSelection_->addItem(putgd::strings::settings::settings_window::live_desktop(),"live");regionSelection_->addItem(putgd::strings::settings::settings_window::screenshot_first(),"screenshot_first");setting(selectionForm,putgd::strings::settings::settings_window::selecting(),regionSelection_,"/preferences/regionSelectionMode");
 // #1363: the delay the tray and the dashboard already offer, and whether shortcuts wait for it too.
 auto* delayForm=section(capture,putgd::strings::settings::settings_window::capture_delay(),putgd::strings::settings::settings_window::screenshots_copy_text_can_wait());
 captureDelay_=choices(this,"captureDelaySeconds",{});for(const int seconds:Settings::captureDelayChoices())captureDelay_->addItem(seconds?putgd::strings::settings::settings_window::seconds_seconds(seconds):putgd::strings::settings::settings_window::none(),seconds);setting(delayForm,putgd::strings::settings::settings_window::wait_before_capturing(),captureDelay_,"/preferences/captureDelaySeconds");
 captureDelayShortcuts_=new PreferenceCheck(putgd::strings::settings::settings_window::also_delay_captures_started_by());captureDelayShortcuts_->setObjectName("captureDelayShortcuts");setting(delayForm,putgd::strings::settings::settings_window::hotkeys(),captureDelayShortcuts_,"/preferences/captureDelayShortcuts",{});
 {
  namespace labels=putgd::strings::settings::settings_window;
  auto* previews=section(capture,labels::history_previews(),labels::history_preview_hint());
  historyPreviewQuality_=choices(this,"historyPreviewQuality",{});
  historyPreviewQuality_->addItem(labels::preview_low(),"low");
  historyPreviewQuality_->addItem(labels::preview_high(),"high");
  setting(previews,labels::preview_quality(),historyPreviewQuality_,"/preferences/historyPreviewQuality");
  keepThumbnails_=new PreferenceCheck(labels::keep_thumbnails());keepThumbnails_->setObjectName("keepHistoryThumbnails");
  setting(previews,labels::keep_thumbnails(),keepThumbnails_,"/retention/keepHistoryThumbnails");
  auto* manage=new QPushButton(labels::manage_previews());manage->setObjectName("manageHistoryPreviews");Ui::role(manage,"quiet");previews->addRow(manage);previews->setAlignment(manage,Qt::AlignLeft);
  connect(manage,&QPushButton::clicked,this,[this]{showPage("Advanced");revealAndFocus(numbers_.value("previewCacheBytes"));});
 }
 auto* scrollForm=section(capture,putgd::strings::settings::settings_window::scrolling_capture(),putgd::strings::settings::settings_window::select_scrollable_content_capture_a());
 scrollHeight_=Ui::wheelSafe<QSpinBox>(this);scrollHeight_->setObjectName("scrollCaptureMaxHeight");scrollHeight_->setRange(2000,60000);scrollHeight_->setSingleStep(1000);setting(scrollForm,putgd::strings::settings::settings_window::maximum_height_px(),scrollHeight_,"/preferences/scrollCaptureMaxHeight");
 scrollAutoScroll_=new PreferenceCheck(putgd::strings::settings::settings_window::start_with_scroll());scrollAutoScroll_->setObjectName("scrollCaptureAutoScroll");setting(scrollForm,putgd::strings::settings::settings_window::who_scrolls(),scrollAutoScroll_,"/preferences/scrollCaptureAutoScroll",putgd::strings::settings::settings_window::when_off_you_scroll_the());
 scrollFromTop_=new PreferenceCheck(putgd::strings::settings::settings_window::scroll_goes_to_the_top());scrollFromTop_->setObjectName("scrollCaptureFromTop");setting(scrollForm,putgd::strings::settings::settings_window::start_position(),scrollFromTop_,"/preferences/scrollCaptureFromTop");
 // #1428, #2364: the recognition engine and languages Copy text, Quick redact and
 // the sensitive-text check use. Keep the implicit choice distinct from either explicit engine.
 auto* textForm=textForm_=section(textPage,putgd::strings::settings::settings_window::text_recognition(),putgd::strings::settings::settings_window::copy_text_quick_redact_the());
 textEngine_=choices(this,"textRecognitionEngine",{});
 textEngine_->addItem(putgd::strings::settings::settings_window::paddle_default(),QString());
 textEngine_->addItem(putgd::strings::settings::settings_window::paddleocr_higher_accuracy(),"paddle");
 textEngine_->addItem(putgd::strings::settings::settings_window::tesseract_built_in(),"tesseract");
 setting(textForm,putgd::strings::settings::settings_window::recognition_engine(),textEngine_,"/preferences/textRecognitionEngine");
 {
  paddleModelRow_=new QWidget(this);paddleModelRow_->setObjectName("paddleModelRow");
  auto* column=new QVBoxLayout(paddleModelRow_);column->setContentsMargins(0,0,0,0);column->setSpacing(space(Space::s));
  auto* top=new QHBoxLayout;top->setContentsMargins(0,0,0,0);top->setSpacing(space(Space::s));
  paddleModelStatus_=Ui::label(putgd::strings::settings::settings_window::not_downloaded(),"body",paddleModelRow_);paddleModelStatus_->setObjectName("paddleModelStatus");paddleModelStatus_->setWordWrap(true);
  paddleModelAction_=new QPushButton(Ui::icon("download"),putgd::strings::settings::settings_window::download_model(),paddleModelRow_);paddleModelAction_->setObjectName("paddleModelAction");paddleModelAction_->setAccessibleName(putgd::strings::settings::settings_window::download_paddleocr_model());Ui::role(paddleModelAction_,"primary");
  paddleModelDelete_=new QPushButton(Ui::icon("remove"),putgd::strings::settings::settings_window::model(),paddleModelRow_);paddleModelDelete_->setObjectName("paddleModelDelete");paddleModelDelete_->setAccessibleName(putgd::strings::settings::settings_window::damaged_paddleocr_model());Ui::role(paddleModelDelete_,"quiet");paddleModelDelete_->setToolTip(putgd::strings::settings::settings_window::remove_the_incomplete_damaged_paddleocr());paddleModelDelete_->hide();
  top->addWidget(paddleModelStatus_,1,Qt::AlignVCenter);top->addWidget(paddleModelDelete_,0,Qt::AlignTop);top->addWidget(paddleModelAction_,0,Qt::AlignTop);
  column->addLayout(top);
  paddleModelProgress_=new QProgressBar(paddleModelRow_);paddleModelProgress_->setObjectName("paddleModelProgress");paddleModelProgress_->setAccessibleName(putgd::strings::settings::settings_window::paddleocr_model_download_progress());paddleModelProgress_->setTextVisible(false);paddleModelProgress_->setMaximumWidth(Ui::scaled(320));paddleModelProgress_->hide();
  column->addWidget(paddleModelProgress_);
  paddleModelWarning_=Ui::warningLabel({});paddleModelWarning_->setObjectName("paddleModelWarning");paddleModelWarning_->setWordWrap(true);paddleModelWarning_->hide();
  column->addWidget(paddleModelWarning_);
  paddleLanguageNote_=Ui::label({},"muted",paddleModelRow_);paddleLanguageNote_->setObjectName("paddleLanguageNote");paddleLanguageNote_->setWordWrap(true);paddleLanguageNote_->hide();
  column->addWidget(paddleLanguageNote_);
  textForm->addRow(Ui::settingLabel(putgd::strings::settings::settings_window::model_label(),{},paddleModelAction_,this),paddleModelRow_);
  textForm->setRowVisible(paddleModelRow_,false);
  const auto requestDeleteModel=[this]{
   paddleTransientNotice_.clear();
   paddleModelAction_->setEnabled(false);
   if(paddleModelDelete_)paddleModelDelete_->setEnabled(false);
   settings_.request("text.deleteModel",{},this,[g=QPointer<SettingsWindow>(this)](Error error,QJsonObject result){
    if(!g)return;
    if(error)g->paddleTransientNotice_=error.message;
    else if(result["removed"].toBool()&&g->textEngine_&&g->textEngine_->currentData()!=QLatin1String("tesseract"))
     g->paddleTransientNotice_=putgd::strings::settings::settings_window::model_deleted_download_it_again();
    g->settings_.refreshSnapshot([g](Error){if(g)g->showTextLanguages();});
   });
  };
  connect(paddleModelDelete_,&QPushButton::clicked,this,requestDeleteModel);
  connect(paddleModelAction_,&QPushButton::clicked,this,[this,requestDeleteModel]{
   const auto paddle=textCapabilities_.value("paddle").toObject();
   const bool running=paddle["download"].toObject()["running"].toBool();
   const bool installed=paddle["model"].toObject()["installed"].toBool();
   paddleTransientNotice_.clear();
   paddleModelAction_->setEnabled(false);
   if(paddleModelDelete_)paddleModelDelete_->setEnabled(false);
   if(running){
    settings_.request("text.cancelModelDownload",{},this,[g=QPointer<SettingsWindow>(this)](Error error,QJsonObject){
     if(!g)return;
     if(error)g->paddleTransientNotice_=error.message;
     g->settings_.refreshSnapshot([g](Error){if(g)g->showTextLanguages();});
    });
   }else if(installed){
    requestDeleteModel();
   }else{
    startPaddleModelDownload();
   }
  });
 }
 connect(textEngine_,&QComboBox::currentIndexChanged,this,[this]{
  paddleTransientNotice_.clear();
  if(loading_)return;
  showTextLanguages();
 });
 for(const QString& caption:{putgd::strings::settings::settings_window::language(),putgd::strings::settings::settings_window::second_language(),putgd::strings::settings::settings_window::third_language()}){
  auto* language=choices(this,QStringLiteral("textRecognitionLanguage%1").arg(textLanguages_.size()+1),{});textLanguages_.append(language);
  setting(textForm,caption,language,"/preferences/textRecognitionLanguages");
  connect(language,&QComboBox::currentIndexChanged,this,[this]{if(!loading_)showTextEngineStatus();});
 }
 // A second or third language only follows a chosen first one.
 connect(textLanguages_.first(),&QComboBox::currentIndexChanged,this,[this]{const bool chosen=!textLanguages_.first()->currentData().toString().isEmpty();for(auto* language:textLanguages_.mid(1))language->setEnabled(chosen);});
 textRecognitionStatus_=Ui::label({},"body");textRecognitionStatus_->setObjectName("textRecognitionStatus");Ui::role(textRecognitionStatus_,"muted");textRecognitionStatus_->setWordWrap(true);textForm->addRow(textRecognitionStatus_);
 // #1618: Quick redact's saved list. Words are matched ignoring case, patterns are regular expressions as written; both stay in config.json on this machine.
 // #2151: its own card; each box carries its rule as a note attached under it (preferenceNote).
 {auto* listForm=section(textPage,putgd::strings::settings::settings_window::redaction_list_title(),putgd::strings::settings::settings_window::quick_redact_uses_list_so());
  const auto lines=[this](const QString& name,const QString& placeholder){auto* edit=new QPlainTextEdit(this);edit->setObjectName(name);edit->setPlaceholderText(placeholder);edit->setTabChangesFocus(true);edit->setLineWrapMode(QPlainTextEdit::NoWrap);edit->setMinimumHeight(Ui::scaled(88));edit->setMaximumHeight(Ui::scaled(128));return edit;};
  const auto box=[&](QPlainTextEdit* edit,const QString& label,const QString& path,const QString& note){auto* row=setting(listForm,label,edit,path,note);if(auto* hint=row->findChild<QLabel*>(edit->objectName()+"Hint"))hint->setProperty("preferenceNote",true);};
  quickRedactTerms_=lines("quickRedactTerms",putgd::strings::settings::settings_window::example_project_apollo());
  box(quickRedactTerms_,putgd::strings::settings::settings_window::words_phrases(),"/preferences/quickRedactTerms",putgd::strings::settings::settings_window::one_per_line_doesnt_matter());
  quickRedactPatterns_=lines("quickRedactPatterns",putgd::strings::settings::settings_window::pattern_example(QStringLiteral("\\bJIRA-\\d+\\b")));
  box(quickRedactPatterns_,putgd::strings::settings::settings_window::regular_expressions(),"/preferences/quickRedactPatterns",putgd::strings::settings::settings_window::patterns_note());}
 // #1804: off by default. #1820: each kind is Off, Warn (put.gd asks first) or Redact automatically (covered, no prompt).
 // #2151: its own card after the list it refers to. The kinds show only while the check is on and
 // text recognition is available (showSensitiveCheck); hiding resets nothing.
 auto* sensitiveForm=sensitiveForm_=section(textPage,putgd::strings::settings::settings_window::sensitive_text());
 sensitiveCheck_=new PreferenceCheck(putgd::strings::settings::settings_window::check_captures_sensitive_text_before());sensitiveCheck_->setObjectName("sensitiveTextCheck");
 {auto* row=setting(sensitiveForm,putgd::strings::settings::settings_window::before_uploading(),sensitiveCheck_,"/preferences/sensitiveTextCheck",putgd::strings::settings::settings_window::takes_a_second_or_two());
  // The one line about an unavailable recognizer, inside the checkbox's row (the full reason is in
  // Text recognition): a warning while the check is on, a muted status line set apart from the note while off.
  sensitiveUnavailable_=Ui::warningLabel(putgd::strings::settings::settings_window::text_recognition_is_unavailable_so());sensitiveUnavailable_->setObjectName("sensitiveTextUnavailable");sensitiveUnavailable_->setProperty("uiWarningTop",space(Space::s));sensitiveUnavailable_->setProperty("preferenceNote",true);sensitiveUnavailable_->hide();qobject_cast<QVBoxLayout*>(row->layout())->addWidget(sensitiveUnavailable_);
  sensitiveCannotCheck_=Ui::label(putgd::strings::settings::settings_window::captures_cant_be_checked_text(),"muted");sensitiveCannotCheck_->setWordWrap(true);sensitiveCannotCheck_->setObjectName("sensitiveTextCannotCheck");sensitiveCannotCheck_->setContentsMargins(0,space(Space::s),0,0);sensitiveCannotCheck_->setProperty("preferenceNote",true);sensitiveCannotCheck_->hide();qobject_cast<QVBoxLayout*>(row->layout())->addWidget(sensitiveCannotCheck_);}
 {// A shortcut, not a mode: it sets every kind below at once.
  auto* all=new QToolButton(this);all->setObjectName("sensitiveTextApplyAll");all->setText(putgd::strings::settings::settings_window::apply_to_all_kinds());all->setIcon(Ui::icon("redact"));all->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  all->setAccessibleName(putgd::strings::settings::settings_window::apply_to_all_kinds());all->setToolTip(putgd::strings::settings::settings_window::set_every_kind_below_to());Ui::role(all,"quiet");all->setProperty("uiFlush",true);all->setPopupMode(QToolButton::InstantPopup);
  auto* menu=new QMenu(all);menu->setObjectName("sensitiveTextApplyAllMenu");
  for(const auto& [value,text]:QList<QPair<QString,QString>>{{"off",putgd::strings::settings::settings_window::off_choice()},{"warn",putgd::strings::settings::settings_window::warn_choice()},{"redact",putgd::strings::settings::settings_window::redact_automatically()}}){
   auto* action=menu->addAction(text);action->setObjectName("sensitiveTextApplyAll_"+value);
   // All seven change before one edit is queued, so no save sees some of them changed.
   connect(action,&QAction::triggered,this,[this,value]{for(auto* kind:std::as_const(sensitiveKinds_)){const QSignalBlocker quiet(kind);kind->setCurrentIndex(kind->findData(value));}queueEdit(sensitiveKinds_.value("card"));});
  }
  all->setMenu(menu);sensitiveApplyAll_=all;
  // What Warn and Redact automatically mean, only where those choices are.
  auto* row=sensitiveApplyRow_=new QWidget(this);row->setObjectName("sensitiveTextCategories");auto* rowColumn=new QVBoxLayout(row);rowColumn->setContentsMargins(0,0,0,0);rowColumn->setSpacing(space(Space::xs));auto* line=new QHBoxLayout;line->setContentsMargins(0,0,0,0);line->addWidget(all);line->addStretch(1);rowColumn->addLayout(line);
  auto* meaning=PreferenceRows::caption(putgd::strings::settings::settings_window::warn_asks_before_uploading_redact());meaning->setObjectName("sensitiveTextApplyAllHint");rowColumn->addWidget(meaning);sensitiveForm->addRow(row);
  const QList<QPair<QString,QString>> labels{{"card",putgd::strings::settings::settings_window::card_numbers()},{"key",putgd::strings::settings::settings_window::keys_tokens()},{"list",putgd::strings::settings::settings_window::my_redaction_list()},{"email",putgd::strings::settings::settings_window::email_addresses()},{"phone",putgd::strings::settings::settings_window::phone_numbers()},{"ip",putgd::strings::settings::settings_window::ip_addresses()},{"name",putgd::strings::settings::settings_window::my_username_name()}};
  for(const auto& [category,label]:labels){
   auto* kind=choices(this,"sensitiveTextKind_"+category,{});kind->addItem(putgd::strings::settings::settings_window::off_choice(),"off");kind->addItem(putgd::strings::settings::settings_window::warn_choice(),"warn");kind->addItem(putgd::strings::settings::settings_window::redact_automatically(),"redact");
   setting(sensitiveForm,label,kind,"/preferences/sensitiveTextCheck");sensitiveKinds_.insert(category,kind);
  }
  connect(sensitiveCheck_,&QCheckBox::toggled,this,[this]{showSensitiveCheck();});}
 // #984: the rate of new recordings; the recorder lowers it while one runs if the machine can't keep up.
 auto* recordingForm=section(capture,putgd::strings::settings::settings_window::recording_category(),putgd::strings::settings::settings_window::record_screen_from_the_tray());
 recordingFrameRate_=choices(this,"recordingFrameRate",{});recordingFrameRate_->addItem(putgd::strings::settings::settings_window::n30_frames_per_second(),30);recordingFrameRate_->addItem(putgd::strings::settings::settings_window::n60_frames_per_second(),60);setting(recordingForm,putgd::strings::settings::settings_window::frame_rate(),recordingFrameRate_,"/preferences/recordingFrameRate");
 // #1364: which input the recording bar's Microphone toggle opens, and rings at clicks.
 recordingMicrophone_=choices(this,"recordingMicrophoneDevice",{});recordingMicrophone_->addItem(putgd::strings::settings::settings_window::system_default_choice(),QString());setting(recordingForm,putgd::strings::settings::settings_window::microphone(),recordingMicrophone_,"/preferences/recordingMicrophoneDevice");connect(recordingMicrophone_,&QComboBox::activated,this,[this]{refreshRecordingInputs(true);});
 recordingMicrophoneStatus_=Ui::label({},"body");recordingMicrophoneStatus_->setObjectName("recordingMicrophoneStatus");Ui::role(recordingMicrophoneStatus_,"muted");recordingMicrophoneStatus_->setWordWrap(true);recordingMicrophoneStatus_->hide();recordingForm->addRow(recordingMicrophoneStatus_);
 recordingClicks_=new PreferenceCheck(putgd::strings::settings::settings_window::draw_a_ring_at_each());recordingClicks_->setObjectName("recordingClickHighlights");setting(recordingForm,putgd::strings::settings::settings_window::click_highlights(),recordingClicks_,"/preferences/recordingClickHighlights",{});
 recordingClicksStatus_=Ui::label({},"body");recordingClicksStatus_->setObjectName("recordingClickHighlightsStatus");Ui::role(recordingClicksStatus_,"muted");recordingClicksStatus_->setWordWrap(true);recordingClicksStatus_->hide();recordingForm->addRow(recordingClicksStatus_);
 // #1893: Capture style, off by default. #2151: last on Capture, as the card that grows (to about a
 // screen with Custom and its preview), so every short card above it stays in view. The rows below the switch show only while it is on; the
 // backdrop rows only for Custom. Every row edits styleDraft_, written as one preferences.captureStyle.
 {
  auto* styleForm=section(capture,putgd::strings::settings::settings_window::capture_style(),putgd::strings::settings::settings_window::add_a_backdrop_padding_rounded());
  const auto stylePath=QStringLiteral("/preferences/captureStyle");
  styleEnabled_=new PreferenceCheck(putgd::strings::settings::settings_window::style_screenshots());styleEnabled_->setObjectName("captureStyleEnabled");
  setting(styleForm,putgd::strings::settings::settings_window::screenshots(),styleEnabled_,stylePath,putgd::strings::settings::settings_window::styles_region_window_monitor_desktop());
  styleLook_=choices(this,"captureStyleLook",{});for(const auto& preset:CaptureStyle::presets())styleLook_->addItem(preset.label,preset.id);styleLook_->addItem(putgd::strings::settings::settings_window::custom(),"custom");
  styleRows_.append(setting(styleForm,putgd::strings::settings::settings_window::look(),styleLook_,stylePath));
  styleBackdrop_=choices(this,"captureStyleBackdrop",{});for(const auto& [kind,label]:QList<QPair<QString,QString>>{{"color",putgd::strings::settings::settings_window::color()},{"gradient",putgd::strings::settings::settings_window::gradient()},{"picture",putgd::strings::settings::settings_window::picture()},{"none",putgd::strings::settings::settings_window::none_transparent()}})styleBackdrop_->addItem(label,kind);
  styleCustomRows_.append(setting(styleForm,putgd::strings::settings::settings_window::backdrop(),styleBackdrop_,stylePath));
  {
   // One swatch for a colour, two for a gradient (135°, top left to bottom right).
   styleColorsRow_=new QWidget(this);styleColorsRow_->setObjectName("captureStyleColors");auto* line=new QHBoxLayout(styleColorsRow_);line->setContentsMargins(0,0,0,0);line->setSpacing(space(Space::s));
   for(const bool end:{false,true}){
    auto* button=new QToolButton(styleColorsRow_);button->setObjectName(end?"captureStyleColorEnd":"captureStyleColor");button->setAccessibleName(end?putgd::strings::settings::settings_window::gradient_end_color():putgd::strings::settings::settings_window::backdrop_color());
    button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);Ui::role(button,"quiet");button->setMinimumHeight(Ui::scaled(Ui::Metric::control));line->addWidget(button);
    (end?styleColorEnd_:styleColor_)=button;connect(button,&QToolButton::clicked,this,[this,end]{pickStyleColor(end);});
   }
   line->addStretch(1);
   auto* row=new QWidget(this);auto* column=new QVBoxLayout(row);column->setContentsMargins(0,0,0,0);column->addWidget(styleColorsRow_);
   // #3106: the label is for both buttons, so it names the group and each button keeps its own name.
   styleForm->addRow(Ui::settingLabel(putgd::strings::settings::settings_window::colors(),{},styleColorsRow_,this),row);styleCustomRows_.append(row);styleColorsRow_=row;
  }
  {
   stylePictureRow_=new QWidget(this);stylePictureRow_->setObjectName("captureStylePicture");auto* line=new QHBoxLayout(stylePictureRow_);line->setContentsMargins(0,0,0,0);line->setSpacing(space(Space::s));
   stylePictureName_=Ui::label(putgd::strings::settings::settings_window::no_picture_chosen(),"secondary",stylePictureRow_);stylePictureName_->setObjectName("captureStylePictureName");line->addWidget(stylePictureName_,1);
   stylePicture_=new QPushButton(putgd::strings::settings::settings_window::choose_picture(),stylePictureRow_);stylePicture_->setObjectName("captureStyleChoosePicture");Ui::role(stylePicture_,"quiet");stylePicture_->setToolTip(putgd::strings::settings::settings_window::choose_a_png_jpeg_backdrop());line->addWidget(stylePicture_);
   connect(stylePicture_,&QPushButton::clicked,this,&SettingsWindow::chooseStylePicture);
   styleForm->addRow(Ui::settingLabel(putgd::strings::settings::settings_window::picture(),{},stylePicture_,this),stylePictureRow_);styleCustomRows_.append(stylePictureRow_);
   pictureChooser_=new FileDialog(this);
  }
  stylePadding_=choices(this,"captureStylePadding",{});stylePadding_->addItem(putgd::strings::settings::settings_window::small(),"small");stylePadding_->addItem(putgd::strings::settings::settings_window::medium(),"medium");stylePadding_->addItem(putgd::strings::settings::settings_window::large(),"large");
  styleRows_.append(setting(styleForm,putgd::strings::settings::settings_window::padding(),stylePadding_,stylePath,putgd::strings::settings::settings_window::scales_with_capture_size_adding()));
  styleCorners_=new PreferenceCheck(putgd::strings::settings::settings_window::rounded_corners());styleCorners_->setObjectName("captureStyleCorners");styleRows_.append(setting(styleForm,putgd::strings::settings::settings_window::corners(),styleCorners_,stylePath));
  styleShadow_=new PreferenceCheck(putgd::strings::settings::settings_window::soft_shadow());styleShadow_->setObjectName("captureStyleShadow");styleRows_.append(setting(styleForm,putgd::strings::settings::settings_window::shadow(),styleShadow_,stylePath));
  {
   auto* row=new QWidget(this);row->setObjectName("captureStylePreviewRow");auto* column=new QVBoxLayout(row);column->setContentsMargins(0,0,0,0);column->setSpacing(space(Space::xs));
   stylePreview_=new QLabel(row);stylePreview_->setObjectName("captureStylePreview");stylePreview_->setAccessibleName(putgd::strings::settings::settings_window::capture_style_preview());stylePreview_->setFixedSize(Ui::scaled(320),Ui::scaled(200));stylePreview_->setAlignment(Qt::AlignLeft|Qt::AlignVCenter);column->addWidget(stylePreview_);
   styleSize_=Ui::label({},"meta",row);styleSize_->setObjectName("captureStyleSize");styleSize_->setProperty("preferenceNote",true);stylePreview_->setProperty("preferenceNote",true);styleSize_->setWordWrap(true);column->addWidget(styleSize_);
   styleForm->addRow(Ui::settingLabel(putgd::strings::settings::settings_window::preview(),{},stylePreview_,this),row);styleRows_.append(row);
  }
  connect(styleEnabled_,&QCheckBox::toggled,this,[this](bool on){if(!loading_)editCaptureStyle([on](CaptureStyle& style){style.enabled=on;});});
  connect(styleLook_,&QComboBox::activated,this,[this](int index){
   const auto id=styleLook_->itemData(index).toString();
   if(id=="custom"){styleCustom_=true;syncCaptureStyle();return;}
   styleCustom_=false;editCaptureStyle([id](CaptureStyle& style){const bool on=style.enabled;const auto picture=style.picture;style=CaptureStyle::preset(id);style.enabled=on;style.picture=picture;});
  });
  connect(styleBackdrop_,&QComboBox::activated,this,[this](int index){
   const auto kind=styleBackdrop_->itemData(index).toString();
   // A picture backdrop needs a picture: without one, the chooser opens first.
   if(kind=="picture"&&styleDraft_.picture.isEmpty()){chooseStylePicture();syncCaptureStyle();return;}
   editCaptureStyle([kind](CaptureStyle& style){style.backdrop=kind;});
  });
  connect(stylePadding_,&QComboBox::activated,this,[this](int index){const auto padding=stylePadding_->itemData(index).toString();editCaptureStyle([padding](CaptureStyle& style){style.padding=padding;});});
  connect(styleCorners_,&QCheckBox::toggled,this,[this](bool on){if(!loading_)editCaptureStyle([on](CaptureStyle& style){style.corners=on;});});
  connect(styleShadow_,&QCheckBox::toggled,this,[this](bool on){if(!loading_)editCaptureStyle([on](CaptureStyle& style){style.shadow=on;});});
 }
 auto* files=section(output,putgd::strings::settings::settings_window::local_copies(),putgd::strings::settings::settings_window::captures_clipboard_uploads_saved_on());
 keep_=new PreferenceCheck(putgd::strings::settings::settings_window::keep_a_local_copy());keep_->setObjectName("keepUploadCopies");setting(files,putgd::strings::settings::settings_window::each_capture(),keep_,"/archive/keepUploads",{});
 root_=input(this,"archiveRoot");Ui::showTextStartWhenUnfocused(root_);auto* rootRow=setting(files,putgd::strings::settings::settings_window::save_to(),root_,"/archive/root",putgd::strings::settings::settings_window::absolute_paths_hint());rootRow->setMinimumHeight(0);connect(root_,&QLineEdit::textChanged,this,[this]{inlineError(root_,{});});
 folderChooser_=new FileDialog(this);
 auto browse=[this](QLineEdit* field){chooseOutputFolder(field);};
 // Every folder row browses the same way, beside its field.
 // A chooser that could not open says so under its row, with Try again; the folder stays as it was.
 auto chooserFailure=[=,this](QWidget* row,QLineEdit* field){auto* failure=new QWidget;failure->setObjectName(field->objectName()+"ChooserFailure");auto* line=new QHBoxLayout(failure);line->setContentsMargins(0,0,0,0);line->setSpacing(space(Space::s));auto* message=new QLabel;message->setObjectName(field->objectName()+"ChooserError");message->setWordWrap(true);Ui::role(message,"error");line->addWidget(message,1);auto* retry=new QPushButton(putgd::strings::settings::settings_window::again());retry->setObjectName(field->objectName()+"ChooserRetry");retry->setAccessibleName(putgd::strings::settings::settings_window::retry_chooser());line->addWidget(retry,0,Qt::AlignTop);qobject_cast<QVBoxLayout*>(row->layout())->insertWidget(1,failure);failure->hide();chooserFailures_[field]=failure;connect(retry,&QPushButton::clicked,this,[=]{browse(field);});};
 auto* chooseRoot=new QPushButton(putgd::strings::settings::settings_window::browse());chooseRoot->setAccessibleName(putgd::strings::settings::settings_window::choose_output_folder());qobject_cast<QHBoxLayout*>(rootRow->layout()->itemAt(0)->layout())->addWidget(chooseRoot);connect(chooseRoot,&QPushButton::clicked,this,[=,this]{browse(root_);});chooserFailure(rootRow,root_);
 auto* folderToggle=new QToolButton;folderToggle->setObjectName("categoryFoldersToggle");folderToggle->setText(putgd::strings::settings::settings_window::folders_by_type());Ui::disclosure(folderToggle);files->addRow(folderToggle);auto* folderPanel=new QWidget;folderPanel->setObjectName("categoryFolders");auto* categoryFolderForm=new QFormLayout(folderPanel);Ui::styleForm(categoryFolderForm);preferenceForms.append(categoryFolderForm);categoryFolderForm->setContentsMargins(0,0,0,0);files->addRow(folderPanel);folderPanel->hide();connect(folderToggle,&QToolButton::toggled,this,[this,folderPanel](bool expanded){folderPanel->setVisible(expanded);emit viewStateChanged();});
 const QHash<QString,QString> categoryLabels{{"images",putgd::strings::settings::settings_window::images()},{"videos",putgd::strings::settings::settings_window::recordings()},{"text",putgd::strings::settings::settings_window::clipboard_text_source()},{"other",putgd::strings::settings::settings_window::other_files()}};for(const auto& category:QStringList{"images","videos","text","other"}){auto* field=folders_[category]=input(this,"folder"+title(category));field->setPlaceholderText(putgd::strings::settings::settings_window::same_as_save_to());connect(field,&QLineEdit::textChanged,folderToggle,[folderToggle](const QString& text){if(!text.isEmpty())folderToggle->setChecked(true);});auto* row=setting(categoryFolderForm,categoryLabels.value(category),field,"/archive/folders/"+category);auto* button=new QPushButton(putgd::strings::settings::settings_window::browse());button->setAccessibleName(category=="images"?putgd::strings::settings::settings_window::choose_images_folder():category=="videos"?putgd::strings::settings::settings_window::choose_recordings_folder():category=="text"?putgd::strings::settings::settings_window::choose_clipboard_text_folder():putgd::strings::settings::settings_window::choose_other_files_folder());qobject_cast<QHBoxLayout*>(row->layout()->itemAt(0)->layout())->addWidget(button);connect(button,&QPushButton::clicked,this,[=]{browse(field);});chooserFailure(row,field);}
 connect(keep_,&QCheckBox::toggled,this,[this]{if(!loading_)updateCaptureInheritance();});
 auto* namingForm=section(output,putgd::strings::settings::settings_window::file_names());naming_=choices(this,"namingMode",{});naming_->addItem(putgd::strings::settings::settings_window::keep_original_names(),"original");naming_->addItem(putgd::strings::settings::settings_window::random_names(),"generated");naming_->addItem(putgd::strings::settings::settings_window::custom_template_choice(),"template");setting(namingForm,putgd::strings::settings::settings_window::naming(),naming_,"/naming/mode");namingForm_=namingForm;
 randomStyle_=choices(this,"randomStyle",{});randomStyle_->addItem(putgd::strings::settings::settings_window::uuid(),"uuid");randomStyle_->addItem(putgd::strings::settings::settings_window::random_characters(),"string");setting(namingForm,putgd::strings::settings::settings_window::random_name(),randomStyle_,"/naming/randomStyle");
 randomLength_=Ui::wheelSafe<QSpinBox>(this);randomLength_->setObjectName("randomLength");randomLength_->setRange(4,64);setting(namingForm,putgd::strings::settings::settings_window::length(),randomLength_,"/naming/randomLength",{},"characters");
 randomUppercase_=new PreferenceCheck(putgd::strings::settings::settings_window::include_capital_letters());randomUppercase_->setObjectName("randomUppercase");setting(namingForm,putgd::strings::settings::settings_window::capitals(),randomUppercase_,"/naming/randomUppercase");
 randomDigits_=new PreferenceCheck(putgd::strings::settings::settings_window::include_numbers());randomDigits_->setObjectName("randomDigits");setting(namingForm,putgd::strings::settings::settings_window::numbers(),randomDigits_,"/naming/randomDigits");
 connect(naming_,&QComboBox::currentIndexChanged,this,&SettingsWindow::showRandomNameRows);connect(randomStyle_,&QComboBox::currentIndexChanged,this,&SettingsWindow::showRandomNameRows);
 // #2151: a standard right-chevron disclosure row, right under the naming rows it belongs to, with
 // its help button beside the title (a help click never toggles). Hidden under Random names, which
 // reads none of the four templates (UploadNaming::acquiredName); the saved templates stay.
 auto* patternToggle=patternToggle_=new QToolButton;patternToggle->setObjectName("customFileNamePatternToggle");patternToggle->setAccessibleName(putgd::strings::settings::settings_window::custom_file_name_pattern());Ui::disclosure(patternToggle);auto* patternHelp=Ui::helpButton(putgd::strings::settings::settings_window::custom_file_name_pattern(),settingHelp("/naming/fileTemplate","fileTemplate"),patternToggle,this);patternRow_=PreferenceRows::disclosure(namingForm,putgd::strings::settings::settings_window::custom_file_name_pattern(),nullptr,patternToggle,false,patternHelp);patternRow_->setObjectName("customFileNamePatternRow");auto* patternPanel=patternPanel_=new QWidget;patternPanel->setObjectName("customFileNamePattern");auto* patternForm=new QFormLayout(patternPanel);Ui::styleForm(patternForm);preferenceForms.append(patternForm);namingForm->addRow(patternPanel);patternPanel->hide();connect(patternToggle,&QToolButton::toggled,this,[this](bool open){if(namingForm_&&patternPanel_)namingForm_->setRowVisible(patternPanel_,open&&naming_->currentData()!="generated");emit viewStateChanged();});connect(naming_,&QComboBox::currentIndexChanged,patternToggle,[this,patternToggle]{if(naming_->currentData()=="template")patternToggle->setChecked(true);});
 for(const auto& key:QStringList{"fileTemplate","captureTemplate","imageTemplate","textTemplate"}){templates_[key]=input(this,key);setting(patternForm,key=="fileTemplate"?putgd::strings::settings::settings_window::copied_uploaded_files():key=="captureTemplate"?putgd::strings::settings::settings_window::capture_category():key=="imageTemplate"?putgd::strings::settings::settings_window::clipboard_image_source():putgd::strings::settings::settings_window::clipboard_text_source(),templates_[key],"/naming/"+key);auto* note=PreferenceRows::caption({});note->setObjectName(key+"Applicability");qobject_cast<QVBoxLayout*>(errors_[templates_[key]]->parentWidget()->layout())->addWidget(note);auto applicability=[this,key,note]{const auto mode=naming_->currentData().toString();const bool inactive=mode=="generated"||(key=="fileTemplate"&&mode!="template");note->setText(mode=="generated"?putgd::strings::settings::settings_window::inactive_random_names_is_selected():putgd::strings::settings::settings_window::used_only_with_custom_naming());note->setVisible(inactive);};connect(naming_,&QComboBox::currentIndexChanged,note,applicability);applicability();}
 collision_=choices(this,"collisionPolicy",{"rename","skip","overwrite"});for(int i=0;i<collision_->count();++i)collision_->setItemData(i,collision_->itemText(i));collision_->setItemText(0,putgd::strings::settings::settings_window::add_a_unique_suffix());collision_->setItemText(1,putgd::strings::settings::settings_window::skip_duplicate_names());collision_->setItemText(2,putgd::strings::settings::settings_window::replace_the_checked_object());setting(namingForm,putgd::strings::settings::settings_window::when_a_name_exists(),collision_,"/naming/collisionPolicy");
 // The rail, the page heading and its intro already name the place: the
// editor follows under one rule, without a nested "Hotkeys" heading.
 auto* shortcutCard=new QFrame;shortcutCard->setObjectName("shortcutsCard");auto* shortcutBox=new QVBoxLayout(shortcutCard);shortcutBox->setContentsMargins(0,0,0,0);shortcutBox->setSpacing(0);shortcutsPage->addWidget(shortcutCard);shortcuts_=new ShortcutEditor(this);shortcutBox->addWidget(shortcuts_);
 shortcuts_->setRecordingControl([session=&settings_,editor=shortcuts_](bool active,std::function<void(Error)> reply){session->setShortcutRecording(active,editor,std::move(reply));});
 shortcuts_->setRefreshAction([this](std::function<void(Error,QJsonObject)> done){
  settings_.request("shortcuts.check",{},this,[this,done=std::move(done)](Error error,QJsonObject result)mutable{
   settings_.refreshSnapshot();
   if(done)done(error,result["shortcuts"].toObject());
  });
 });
 shortcuts_->setRestoreAction([this](const QString& action,std::function<void(Error,QJsonObject)> done){
  settings_.request("shortcuts.restore",{{"action",action}},this,[this,done=std::move(done)](Error error,QJsonObject result)mutable{
   settings_.refreshSnapshot();
   if(done)done(error,result["shortcuts"].toObject());
  });
 });
 shortcuts_->setClearBackendAction([this](const QString& action,std::function<void(Error,QJsonObject)> done){
  settings_.request("shortcuts.clear",{{"action",action}},this,[this,done=std::move(done)](Error error,QJsonObject result)mutable{
   settings_.refreshSnapshot();
   if(done)done(error,result["shortcuts"].toObject());
  });
 });
 for(const auto& action:Settings::shortcutOrder()){auto* edit=shortcuts_->editors().value(action);bind(edit,"/actions/"+action+"/shortcut");}
 auto* annotationsForm=section(advancedPage,strings::settings::annotations::heading(),strings::settings::annotations::description());
 annotations_=new AnnotationPreferences;
 bind(annotations_,"/preferences/annotationDefaults");
 annotationsForm->addRow(annotations_);
 connect(annotations_,&AnnotationPreferences::changed,this,[this]{
  if(!loading_)queueGlobal("annotationDefaults",{"/preferences/annotationDefaults"},annotations_);
 });
 // The reset action stays with the disclosed limits.
 auto* resetAll=new QPushButton(putgd::strings::settings::settings_window::reset_resource_history_limits());resetAll->setObjectName("resetAdvancedDefaults");resetAll->setToolTip(putgd::strings::settings::settings_window::restore_upload_image_memory_cache());
 // One column, like the other pages: two narrow columns crowded labels and values.
 resourceLimitsToggle_=new QToolButton;resourceLimitsToggle_->setObjectName("resourceLimitsToggle");resourceLimitsToggle_->setText(putgd::strings::settings::settings_window::resource_limits());Ui::disclosure(resourceLimitsToggle_);resourceLimitsToggle_->setProperty("uiFlush",true);resourceLimits_=new QWidget;resourceLimits_->setObjectName("resourceLimits");auto* resources=new QVBoxLayout(resourceLimits_);resources->setContentsMargins(space(Space::l),space(Space::m),space(Space::l),space(Space::m));resources->setSpacing(space(Space::xl));advancedPage->addWidget(resourceLimits_);resourceLimits_->hide();connect(resourceLimitsToggle_,&QToolButton::toggled,resourceLimits_,&QWidget::setVisible);connect(resourceLimitsToggle_,&QToolButton::toggled,this,&SettingsWindow::viewStateChanged);
 Ui::role(resetAll,"quiet");auto* left=resources;auto* right=advancedPage;
 const auto defaults=Settings::defaults();
 auto number=[&](QFormLayout* form,const QString& key,const QString& name,const QString& unit){auto* edit=numbers_[key]=input(this,key);QWidget* editor=edit;if(key=="historyRetentionDays"){auto* combo=choices(this,"historyRetentionChoice",{});combo->setEditable(true);combo->setInsertPolicy(QComboBox::NoInsert);combo->addItem(putgd::strings::settings::settings_window::keep_forever(),QString{});combo->addItem(putgd::strings::settings::settings_window::n30_days(),"30");combo->addItem(putgd::strings::settings::settings_window::n90_days(),"90");combo->addItem(putgd::strings::settings::settings_window::n1_year(),"365");combo->setLineEdit(edit);editor=combo;// forever: the field shows the Forever choice. Text the choice puts there (settingForever) keeps it; any other text
// clears it; the combo landing on the choice by itself (its popup, the keyboard) sets it.
const auto showForever=[edit](const std::function<void()>& put){edit->setProperty("settingForever",true);put();edit->setProperty("settingForever",false);edit->setProperty("forever",true);};
connect(edit,&QLineEdit::textChanged,edit,[edit]{edit->setProperty("forever",edit->property("settingForever").toBool());});connect(combo,&QComboBox::currentIndexChanged,edit,[edit](int index){if(index==0)edit->setProperty("forever",true);});
connect(combo,&QComboBox::activated,this,[this,combo,edit,showForever](int index){if(index==0)showForever([combo,edit]{combo->setCurrentIndex(0);edit->setText(combo->itemText(0));});else edit->setText(combo->itemData(index).toString());queueEdit(edit);});connect(edit,&QLineEdit::textChanged,combo,[combo,showForever](const QString& value){if(value.isEmpty())showForever([combo]{combo->setCurrentIndex(-1);combo->setCurrentIndex(0);});});}
  else if(key=="previewCacheBytes"){
   namespace labels=strings::settings::settings_window;
   auto* combo=choices(this,"previewCacheChoice",{});combo->setEditable(true);combo->setInsertPolicy(QComboBox::NoInsert);
   combo->addItem(labels::preview_disabled(),"0");
   for(int size:{256,512,1024})combo->addItem(labels::preview_preset(QString::number(size)),QString::number(size));
   combo->addItem(labels::preview_gb(),"2048");combo->addItem(labels::preview_custom(),QString{});
   combo->setLineEdit(edit);editor=combo;
   // Qt puts the translated label in the line edit before activated().
   // Only numeric values participate in autosave. Custom selects the last
   // value for replacement without making an empty edit.
   connect(edit,&QLineEdit::textChanged,this,[combo,edit](const QString& text){
    const bool label=combo->findText(text)>=0;
    edit->setProperty("presetLabel",label);
    if(!label&&ByteSize::fromDecimal(text,displayUnit("previewCacheBytes")).isDouble())edit->setProperty("lastNumber",text);
   });
   connect(combo,&QComboBox::activated,this,[this,combo,edit](int index){
    const auto value=combo->itemData(index).toString();
    if(value.isEmpty()){
     const QScopedValueRollback quiet(loading_,true);
     edit->setText(edit->property("lastNumber").toString());edit->setProperty("presetLabel",false);
     edit->setFocus();edit->selectAll();return;
    }
    edit->setText(value);queueEdit(edit);
   });
  }
  else if(key=="failedArtifactDays"){auto* combo=choices(this,"failedArtifactChoice",{});combo->addItem(putgd::strings::settings::settings_window::keep_forever(),"0");for(const int days:{1,3,7,14,30,90})combo->addItem(putgd::strings::settings::settings_window::days_count(days),QString::number(days));
   // Retain the numeric binding and agent identity behind the named choice.
   edit->hide();editor=combo;connect(combo,&QComboBox::currentIndexChanged,this,[combo,edit](int index){if(index>=0)edit->setText(combo->itemData(index).toString());});connect(edit,&QLineEdit::textChanged,combo,[combo](const QString& value){bool valid=false;const auto days=value.toLongLong(&valid);if(!valid||days<0)return;const auto stored=QString::number(days);const QSignalBlocker block(combo);int index=combo->findData(stored);if(index<0){combo->addItem(putgd::strings::settings::settings_window::days_count(days),stored);index=combo->count()-1;}combo->setCurrentIndex(index);});}
  // File, batch and waiting-upload sizes: Auto follows this computer's memory, an empty field is No limit.
  else if(Settings::artifactByteLimitKeys().contains(key)){auto* combo=choices(this,key+"Choice",{});combo->setEditable(true);combo->setInsertPolicy(QComboBox::NoInsert);combo->addItem(putgd::strings::settings::settings_window::auto_choice(),QStringLiteral("Auto"));combo->addItem(putgd::strings::settings::settings_window::no_limit(),QString{});combo->setLineEdit(edit);edit->setPlaceholderText(putgd::strings::settings::settings_window::no_limit());editor=combo;connect(combo,&QComboBox::activated,this,[this,combo,edit](int index){edit->setText(combo->itemData(index).toString());queueEdit(edit);});}
  if(editor!=edit&&key!="historyRetentionDays"&&key!="failedArtifactDays")editor->setProperty("formWidth",120);const bool retention=defaults["retention"].toObject().contains(key);auto* wrap=setting(form,name,editor,QString(retention?"/retention/":"/limits/")+key,{},key=="failedArtifactDays"?QString{}:unit);if(editor!=edit){errors_[edit]=errors_[editor];edit->setAccessibleName(editor->accessibleName());edit->setAccessibleDescription(editor->accessibleDescription());edit->setProperty("settingDescription",editor->property("settingDescription"));bind(edit,QString(retention?"/retention/":"/limits/")+key);}if(key.endsWith("Bytes")){const auto description=editor->accessibleDescription()+"";editor->setAccessibleDescription(description);edit->setAccessibleDescription(description);editor->setProperty("settingDescription",description);edit->setProperty("settingDescription",description);}const QJsonValue value=retention?defaults["retention"].toObject()[key]:defaults["limits"].toObject()[key];const qint64 factor=displayUnit(key);const auto text=value.isNull()?QString{}:value.isString()?QStringLiteral("Auto"):ByteSize::exact(value.toInteger(),factor);edit->setProperty("defaultText",text);if(!retention)connect(edit,&QLineEdit::textChanged,this,[this]{updateResourceLimits();});if(!unit.isEmpty()){for(auto* suffix:wrap->findChildren<QLabel*>())if(suffix->property("visualRole")=="unitSuffix"){suffix->setObjectName(key+"Unit");auto updateUnit=[edit,editor,suffix]{const auto value=edit->text().trimmed();bool numeric=false;value.toDouble(&numeric);const bool showUnit=numeric&&edit->objectName()!="failedArtifactDays";suffix->setVisible(showUnit);editor->setProperty("hasUnit",showUnit);editor->update();};connect(edit,&QLineEdit::textChanged,this,updateUnit);updateUnit();}}auto* reset=new QPushButton(putgd::strings::settings::settings_window::reset());reset->setAccessibleName(putgd::strings::settings::settings_window::reset_to_default(name));reset->setToolTip(text.isEmpty()?putgd::strings::settings::settings_window::default_value(key=="historyRetentionDays"?putgd::strings::settings::settings_window::keep_forever():putgd::strings::settings::settings_window::no_limit()):unit.isEmpty()||text=="Auto"?putgd::strings::settings::settings_window::default_value(text=="Auto"?putgd::strings::settings::settings_window::auto_choice():text):putgd::strings::settings::settings_window::default_value_unit(text,unit));auto* row=qobject_cast<QHBoxLayout*>(wrap->layout()->itemAt(0)->layout());
  // Exact value boxes stay compact; their suffixes carry the units. A changed value
  // gets Reset beside it, an unchanged one nothing.
  if(!qobject_cast<QComboBox*>(editor))editor->setFixedWidth(Ui::scaled(120));for(int i=0;i<row->count();++i)row->setStretch(i,0);
  // What Auto resolves to on this computer (#149), from settings.get effectiveLimits.
  if(Settings::artifactByteLimitKeys().contains(key)){auto* resolved=limitHints_[key]=new QLabel;resolved->setObjectName(key+"Resolved");Ui::role(resolved,"muted");resolved->setWordWrap(true);resolved->hide();
   // Below the value and its unit, so a long hint never stretches that control row.
   qobject_cast<QVBoxLayout*>(wrap->layout())->insertWidget(1,resolved);connect(edit,&QLineEdit::textChanged,this,[this]{updateLimitHints();});}
  row->addWidget(reset);row->addStretch(1);auto update=[=]{const auto value=showsForever(edit)?(key=="failedArtifactDays"?QString("0"):QString{}):edit->text();const bool changed=value!=text;reset->setVisible(changed);wrap->setProperty("changed",changed);wrap->style()->unpolish(wrap);wrap->style()->polish(wrap);};connect(edit,&QLineEdit::textChanged,this,update);if(auto* combo=qobject_cast<QComboBox*>(editor))connect(combo,&QComboBox::currentIndexChanged,this,update);connect(reset,&QPushButton::clicked,this,[=,this]{edit->setText(text);queueEdit(edit);});update();};
 auto* uploads=section(left,putgd::strings::settings::settings_window::uploads());number(uploads,"concurrentUploads",putgd::strings::settings::settings_window::uploads_at_once(),{});number(uploads,"maxFileBytes",putgd::strings::settings::settings_window::largest_file(),putgd::strings::settings::settings_window::unit_gb());number(uploads,"maxBatchBytes",putgd::strings::settings::settings_window::largest_batch(),putgd::strings::settings::settings_window::unit_gb());number(uploads,"pendingArtifactBytes",putgd::strings::settings::settings_window::space_queued_files(),putgd::strings::settings::settings_window::unit_gb());number(uploads,"maxFiles",putgd::strings::settings::settings_window::files_in_a_batch(),{});number(uploads,"pendingOperations",putgd::strings::settings::settings_window::queued_actions(),{});
 uploadReserveHint_=new QLabel;uploadReserveHint_->setObjectName("uploadReserveHint");uploadReserveHint_->setWordWrap(true);Ui::role(uploadReserveHint_,"muted");qobject_cast<QVBoxLayout*>(errors_[numbers_["pendingArtifactBytes"]]->parentWidget()->layout())->insertWidget(1,uploadReserveHint_);
 auto* images=section(left,putgd::strings::settings::settings_window::images_clipboard());number(images,"imageBytes",putgd::strings::settings::settings_window::largest_image(),putgd::strings::settings::settings_window::unit_mb());number(images,"imagePixels",putgd::strings::settings::settings_window::largest_image_size(),putgd::strings::settings::settings_window::unit_megapixels());number(images,"clipboardTextBytes",putgd::strings::settings::settings_window::clipboard_text_limit(),putgd::strings::settings::settings_window::unit_mb());
 auto* memory=section(left,putgd::strings::settings::settings_window::memory_cache());number(memory,"pendingImageBytes",putgd::strings::settings::settings_window::memory_queued_images(),putgd::strings::settings::settings_window::unit_mb());
 {
  namespace labels=strings::settings::settings_window;
  auto* storage=section(advancedPage,labels::preview_storage(),labels::preview_privacy());
  number(storage,"previewCacheBytes",labels::preview_budget(),labels::unit_mb());
  unlimitedPreviews_=new PreferenceCheck(labels::preview_unlimited());unlimitedPreviews_->setObjectName("unlimitedPreviews");
  setting(storage,labels::preview_unlimited(),unlimitedPreviews_,"/retention/unlimitedPreviews");
  connect(numbers_["previewCacheBytes"],&QLineEdit::textChanged,this,[this](const QString& text){
   const auto value=ByteSize::fromDecimal(text,displayUnit("previewCacheBytes"));
   if(!value.isDouble())return;
   unlimitedPreviews_->setEnabled(value.toInteger()>0);
   if(!value.toInteger()&&!loading_)unlimitedPreviews_->setChecked(false);
  });
  previewUsage_=new QLabel;previewUsage_->setObjectName("previewUsage");previewUsage_->setWordWrap(true);previewUsage_->setTextFormat(Qt::PlainText);storage->addRow(previewUsage_);
  auto* actions=new QWidget;
  auto* line=new QHBoxLayout(actions);line->setContentsMargins(space(Space::l),space(Space::s),space(Space::l),space(Space::m));line->setSpacing(space(Space::s));
  auto button=[line](const QString& name,const QString& caption){
   auto* control=new QPushButton(caption);control->setObjectName(name);line->addWidget(control);return control;
  };
  scanPreviews_=button("scanPreviews",labels::preview_scan());
  downloadPreviews_=new QCheckBox(labels::preview_remote());downloadPreviews_->setObjectName("downloadPreviews");storage->addRow(downloadPreviews_);downloadPreviews_->hide();
  auto* cost=new QLabel(labels::preview_cost());cost->setWordWrap(true);Ui::role(cost,"muted");storage->addRow(cost);cost->hide();
  connect(downloadPreviews_,&QCheckBox::toggled,cost,&QWidget::setVisible);
  restorePreviews_=button("restorePreviews",labels::preview_restore());Ui::role(restorePreviews_,"primary");restorePreviews_->hide();
  connect(downloadPreviews_,&QCheckBox::toggled,this,[this](bool on){restorePreviews_->setEnabled(on||restorePreviews_->property("hasLocal").toBool());});
  cancelPreviews_=button("cancelPreviews",labels::preview_cancel());cancelPreviews_->hide();
  connect(scanPreviews_,&QPushButton::clicked,this,[this]{previewRequest({{"action","scan"}});});
  connect(restorePreviews_,&QPushButton::clicked,this,[this]{previewRequest({{"action","restore"},{"jobId",previewJob_},{"allowRemote",downloadPreviews_->isChecked()}});});
  connect(cancelPreviews_,&QPushButton::clicked,this,[this]{previewRequest({{"action","cancel"},{"jobId",previewJob_}});});
  line->addStretch();
  auto* clearMenu=Ui::toolButton({}, {},"quiet",actions);clearMenu->setObjectName("previewCleanup");clearMenu->setIcon(Ui::chromeIcon("more"));
  clearMenu->setAccessibleName(labels::preview_cleanup());clearMenu->setToolTip(labels::preview_cleanup());
  clearMenu->setPopupMode(QToolButton::InstantPopup);clearMenu->setMenu(new QMenu(clearMenu));line->addWidget(clearMenu);
  storage->addRow(actions);
  for(bool all:{false,true}){
   const auto caption=all?labels::preview_all():labels::preview_clear();
   auto* clear=clearMenu->menu()->addAction(caption);clear->setObjectName(all?"clearAllPreviews":"clearDetailedPreviews");
   connect(clear,&QAction::triggered,this,[this,all,caption]{
    if(Ui::confirm(this,labels::preview_storage(),all?labels::preview_warning():labels::preview_details_warning(),caption,true))
     previewRequest({{"action",all?"clearAll":"clearDetails"},{"confirm",true}});
   });
  }
  connect(tabs_,&QTabWidget::currentChanged,this,[this](int page){if(page==pageIndex("Advanced"))previewRequest({{"action","status"}});});
  // A burst of resident notifications needs one cheap status check.
  // Keep an unchanged completed scan and its explicit consent controls.
  auto* recheck=new QTimer(this);recheck->setSingleShot(true);
  connect(&settings_,&UiSession::operationsChanged,this,[this,recheck]{
   if(isVisible()&&tabs_->currentIndex()==pageIndex("Advanced")&&!recheck->isActive())recheck->start(150);
  });
  connect(recheck,&QTimer::timeout,this,[this]{
   if(!isVisible()||tabs_->currentIndex()!=pageIndex("Advanced")||previewJob_.isEmpty())return;
   const auto request=previewRequestId_;
   settings_.request("history.previews",{{"action","status"}},this,[this,request](Error e,QJsonObject state){
    if(e||request!=previewRequestId_)return;
    if(state["state"]=="stale")previewRequest({{"action","usage"}});
    else if(state["jobId"].toString()!=previewJob_)previewRequest({{"action","status"}});
   });
  });
 }
 auto* retention=section(right,putgd::strings::settings::settings_window::history());number(retention,"historyRetentionDays",putgd::strings::settings::settings_window::keep_history(),putgd::strings::settings::settings_window::days());number(retention,"failedArtifactDays",putgd::strings::settings::settings_window::keep_files_retry(),putgd::strings::settings::settings_window::days());auto* retryConsequence=PreferenceRows::caption(putgd::strings::settings::settings_window::after_period_local_retry_files());retryConsequence->setObjectName("failedArtifactConsequence");qobject_cast<QVBoxLayout*>(errors_[numbers_["failedArtifactDays"]]->parentWidget()->layout())->addWidget(retryConsequence);number(retention,"recentActivityLimit",putgd::strings::settings::settings_window::items_in_recent_list(),{});retention->addRow(resourceLimitsToggle_);retention->addRow(resourceLimits_);
 resources->addWidget(resetAll,0,Qt::AlignRight);connect(resetAll,&QPushButton::clicked,this,[this]{if(!Ui::confirm(this,putgd::strings::settings::settings_window::reset_limits_to_defaults_topic(),putgd::strings::settings::settings_window::reset_upload_image_clipboard_memory(),putgd::strings::settings::settings_window::reset_limits()))return;// #1704: the reset limits save as one operation.
  QStringList paths;{const QScopedValueRollback quiet(loading_,true);unlimitedPreviews_->setChecked(false);paths.append("/retention/unlimitedPreviews");for(auto* field:std::as_const(numbers_)){field->setText(field->property("defaultText").toString());if(const auto path=field->property("configPath").toString();!path.isEmpty())paths.append(path);}}
  for(auto* field:std::as_const(numbers_))inlineError(field,{});queueGlobal("limits",paths,findControl<QPushButton*>("resetAdvancedDefaults"));});
 // #1937: one switch that lifts every CPU share put.gd keeps for heavy work.
 auto* performanceForm=section(right,putgd::strings::settings::settings_window::performance());
 unhinged_=new PreferenceCheck(putgd::strings::settings::settings_window::unhinged_mode());unhinged_->setObjectName("unhingedMode");setting(performanceForm,putgd::strings::settings::settings_window::cpu_use(),unhinged_,"/preferences/unhingedMode");
 // Diagnostics (#122): what the persistent log holds and the package a maintainer needs.
 // Advanced, above Config file (#238); Reset limits to defaults leaves it alone.
 auto* diagnosticsForm=section(right,putgd::strings::settings::settings_window::diagnostics(),putgd::strings::settings::settings_window::logs_diagnostics_packages_stay_on());
 debugLogging_=new PreferenceCheck(putgd::strings::settings::settings_window::debug_log_duration());debugLogging_->setObjectName("debugLogging");auto* debugRow=setting(diagnosticsForm,putgd::strings::settings::settings_window::debug_logging(),debugLogging_,"/preferences/diagnostics/debugLogging");
 debugLoggingStatus_=new PreferenceCaption({});debugLoggingStatus_->setObjectName("debugLoggingStatus");debugLoggingStatus_->setWordWrap(true);Ui::role(debugLoggingStatus_,"muted");qobject_cast<QVBoxLayout*>(debugRow->layout())->addWidget(debugLoggingStatus_);
 logSummary_=new QLabel;logSummary_->setObjectName("logSummary");logSummary_->setWordWrap(true);Ui::role(logSummary_,"secondary");
 clearLogs_=new QPushButton(putgd::strings::settings::settings_window::clear_logs());clearLogs_->setObjectName("clearLogs");auto* logsRow=PreferenceRows::action(diagnosticsForm,putgd::strings::settings::settings_window::logs(),{},clearLogs_);auto* logCaptions=qobject_cast<QBoxLayout*>(logsRow->layout()->itemAt(0)->layout()->itemAt(0)->layout());logCaptions->addWidget(logSummary_);
 loggingWarning_=new QLabel;loggingWarning_->setObjectName("loggingDegraded");loggingWarning_->setWordWrap(true);Ui::role(loggingWarning_,"warning");loggingWarning_->hide();diagnosticsForm->addRow(loggingWarning_);
 uncleanExit_=new QLabel;uncleanExit_->setObjectName("uncleanExit");uncleanExit_->setWordWrap(true);Ui::role(uncleanExit_,"secondary");auto* exitRow=PreferenceRows::action(diagnosticsForm,putgd::strings::settings::settings_window::last_unclean_exit(),{},uncleanExit_);auto* exitLine=qobject_cast<QBoxLayout*>(exitRow->layout()->itemAt(0)->layout());exitLine->setAlignment(uncleanExit_,Qt::AlignRight|Qt::AlignBaseline);exitLine->setAlignment(exitLine->itemAt(0)->layout(),Qt::AlignBaseline);uncleanExit_->setAlignment(Qt::AlignRight);
 for(auto* value:{logSummary_,uncleanExit_}){const auto help=settingHelp({},value->objectName());value->setToolTip(help);value->setAccessibleDescription(help);value->setProperty("settingDescription",help);}
 auto* createPackage=new QPushButton(putgd::strings::settings::settings_window::create());createPackage->setObjectName("createDiagnosticsPackage");createPackage->setAccessibleName(putgd::strings::settings::settings_window::create_diagnostics_package());createPackage->setToolTip(putgd::strings::settings::settings_window::preview_save_a_redacted_zip());Ui::role(createPackage,"secondary");PreferenceRows::action(diagnosticsForm,putgd::strings::settings::settings_window::diagnostics_package(),putgd::strings::settings::settings_window::a_redacted_zip_you_can(),createPackage);
 connect(clearLogs_,&QPushButton::clicked,this,[this]{if(!Ui::confirm(this,putgd::strings::settings::settings_window::clear_logs_topic(),putgd::strings::settings::settings_window::every_put_gd_log_file(),putgd::strings::settings::settings_window::clear_logs_action(),true))return;clearLogs({});});
 connect(createPackage,&QPushButton::clicked,this,[this]{openDiagnosticsPackage();});

 auto* supportToggle=new QToolButton;supportToggle->setObjectName("desktopSupportDetailsToggle");supportToggle->setText(putgd::strings::settings::settings_window::desktop_support_details());Ui::disclosure(supportToggle);supportToggle->setProperty("uiFlush",true);diagnosticsForm->addRow(supportToggle);
 capabilities_=new FormRow;capabilities_->setObjectName("desktopSupportDetails");capabilities_->setAccessibleName(putgd::strings::settings::settings_window::desktop_support_diagnostics());auto* supportGrid=new QGridLayout(capabilities_);supportGrid->setContentsMargins(space(Space::l),space(Space::m),space(Space::l),space(Space::m));supportGrid->setHorizontalSpacing(0);supportGrid->setVerticalSpacing(space(Space::s));supportGrid->setColumnStretch(1,1);int supportRow=0;
 const auto supportEntry=[&](QLabel* key,QLabel* value){for(auto* label:{key,value}){label->setMinimumHeight(Ui::lineHeight(Ui::Type::body));label->setAlignment(Qt::AlignLeft|Qt::AlignBottom);}supportGrid->addWidget(key,supportRow,0,Qt::AlignLeft|Qt::AlignBottom);supportGrid->addWidget(value,supportRow++,1,Qt::AlignLeft|Qt::AlignBottom);};
 for(const auto& entry:QList<QPair<QString,QString>>{{"region",putgd::strings::settings::settings_window::region_capture()},{"shortcuts",putgd::strings::settings::settings_window::hotkeys()},{"tray",putgd::strings::settings::settings_window::tray()}}){auto* label=Ui::label(entry.second,"technical");Ui::role(label,"secondary");label->setWordWrap(true);label->setProperty("desktopSupportKey",true);auto* value=Ui::label(putgd::strings::settings::settings_window::not_reported(),"body");value->setObjectName("desktopSupport"+title(entry.first));value->setWordWrap(true);value->setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);supportEntry(label,value);}
 // A capture kind the desktop can't provide gets its own row with the adapter's reason (#1295); hidden while available.
 for(const auto& entry:QList<QPair<QString,QString>>{{"window",putgd::strings::settings::settings_window::window_capture()},{"desktop",putgd::strings::settings::settings_window::desktop_capture()},{"monitor",putgd::strings::settings::settings_window::monitor_capture()},{"delay",putgd::strings::settings::settings_window::delayed_capture()}}){auto* label=Ui::label(entry.second,"technical");Ui::role(label,"secondary");label->setWordWrap(true);label->setProperty("desktopSupportKey",true);label->setObjectName("desktopSupport"+title(entry.first)+"GapLabel");auto* value=Ui::label({},"body");value->setObjectName("desktopSupport"+title(entry.first)+"Gap");value->setProperty("desktopSupportWraps",true);value->setWordWrap(true);value->setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);supportEntry(label,value);supportGrid->setAlignment(label,Qt::AlignLeft|Qt::AlignTop);/* The reason takes the column's width: left-aligned it wrapped at its own narrow hint. */supportGrid->setAlignment(value,Qt::AlignTop);label->hide();value->hide();}
 // #1364: whether recordings can highlight clicks here, by which route, or why not.
 {auto* label=Ui::label(putgd::strings::settings::settings_window::click_highlights(),"technical");Ui::role(label,"secondary");label->setWordWrap(true);label->setProperty("desktopSupportKey",true);label->setObjectName("desktopSupportClickHighlightsLabel");auto* value=Ui::label(putgd::strings::settings::settings_window::not_reported(),"body");value->setObjectName("desktopSupportClickHighlights");value->setWordWrap(true);value->setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);supportEntry(label,value);supportGrid->setAlignment(label,Qt::AlignLeft|Qt::AlignTop);
  // The route and a target the desktop leaves out make several lines: the value takes its whole column
  // (a cell with an alignment gets the label's own narrow size hint) and the sizer below its wrapped height.
  supportGrid->setAlignment(value,Qt::Alignment());value->setProperty("desktopSupportWraps",true);}
 // Retain the richer integration readouts for existing agent consumers.
 for(const auto& key:QStringList{"integration","window","desktop"}){auto* value=new QLabel(capabilities_);value->setObjectName("desktopSupport"+title(key));value->hide();}
 configPath_=new Ui::ElidedLabel;configPath_->setObjectName("configPath");configPath_->setTextFormat(Qt::PlainText);configPath_->setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);Ui::role(configPath_,"path");static_cast<Ui::ElidedLabel*>(configPath_)->setElideMode(Qt::ElideMiddle);auto* configLabel=Ui::label(putgd::strings::settings::settings_window::configuration_file(),"secondary");configLabel->setObjectName("configPathLabel");configLabel->setBuddy(configPath_);configLabel->setWordWrap(true);configLabel->setProperty("desktopSupportKey",true);configLabel->setContentsMargins(0,space(Space::xs),0,0);configPath_->setContentsMargins(0,space(Space::xs),0,0);supportEntry(configLabel,configPath_);
 auto* configActions=new QHBoxLayout;configActions->setContentsMargins(0,0,0,0);configActions->setSpacing(0);auto* revealConfig=new QPushButton(putgd::strings::settings::settings_window::show_in_folder());revealConfig->setObjectName("showConfigInFolder");auto* editor=new QPushButton(putgd::strings::settings::settings_window::open_in_editor());editor->setObjectName("openConfigEditor");auto* reload=new QPushButton(putgd::strings::settings::settings_window::reload_from_file());reload->setObjectName("reloadSettings");reload->setToolTip(putgd::strings::settings::settings_window::reload_settings_from_the_configuration());auto* copyPath=new QPushButton(putgd::strings::settings::settings_window::copy_path());copyPath->setObjectName("copyConfigPath");copyPath->hide();configActions->addWidget(revealConfig);auto* fileDot1=Ui::label(" · ","secondary");configActions->addWidget(fileDot1);configActions->addWidget(editor);auto* fileDot2=Ui::label(" · ","secondary");configActions->addWidget(fileDot2);configActions->addWidget(reload);configActions->addSpacing(space(Space::s));configActions->addWidget(copyPath);configActions->addStretch();auto* fileActions=new QWidget;fileActions->setLayout(configActions);supportGrid->addWidget(fileActions,supportRow++,1);class FileActionsSizer final:public QObject{public:FileActionsSizer(QWidget* row,QBoxLayout* line,QLabel* a,QLabel* b):QObject(row),row_(row),line_(line),a_(a),b_(b){row->installEventFilter(this);}protected:bool eventFilter(QObject*,QEvent* event)override{if(event->type()==QEvent::Resize||event->type()==QEvent::Show||event->type()==QEvent::LayoutRequest){int needed=0;for(int i=0;i<line_->count();++i)if(auto* widget=line_->itemAt(i)->widget();widget&&(!widget->isHidden()||widget==a_||widget==b_))needed+=widget->sizeHint().width();const bool stack=row_->width()<needed;line_->setDirection(stack?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight);a_->setVisible(!stack);b_->setVisible(!stack);}return false;}private:QWidget* row_;QBoxLayout* line_;QLabel* a_;QLabel* b_;};new FileActionsSizer(fileActions,configActions,fileDot1,fileDot2);
 connect(revealConfig,&QPushButton::clicked,this,[this]{diagnosticsCommand({{"action","showConfigFolder"}},[g=QPointer<SettingsWindow>(this)](Error error,QJsonObject){if(g&&error)g->status(error);});});
 for(const auto& entry:QList<QPair<QString,QString>>{{"accepted",putgd::strings::settings::settings_window::accepted_revision()},{"observed",putgd::strings::settings::settings_window::observed_revision()}}){auto* label=Ui::label(entry.second,"secondary");label->setObjectName(entry.first+"RevisionLabel");label->setWordWrap(true);label->setProperty("desktopSupportKey",true);auto* value=new MetadataLabel;value->setObjectName(entry.first+"Revision");value->setWordWrap(true);value->setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);Ui::role(value,"path");value->setProperty("feedbackTone","warning");Ui::role(value,"path");supportEntry(label,value);}
 metadata_=new MetadataLabel(capabilities_);metadata_->setObjectName("settingsMetadata");metadata_->setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);metadata_->hide();
 auto* editorFailure=new QLabel(putgd::strings::settings::settings_window::couldnt_open_the_config_file());editorFailure->setObjectName("configEditorFailure");editorFailure->setWordWrap(true);Ui::role(editorFailure,"error");supportGrid->addWidget(editorFailure,supportRow++,1);editorFailure->hide();connect(copyPath,&QPushButton::clicked,this,[this]{qApp->clipboard()->setText(settings_.path());});connect(editor,&QPushButton::clicked,this,[this,editorFailure,copyPath]{host::openFile(settings_.path(),[failure=QPointer<QLabel>(editorFailure),copy=QPointer<QPushButton>(copyPath)](const QJsonObject& result){if(failure)failure->setVisible(!result["opened"].toBool());if(copy)copy->setVisible(!result["opened"].toBool());});});connect(reload,&QPushButton::clicked,this,&SettingsWindow::reloadFromFile);
 auto* closing=new QWidget;auto* closingBox=new QVBoxLayout(closing);closingBox->setContentsMargins(0,space(Space::xs),0,0);closingBox->setSpacing(space(Space::m));auto* rule=new Ui::Surface("surface",Qt::TopEdge);rule->setFixedHeight(1);closingBox->addWidget(rule);supportGrid->addWidget(closing,supportRow++,0,1,2);
 auto* diagnose=new QPushButton(putgd::strings::settings::settings_window::refresh_desktop_support());diagnose->setObjectName("refreshDesktopSupport");auto* copyDiagnostics=new QPushButton(putgd::strings::settings::settings_window::copy_details());copyDiagnostics->setObjectName("copyDesktopDetails");auto* diagnosticActions=new QHBoxLayout;diagnosticActions->setContentsMargins(0,0,0,0);diagnosticActions->setSpacing(space(Space::s));diagnosticActions->addWidget(diagnose);diagnosticActions->addStretch();diagnosticActions->addWidget(copyDiagnostics);for(auto* button:{revealConfig,editor,reload,copyPath,diagnose,copyDiagnostics}){Ui::role(button,"textAction");button->setProperty("uiFlush",true);button->setProperty("uiDensity","compact");}closingBox->addLayout(diagnosticActions);connect(diagnose,&QPushButton::clicked,this,[this]{settings_.refreshSnapshot();});connect(copyDiagnostics,&QPushButton::clicked,this,[this]{qApp->clipboard()->setText(QString::fromUtf8(QJsonDocument(settings_.diagnostics()).toJson(QJsonDocument::Indented))+"\n"+metadataText_);});
 class SupportKeysSizer final:public QObject{public:SupportKeysSizer(QWidget* panel,QGridLayout* grid):QObject(panel),panel_(panel),grid_(grid){panel->installEventFilter(this);for(auto* label:panel->findChildren<QLabel*>())if(label->property("desktopSupportWraps").toBool())label->installEventFilter(this);}protected:bool eventFilter(QObject*,QEvent* event)override{if(event->type()==QEvent::Resize||event->type()==QEvent::Show||event->type()==QEvent::LayoutRequest||event->type()==QEvent::FontChange){QList<QLabel*> keys;int widest=0;for(auto* label:panel_->findChildren<QLabel*>())if(label->property("desktopSupportKey").toBool()){keys.append(label);widest=qMax(widest,qCeil(QFontMetricsF(label->font()).horizontalAdvance(label->text()))+1);}const int width=qMin(widest+space(Space::l),qMax(160,int(panel_->width()*0.32)));if(grid_->columnMinimumWidth(0)!=width)grid_->setColumnMinimumWidth(0,width);for(auto* label:keys){if(label->width()!=width-space(Space::l))label->setFixedWidth(width-space(Space::l));label->setMinimumHeight(qMax(Ui::lineHeight(Ui::Type::body),label->heightForWidth(label->width())));}
  // A capture gap's reason (#1295) and the click highlights' route and limits (#1364) wrap over several
  // lines; each row takes the wrapped height.
  for(auto* label:panel_->findChildren<QLabel*>())if(label->property("desktopSupportWraps").toBool()&&label->wordWrap()&&!label->isHidden()&&label->width()>0){const int height=qMax(Ui::lineHeight(Ui::Type::body),label->heightForWidth(label->width()));if(label->minimumHeight()!=height)label->setMinimumHeight(height);}}return false;}private:QWidget* panel_;QGridLayout* grid_;};new SupportKeysSizer(capabilities_,supportGrid);
 diagnosticsForm->addRow(capabilities_);capabilities_->setProperty("preferenceRowInset",true);capabilities_->hide();connect(supportToggle,&QToolButton::toggled,this,[this](bool open){capabilities_->setVisible(open);emit viewStateChanged();});
 destinationPage_=new QWidget(this);destinationPage_->setObjectName("destinationsPage");destinationPage_->installEventFilter(this);auto* destinationLayout=new QHBoxLayout(destinationPage_);destinationLayout->setContentsMargins(0,0,0,0);destinationLayout->setSpacing(0);
 auto* destinationRail=new Ui::Surface("surface",Qt::RightEdge);destinationRail->setObjectName("destinationRail");destinationRail_=destinationRail;auto* railLayout=new QVBoxLayout(destinationRail);railLayout->setContentsMargins(space(Space::l),space(Space::l),space(Space::l),space(Space::l));railLayout->setSpacing(space(Space::m));auto* destinationList=new DestinationList;destinationList_=destinationList;destinationList_->setObjectName("destinationList");destinationList_->setAccessibleName(putgd::strings::settings::settings_window::destinations());destinationList_->setIconSize(QSize(Ui::scaled(Ui::Metric::icon),Ui::scaled(Ui::Metric::icon)));destinationList_->setWordWrap(false);destinationList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);railLayout->addWidget(destinationList_,1);auto* add=new QPushButton(Ui::icon("add"),putgd::strings::settings::settings_window::add_destination());addDestination_=add;Ui::role(add,"quiet");add->setProperty("alignLeft",true);add->setProperty("uiNavRow",true);add->setProperty("uiFlush",true);add->setProperty("noChevron",true);add->setProperty("uiIconBase",QSize(16,16));add->setIconSize(QSize(Ui::scaled(16),Ui::scaled(16)));add->setMinimumHeight(Ui::scaled(36));add->setAccessibleName(putgd::strings::settings::settings_window::add_destination());add->setObjectName("addS3Destination");railLayout->addWidget(add);destinationLayout->addWidget(destinationRail);destinationList_->setFrameShape(QFrame::NoFrame);destinationList_->setMouseTracking(true);Ui::transparentView(destinationList_);
 auto* destinationContent=new QWidget;destinationContent->setObjectName("destinationContent");auto* destinationContentLayout=new QVBoxLayout(destinationContent);destinationContentLayout->setContentsMargins(0,0,0,0);destinationContentLayout->setSpacing(0);
 // The status row below stays when the last destination, and its form, are gone (#3118).
 auto* destinationPane=new QVBoxLayout;destinationPane->setSpacing(0);destinationLayout->addLayout(destinationPane,1);destinationPane->addWidget(destinationContent,1);
 auto* destinationBody=new Ui::Surface("preferencePage");auto* pageLayout=new QVBoxLayout(destinationBody);pageLayout->setContentsMargins(space(Space::xxl),qMin(Ui::pageHeaderTop(),space(Space::l)),space(Space::xxl),space(Space::xl));pageLayout->setSpacing(space(Space::xxl));pageLayout->setAlignment(Qt::AlignTop);auto* destinationScroll=new QScrollArea;destinationScroll->setObjectName("destinationScroll");destinationScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);destinationScroll->setWidgetResizable(true);destinationScroll->setFrameShape(QFrame::NoFrame);destinationScroll->setWidget(destinationBody);destinationContentLayout->addWidget(destinationScroll,1);
 auto* emptyDestinations=new QLabel;emptyDestinations->setObjectName("destinationsEmpty");emptyDestinations->setWordWrap(true);emptyDestinations->setAlignment(Qt::AlignCenter);Ui::role(emptyDestinations,"muted");
 {
  namespace labels=strings::settings::settings_window;
  auto* page=new Ui::Surface("preferencePage");
  page->setObjectName("destinationStart");
  auto* surround=new QVBoxLayout(page);
  auto* panel=new QWidget;
  panel->setMaximumWidth(Ui::scaled(510));
  auto* column=new QVBoxLayout(panel);
  column->setSpacing(space(Space::m));
  column->setContentsMargins(space(Space::xl),space(Space::xl),space(Space::xl),space(Space::xl));
  auto* mark=new QLabel;
  const auto paintMark=[mark]{
   const int side=Ui::scaled(42);
   mark->setPixmap(Ui::icon("upload",Theme::current().accent).pixmap(side,side));
  };
  connect(&Theme::Notifier::instance(),&Theme::Notifier::changed,mark,paintMark);paintMark();
  column->addWidget(mark,0,Qt::AlignHCenter);
  emptyDestinations->setText(labels::start_destinations());
  Ui::role(emptyDestinations,"title");column->addWidget(emptyDestinations);
  auto* note=Ui::label(labels::destination_choice(),"secondary",panel);
  note->setWordWrap(true);note->setAlignment(Qt::AlignCenter);column->addWidget(note);
  auto* choices=new QWidget;
  choices->setObjectName("firstDestinationActions");
  auto* buttons=new QHBoxLayout(choices);
  buttons->setContentsMargins(0,space(Space::m),0,0);
  buttons->setSpacing(space(Space::s));
  auto* local=new QPushButton(Ui::icon("folder"),labels::local_copy_settings());
  local->setObjectName("emptyLocalCopies");
  connect(local,&QPushButton::clicked,this,&SettingsWindow::localCopiesRequested);
  buttons->addWidget(local);
  column->addWidget(choices,0,Qt::AlignHCenter);
  surround->addWidget(panel,0,Qt::AlignCenter);
  destinationPane->addWidget(page,1);
 }

 profile_=choices(this,"destinationProfile",{});profile_->hide();profileId_=input(this,"destinationId");profileId_->hide();providerJson_=new QPlainTextEdit(this);providerJson_->setObjectName("providerSettingsJson");providerJson_->hide();
 auto* destinationHeader=new QWidget;destinationHeader->setObjectName("destinationHeader");auto* headerLayout=new QGridLayout(destinationHeader);headerLayout->setContentsMargins(0,0,0,0);headerLayout->setHorizontalSpacing(space(Space::s));headerLayout->setVerticalSpacing(0);headerLayout->setColumnStretch(1,1);headerLayout->setRowMinimumHeight(0,Ui::scaled(Ui::Metric::control));pageLayout->addWidget(destinationHeader);
 auto* statusHolder=new QWidget(destinationHeader);statusHolder->setObjectName("destinationHeaderStatus");auto* statusLine=new QBoxLayout(QBoxLayout::LeftToRight,statusHolder);statusLine->setContentsMargins(0,0,0,0);statusLine->setSpacing(space(Space::s));
 auto* actionsHolder=new QWidget(destinationHeader);actionsHolder->setObjectName("destinationHeaderActions");auto* titleActions=new QHBoxLayout(actionsHolder);titleActions->setContentsMargins(space(Space::m)-space(Space::s),0,0,0);titleActions->setSpacing(space(Space::s));
 profileLabel_=new DestinationTitle(destinationHeader);profileLabel_->setFixedHeight(Ui::scaled(Ui::Metric::control));profileLabel_->setObjectName("destinationLabel");profileLabel_->setProperty("visualRole","editableTitle");Ui::showTextStartWhenUnfocused(profileLabel_);profileLabel_->setPlaceholderText(putgd::strings::settings::settings_window::destination_name());profileLabel_->setAccessibleName(putgd::strings::settings::settings_window::destination_name());bind(profileLabel_,"/profiles/{profile}/label");profileLabel_->setAccessibleDescription(putgd::strings::settings::settings_window::local_label_shown_in_menus());profileLabel_->setProperty("settingDescription",profileLabel_->accessibleDescription());auto* providerState=PreferenceRows::caption({});providerState->setParent(statusHolder);providerState->setObjectName("destinationProviderState");providerState->setProperty("uiStatus",false);Ui::role(providerState,"secondary");providerState->setWordWrap(false);providerState->setSizePolicy(QSizePolicy::Minimum,QSizePolicy::Preferred);statusLine->addWidget(providerState,0,Qt::AlignVCenter);auto* addCredentials=new QPushButton(putgd::strings::settings::settings_window::add_credentials(),statusHolder);addCredentials->setObjectName("addDestinationCredentials");Ui::role(addCredentials,"textAction");addCredentials->setProperty("uiFlush",true);addCredentials->hide();statusLine->addWidget(addCredentials,0,Qt::AlignVCenter);statusLine->addStretch(1);connect(addCredentials,&QPushButton::clicked,this,[this,destinationScroll]{QTimer::singleShot(0,this,[this,destinationScroll]{QWidget* field=access_->text().isEmpty()?access_:secret_;
   // A custom uploader has no key pair: go to its first secret value that still needs one, or to Store when all are typed.
   if(providerType_->currentData()==CustomUploaderPanel::provider()){field=uploader_?uploader_->credentialField():nullptr;if(!field)field=findControl<QPushButton*>("storeCredentials");}
   destinationScroll->widget()->layout()->activate();field->setFocus(Qt::TabFocusReason);destinationScroll->ensureWidgetVisible(field,space(Space::xl),space(Space::xl));const auto centre=field->mapTo(destinationScroll->widget(),field->rect().center());destinationScroll->ensureVisible(centre.x(),centre.y(),field->width()/2+space(Space::xl),field->height()/2+space(Space::xl));});});
 auto* testScope=new QLabel;testScope->setObjectName("destinationTestScope");testScope->setWordWrap(true);testScope->setTextFormat(Qt::PlainText);testScope->setProperty("uiStatus",true);Ui::role(testScope,"secondary");auto* test=new QPushButton(putgd::strings::settings::settings_window::test_upload_link());test->setObjectName("testDestination");test->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);defaultButton_=new QPushButton(putgd::strings::settings::settings_window::make(),actionsHolder);defaultButton_->setObjectName("makeDefaultDestination");titleActions->addWidget(defaultButton_);auto* more=new QPushButton(actionsHolder);more->setIcon(Ui::chromeIcon("more"));more->setToolTip(putgd::strings::settings::settings_window::destination_actions());more->setProperty("noChevron",true);more->setAccessibleName(putgd::strings::settings::settings_window::destination_actions());more->setObjectName("destinationActions");more->setFixedSize(Ui::scaled(36),Ui::scaled(36));titleActions->addWidget(more);
 headerLayout->addWidget(profileLabel_,0,0,Qt::AlignLeft|Qt::AlignVCenter);
 headerLayout->addWidget(statusHolder,0,1,Qt::AlignVCenter);
 headerLayout->addWidget(actionsHolder,0,2,Qt::AlignRight|Qt::AlignVCenter);
 auto* description=new QLabel(putgd::strings::settings::settings_window::amazon_s3_compatible_storage(),destinationHeader);description->setWordWrap(true);description->setObjectName("destinationProviderDescription");Ui::role(description,"bodySecondary");description->setContentsMargins(0,space(Space::s),0,0);headerLayout->addWidget(description,1,0,1,3);
 // The name stays readable (#2258, #3768): wide keeps name, state and actions on one row; medium wraps
 // actions under the name; narrow moves state (and Add credentials...) onto its own row so the title is
 // never squeezed to an ellipsis while actions stay beside the name when they fit or wrap below state.
 class HeaderFit final:public QObject{public:HeaderFit(QWidget* header,QGridLayout* grid,QLineEdit* title,QWidget* statusHolder,QBoxLayout* statusLine,QLabel* state,QPushButton* addCreds,QWidget* actionsHolder,QBoxLayout* actionsLine,QWidget* description):QObject(header),header_(header),grid_(grid),title_(title),statusHolder_(statusHolder),statusLine_(statusLine),state_(state),addCreds_(addCreds),actionsHolder_(actionsHolder),actionsLine_(actionsLine),description_(description){header->installEventFilter(this);for(QWidget* w:{static_cast<QWidget*>(title),statusHolder,static_cast<QWidget*>(state),static_cast<QWidget*>(addCreds),actionsHolder})w->installEventFilter(this);for(int i=0;i<actionsLine->count();++i)if(auto* w=actionsLine->itemAt(i)->widget())w->installEventFilter(this);connect(title,&QLineEdit::textChanged,this,[this]{schedule();});}
 protected:bool eventFilter(QObject*,QEvent* event)override{if(event->type()==QEvent::Resize||event->type()==QEvent::Show||event->type()==QEvent::ShowToParent||event->type()==QEvent::HideToParent||event->type()==QEvent::FontChange||event->type()==QEvent::LayoutRequest)schedule();return false;}
 private:
  void schedule(){if(scheduled_)return;scheduled_=true;QTimer::singleShot(0,this,[this]{scheduled_=false;fit();});}
  void fit(){
   const int room=header_->width();if(room<=0)return;
   const int gap=space(Space::s),actionGap=space(Space::m);
   const int titleW=title_->sizeHint().width();
   const bool stateShown=!state_->text().isEmpty();
   const bool addShown=!addCreds_->isHidden();
   const bool hasStatus=stateShown||addShown;
   const int stateW=stateShown?state_->fontMetrics().horizontalAdvance(state_->text()):0;
   const int addW=addShown?addCreds_->sizeHint().width():0;
   const int statusW=(stateShown?stateW:0)+(addShown?addW:0)+(stateShown&&addShown?gap:0);
   int actionsW=0,shownActions=0;
   for(int i=0;i<actionsLine_->count();++i)if(auto* w=actionsLine_->itemAt(i)->widget();w&&!w->isHidden()){actionsW+=(shownActions++?actionsLine_->spacing():0)+qMax(w->minimumWidth(),w->sizeHint().width());}
   // Mode 0: [title] [status] ... [actions]
   // Mode 1: [title] [status] / [actions]
   // Mode 2: [title] ... [actions] / [status]
   // Mode 3: [title] / [status] / [actions]
   int mode=0;
   if(titleW+(hasStatus?gap+statusW:0)+(shownActions?actionGap+actionsW:0)<=room)mode=0;
   else if(titleW+(hasStatus?gap+statusW:0)<=room)mode=1;
   else if(!hasStatus||titleW+(shownActions?actionGap+actionsW:0)<=room)mode=hasStatus?2:(titleW+(shownActions?actionGap+actionsW:0)<=room?0:1);
   else mode=3;
   const bool statusWrapped=mode>=2&&hasStatus;
   const bool actionsWrapped=mode==1||mode==3;
   const bool wrapState=statusWrapped&&stateShown&&((addShown&&statusW>room)||stateW>room);
   const bool stackStatus=statusWrapped&&stateShown&&addShown&&statusW>room;
   if(mode!=mode_||hasStatus!=hasStatus_||stackStatus!=stackStatus_||wrapState!=wrapState_){
    mode_=mode;hasStatus_=hasStatus;stackStatus_=stackStatus;wrapState_=wrapState;
    grid_->removeWidget(title_);grid_->removeWidget(statusHolder_);grid_->removeWidget(actionsHolder_);grid_->removeWidget(description_);
    for(int c=0;c<3;++c)grid_->setColumnStretch(c,0);
    statusHolder_->setVisible(hasStatus);
    state_->setWordWrap(wrapState);
    statusLine_->setDirection(stackStatus?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight);
    statusLine_->setContentsMargins(0,statusWrapped?space(Space::xs):0,0,0);
    actionsLine_->setContentsMargins(actionsWrapped?0:actionGap-gap,actionsWrapped?space(Space::xs):0,0,0);
    if(mode==0){
     grid_->setColumnStretch(1,1);
     grid_->addWidget(title_,0,0,Qt::AlignLeft|Qt::AlignVCenter);
     grid_->addWidget(statusHolder_,0,1,Qt::AlignVCenter);
     grid_->addWidget(actionsHolder_,0,2,Qt::AlignRight|Qt::AlignVCenter);
     grid_->addWidget(description_,1,0,1,3);
    }else if(mode==1){
     if(hasStatus){
      grid_->setColumnStretch(1,1);
      grid_->addWidget(title_,0,0,Qt::AlignLeft|Qt::AlignVCenter);
      grid_->addWidget(statusHolder_,0,1,1,2,Qt::AlignVCenter);
     }else{
      grid_->setColumnStretch(0,1);
      grid_->addWidget(title_,0,0,1,3,Qt::AlignVCenter);
     }
     grid_->addWidget(actionsHolder_,1,0,1,3,Qt::AlignLeft|Qt::AlignVCenter);
     grid_->addWidget(description_,2,0,1,3);
    }else if(mode==2){
     grid_->setColumnStretch(0,1);
     grid_->addWidget(title_,0,0,1,2,Qt::AlignVCenter);
     grid_->addWidget(actionsHolder_,0,2,Qt::AlignRight|Qt::AlignVCenter);
     grid_->addWidget(statusHolder_,1,0,1,3,Qt::AlignVCenter);
     grid_->addWidget(description_,2,0,1,3);
    }else{
     grid_->setColumnStretch(0,1);
     grid_->addWidget(title_,0,0,1,3,Qt::AlignVCenter);
     grid_->addWidget(statusHolder_,1,0,1,3,Qt::AlignVCenter);
     grid_->addWidget(actionsHolder_,2,0,1,3,Qt::AlignLeft|Qt::AlignVCenter);
     grid_->addWidget(description_,3,0,1,3);
    }
    header_->setProperty("actionsWrapped",actionsWrapped);
    header_->setProperty("statusWrapped",statusWrapped);
    header_->updateGeometry();
   }
  }
  QWidget* header_;QGridLayout* grid_;QLineEdit* title_;QWidget* statusHolder_;QBoxLayout* statusLine_;QLabel* state_;QPushButton* addCreds_;QWidget* actionsHolder_;QBoxLayout* actionsLine_;QWidget* description_;int mode_=0;bool hasStatus_=true,stackStatus_=false,wrapState_=false,scheduled_=false;};
 new HeaderFit(destinationHeader,headerLayout,profileLabel_,statusHolder,statusLine,providerState,addCredentials,actionsHolder,titleActions,description);
 {
  auto* overview=new QWidget;
  auto* row=new QHBoxLayout(overview);
  row->setContentsMargins(0,space(Space::xs),0,0);row->setSpacing(space(Space::m));
  auto* location=new Ui::ElidedLabel(overview);
  location->setObjectName("destinationLocation");
  location->setElideMode(Qt::ElideMiddle);location->setTextFormat(Qt::PlainText);
  location->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
  Ui::role(location,"secondary");
  auto* access=Ui::label({},"strong",overview);access->setObjectName("destinationAccess");
  row->addWidget(location,1);row->addWidget(access);
  auto* group=new QWidget;
  auto* stack=new QVBoxLayout(group);stack->setContentsMargins(0,0,0,0);stack->setSpacing(0);
  pageLayout->insertWidget(0,group);
  stack->addWidget(destinationHeader);stack->addWidget(overview);
 }
 auto* destinationMenu=new QMenu(more);more->setMenu(destinationMenu);auto* rename=destinationMenu->addAction(putgd::strings::settings::settings_window::rename_destination());rename->setObjectName("renameDestination");connect(rename,&QAction::triggered,this,[this]{QTimer::singleShot(0,this,[this]{profileLabel_->setFocus(Qt::ShortcutFocusReason);profileLabel_->selectAll();});});destinationMenu->addSeparator();auto* serviceMenu=destinationMenu->addMenu(putgd::strings::settings::settings_window::storage_service());serviceMenu->setObjectName("storageServiceMenu");auto* services=new QActionGroup(serviceMenu);services->setObjectName("storageServices");services->setExclusive(true);
 const auto populateDestinationMenu=[](QMenu* menu,const auto& addEntry){
  QString currentGroup;bool started=false;
  for(const auto& type:destinationTypes()){
   if(!started||type.group!=currentGroup){
    if(!type.group.isEmpty())menu->addSection(type.group);
    else if(started)menu->addSeparator();
    currentGroup=type.group;
   }
   started=true;
   addEntry(menu,type);
  }
 };
 populateDestinationMenu(serviceMenu,[this,services](QMenu* menu,const DestinationType& type){
  auto* action=menu->addAction(type.label);action->setCheckable(true);action->setData(type.id);services->addAction(action);
  connect(action,&QAction::triggered,this,[this,action]{providerType_->setCurrentIndex(providerType_->findData(action->data()));});
 });
 auto* remove=new QPushButton(putgd::strings::settings::settings_window::remove_destination(),this);remove->setObjectName("removeDestination");remove->hide();connect(destinationMenu->addAction(putgd::strings::settings::settings_window::remove_destination_menu()),&QAction::triggered,remove,&QPushButton::click);destinationMenu->addSeparator();moveUp_=destinationMenu->addAction(putgd::strings::settings::settings_window::move_up());moveDown_=destinationMenu->addAction(putgd::strings::settings::settings_window::move_down());
 for(auto* move:{moveUp_,moveDown_}){move->setObjectName(move==moveUp_?"moveDestinationUp":"moveDestinationDown");move->setShortcut(QKeySequence(Qt::ALT|(move==moveUp_?Qt::Key_Up:Qt::Key_Down)));move->setShortcutContext(Qt::WidgetShortcut);destinationList_->addAction(move);connect(move,&QAction::triggered,this,[this,move]{QJsonObject result;if(auto error=moveSelectedDestination(move==moveUp_?-1:1,{},result))status(error);});}
 destinationList->moveRequested=[this](int from,int to){if(auto error=moveDestination(from,to))status(error);};
 destinationMenu->addSeparator();connect(destinationMenu->addAction(putgd::strings::settings::settings_window::copy_details()),&QAction::triggered,this,[this]{qApp->clipboard()->setText(QString::fromUtf8(QJsonDocument(editedProfile()).toJson(QJsonDocument::Indented)));});
 auto* dev=new QPushButton(putgd::strings::settings::settings_window::import_development_s3(),this);dev->setObjectName("importDevelopmentS3");dev->hide();auto* addMenu=new QMenu(add);addMenu->setObjectName("destinationAddMenu");add->setMenu(addMenu);
 populateDestinationMenu(addMenu,[this](QMenu* menu,const DestinationType& type){
  auto* item=menu->addAction(type.label);item->setObjectName(type.addActionName);item->setData(type.id);
  connect(item,&QAction::triggered,this,[this,type]{const auto count=profile_->count();const auto linkFor=std::exchange(otherUploadsAddFor_,{});addS3Profile(type.defaultName,{},type.id);if(profile_->count()==count)return;if(!linkFor.isEmpty()){linkHost_=linkFor;linkNew_=profileId_->text();}if(type.id!="s3")queueEdit(profileLabel_);});
 });
#ifndef NDEBUG
 addMenu->addSeparator();
 connect(addMenu->addAction(putgd::strings::settings::settings_window::import_development_s3()),&QAction::triggered,dev,&QPushButton::click);
#endif
 auto* destinationDetails=PreferenceRows::card(pageLayout,putgd::strings::settings::settings_window::where_files_go());destinationDetails->parentWidget()->setObjectName("destinationEditor");
 providerType_=choices(this,"storageProvider",{});for(const auto& type:destinationTypes())providerType_->addItem(type.label,type.id);connect(providerType_,&QComboBox::currentIndexChanged,this,[this,services]{for(auto* action:services->actions())action->setChecked(action->data()==providerType_->currentData());});setting(destinationDetails,putgd::strings::settings::settings_window::storage_service(),providerType_,"/profiles/{profile}");
 auto* s3Service=choices(this,"s3Service",{"Amazon S3",putgd::strings::settings::settings_window::other_s3_compatible()});s3Service->setAccessibleName(putgd::strings::settings::settings_window::s3_compatible_service());auto* s3ServiceRow=setting(destinationDetails,putgd::strings::settings::settings_window::s3_service(),s3Service,{});s3Service->setAccessibleName(putgd::strings::settings::settings_window::s3_compatible_service());
 // #1678: Cloudflare R2 names its account and jurisdiction; put.gd builds the endpoint from them.
 r2AccountId_=input(this,"r2AccountId");r2AccountId_->setPlaceholderText(putgd::strings::settings::settings_window::n32_characters_such_as_0123456789abcdef0123456789abcdef());
 auto* r2AccountRow=setting(destinationDetails,putgd::strings::settings::settings_window::account_id(),r2AccountId_,"/profiles/{profile}/settings/accountId",putgd::strings::settings::settings_window::r2_overview_account_details_pasting());r2AccountRow->setProperty("preferenceInline",true);
 r2Jurisdiction_=choices(this,"r2Jurisdiction",{});r2Jurisdiction_->addItem(putgd::strings::settings::settings_window::default_jurisdiction(),"default");r2Jurisdiction_->addItem(putgd::strings::settings::settings_window::eu(),"eu");r2Jurisdiction_->addItem(putgd::strings::settings::settings_window::fedramp(),"fedramp");
 auto* r2JurisdictionRow=setting(destinationDetails,putgd::strings::settings::settings_window::jurisdiction(),r2Jurisdiction_,"/profiles/{profile}/settings/jurisdiction");
 // The dashboard's S3 API address fills Account ID, Jurisdiction and Bucket at once, read from the
 // raw text and only when every part is valid: on a paste (the queue's TypingWatch marks it) or when
 // edited text is finished, never part-way through typing it. Connected before the queue's own
 // handlers, so the edit they then queue is the field group with all three filled in (#1704).
 const auto readS3ApiAddress=[this]{
  if(loading_||providerType_->currentData()!=r2::providerId)return;
  const auto address=r2::parseS3ApiAddress(r2AccountId_->text());if(!address)return;
  // An address with no bucket, for another account or jurisdiction than the one the bucket shown came
  // with, leaves Bucket empty: saving that bucket with this account would be wrong.
  const auto from=address->accountId+"|"+address->jurisdiction;
  const auto bucketFrom=r2BucketFrom_.value(profileId_->text());
  const bool otherAccount=!bucketFrom.section('|',0,0).isEmpty()&&bucketFrom!=from;
  const QSignalBlocker account(r2AccountId_),jurisdiction(r2Jurisdiction_),bucket(s3_["bucket"]);
  r2AccountId_->setText(address->accountId);r2Jurisdiction_->setCurrentIndex(r2Jurisdiction_->findData(address->jurisdiction));if(!address->bucket.isEmpty())s3_["bucket"]->setText(address->bucket);else if(otherAccount)s3_["bucket"]->clear();
  if(!address->bucket.isEmpty()||otherAccount)r2BucketFrom_[profileId_->text()]=from;
 };
 connect(r2AccountId_,&QLineEdit::textChanged,this,[this,readS3ApiAddress]{if(pasting_==r2AccountId_)readS3ApiAddress();});
 connect(r2AccountId_,&QLineEdit::editingFinished,this,[this,readS3ApiAddress]{if(r2AccountId_->isModified())readS3ApiAddress();});
 // An S3 destination on Cloudflare R2 offers to become a Cloudflare R2 destination: same name, ID,
 // routes and credentials. Only this click converts it.
 auto* moveToR2=new QPushButton(putgd::strings::settings::settings_window::move_to_cloudflare_r2(),this);moveToR2->setObjectName("moveToCloudflareR2");moveToR2->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);
 auto* moveToR2Row=setting(destinationDetails,"Cloudflare R2",moveToR2,{},putgd::strings::settings::settings_window::move_to_r2_hint());
 moveToR2->setAccessibleName(moveToR2->text());moveToR2Row->setObjectName("moveToCloudflareR2Row");moveToR2Row->setProperty("preferenceInline",true);
 // Left-aligned in its row, as the other row actions are.
 for(auto* line:moveToR2Row->findChildren<QHBoxLayout*>())if(line->indexOf(moveToR2)>=0)line->setAlignment(moveToR2,Qt::AlignLeft|Qt::AlignVCenter);
 connect(moveToR2,&QPushButton::clicked,this,&SettingsWindow::moveToCloudflareR2);
 const QHash<QString,QString> s3Labels{{"bucket",putgd::strings::settings::settings_window::bucket_field()},{"region",putgd::strings::settings::settings_window::region()},{"endpoint",putgd::strings::settings::settings_window::endpoint_field()},{"objectPrefix",putgd::strings::settings::settings_window::folder_in_bucket()},{"publicUrlBase",putgd::strings::settings::settings_window::link_domain()},{"storageClass",putgd::strings::settings::settings_window::storage()},{"connectTimeoutMs",putgd::strings::settings::settings_window::connect_timeout()},{"requestTimeoutMs",putgd::strings::settings::settings_window::request_timeout()},{"lowSpeedBytesPerSecond",putgd::strings::settings::settings_window::minimum_transfer_speed()},{"lowSpeedTimeSeconds",putgd::strings::settings::settings_window::low_speed_window()}};
 for(const auto& key:QStringList{"bucket","region","endpoint","objectPrefix","publicUrlBase","storageClass","connectTimeoutMs","requestTimeoutMs","lowSpeedBytesPerSecond","lowSpeedTimeSeconds"})s3_[key]=input(this,"s3"+title(key));
 auto* bucketHint=setting(destinationDetails,putgd::strings::settings::settings_window::bucket_field(),s3_["bucket"],"/profiles/{profile}/settings/bucket",putgd::strings::settings::settings_window::required_before_uploads_can_go());bucketHint->setProperty("preferenceInline",true);auto* bucketText=bucketHint->findChild<QLabel*>("s3BucketHint");bucketText->setTextFormat(Qt::PlainText);// Cloudflare R2 has no URI scheme of its own, so its place is said in words rather than as s3://.
 auto updateBucketHint=[this,bucketText]{const auto place=s3_["bucket"]->text()+"/"+s3_["objectPrefix"]->text();const auto provider=providerType_->currentData().toString();static_cast<Ui::ElidedLabel*>(bucketText)->setText(s3_["bucket"]->text().isEmpty()?putgd::strings::settings::settings_window::required_before_uploads_can_go():provider==r2::providerId?putgd::strings::settings::settings_window::uploads_go_to_r2(place):putgd::strings::settings::settings_window::uploads_go_to(QString(provider=="backblaze-b2"?"b2://":provider==gcs::providerId?"gs://":"s3://")+place));};connect(providerType_,&QComboBox::currentIndexChanged,this,updateBucketHint);connect(s3_["bucket"],&QLineEdit::textChanged,this,updateBucketHint);connect(s3_["bucket"],&QLineEdit::textChanged,this,[this]{if(!loading_&&providerType_->currentData()==r2::providerId)r2BucketFrom_[profileId_->text()]=r2AccountId_->text()+"|"+r2Jurisdiction_->currentData().toString();});connect(s3_["objectPrefix"],&QLineEdit::textChanged,this,updateBucketHint);updateBucketHint();s3_["bucket"]->setPlaceholderText(putgd::strings::settings::settings_window::my_screenshots());
 // A Cloudflare R2 destination saves as one profile once every field is valid (#1699): this line says
 // when what the form shows isn't saved and won't be as it is, and why.
 r2UnitStatus_=new QLabel;r2UnitStatus_->setObjectName("r2UnitStatus");r2UnitStatus_->setWordWrap(true);Ui::role(r2UnitStatus_,"warning");destinationDetails->addRow(QString(),r2UnitStatus_);r2UnitStatus_->hide();
 regionChoices_=choices(this,"s3RegionChoices",s3Regions());regionChoices_->setEditable(true);regionChoices_->setInsertPolicy(QComboBox::NoInsert);regionChoices_->setLineEdit(s3_["region"]);setting(destinationDetails,putgd::strings::settings::settings_window::region(),regionChoices_,"/profiles/{profile}/settings/region");bind(s3_["region"],"/profiles/{profile}/settings/region");
 errors_[s3_["region"]]=errors_[regionChoices_];
 setting(destinationDetails,putgd::strings::settings::settings_window::folder_in_bucket(),s3_["objectPrefix"],"/profiles/{profile}/settings/objectPrefix",putgd::strings::settings::settings_window::optional())->setProperty("preferenceInline",true);
 s3_["objectPrefix"]->setPlaceholderText(putgd::strings::settings::settings_window::bucket_root());
 auto* links=PreferenceRows::card(pageLayout,putgd::strings::settings::settings_window::links());linksPanel_=links->parentWidget();// What the upload asks S3 for, not a promise about who can open the link.
 acl_=choices(this,"s3AclMode",{"omit","public-read"});for(int i=0;i<acl_->count();++i)acl_->setItemData(i,acl_->itemText(i));acl_->setItemText(0,putgd::strings::settings::settings_window::use_bucket_policy());acl_->setItemText(1,putgd::strings::settings::settings_window::request_read());auto* aclRow=setting(links,putgd::strings::settings::settings_window::upload_access_request(),acl_,"/profiles/{profile}/settings/aclMode",putgd::strings::settings::settings_window::bucket_policy_also_controls_access());auto* aclHint=aclRow->findChild<QLabel*>("s3AclModeHint");b2LinkMode_=choices(this,"b2LinkMode",{});b2LinkMode_->addItem(putgd::strings::settings::settings_window::bucket_links_that_never_expire(),"public");b2LinkMode_->addItem(putgd::strings::settings::settings_window::bucket_links_that_expire(),"authorized");auto* b2ModeRow=setting(links,putgd::strings::settings::settings_window::who_can_open_files(),b2LinkMode_,"/profiles/{profile}/settings/linkMode");b2LinkDays_=Ui::wheelSafe<QSpinBox>();b2LinkDays_->setObjectName("b2LinkDays");b2LinkDays_->setRange(1,b2::maximumLinkDays);b2LinkDays_->setSuffix(QLatin1Char(' ')+putgd::strings::settings::settings_window::days_suffix());auto* b2DaysRow=setting(links,putgd::strings::settings::settings_window::links_last(),b2LinkDays_,"/profiles/{profile}/settings/linkValidityDays",putgd::strings::settings::settings_window::presigned_host_hint());auto* b2DaysHint=b2DaysRow->findChild<QLabel*>("b2LinkDaysHint");connect(b2LinkMode_,&QComboBox::activated,this,[this]{queueEdit(b2LinkMode_);queueEdit(b2LinkDays_);if(providerType_->currentData()=="backblaze-b2")queueEdit(s3_["publicUrlBase"]);updateProviderVisibility_();});connect(b2LinkDays_,&QSpinBox::editingFinished,this,[this]{queueEdit(b2LinkDays_);});auto* linkDomainRow=setting(links,putgd::strings::settings::settings_window::link_domain(),s3_["publicUrlBase"],"/profiles/{profile}/settings/publicUrlBase");s3_["publicUrlBase"]->setPlaceholderText("https://i.example.com");linkExample_=new Ui::ElidedLabel;linkExample_->setObjectName("linkExample");linkExample_->setWordWrap(false);static_cast<Ui::ElidedLabel*>(linkExample_)->setElideMode(Qt::ElideMiddle);linkExample_->setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);linkExample_->setAccessibleName(putgd::strings::settings::settings_window::example_link());Ui::role(linkExample_,"secondary");Ui::setMono(linkExample_,Ui::Type::technical);auto* exampleLine=new QWidget;exampleLine->setObjectName("linkExampleLine");auto* exampleBox=new QHBoxLayout(exampleLine);exampleBox->setContentsMargins(0,0,0,0);exampleBox->setSpacing(space(Space::xs));exampleBox->addWidget(Ui::label(putgd::strings::settings::settings_window::example(),"secondary"));exampleBox->addWidget(linkExample_,1);linkDomainRow->layout()->addWidget(exampleLine);
 // R2's S3 endpoint never serves public reads (#1679), so public links there need the bucket's
 // r2.dev address or a custom domain: an empty Link domain is called out before any test.
 auto* r2LinkWarning=new QLabel(putgd::strings::settings::settings_window::cloudflare_r2_doesnt_serve_links());r2LinkWarning->setObjectName("r2LinkDomainWarning");r2LinkWarning->setWordWrap(true);Ui::role(r2LinkWarning,"warning");links->addRow(QString(),r2LinkWarning);
 auto* advanced=new QToolButton;advanced->setObjectName("advancedSettings");advanced->setText(putgd::strings::settings::settings_window::advanced_connection_settings());advanced->setAccessibleName(putgd::strings::settings::settings_window::advanced_connection_settings());Ui::disclosure(advanced);advanced->setProperty("uiFlush",true);pageLayout->addWidget(advanced);auto* connectionSummary=new QLabel;connectionSummary->setObjectName("connectionSummary");connectionSummary->setWordWrap(true);Ui::role(connectionSummary,"muted");pageLayout->addWidget(connectionSummary);auto* advancedRow=PreferenceRows::disclosure(destinationDetails,putgd::strings::settings::settings_window::advanced_connection_settings(),connectionSummary,advanced);advancedRow->setObjectName("advancedConnectionRow");auto* advancedCaption=static_cast<QLabel*>(advancedRow->property("preferenceLabel").value<QObject*>());auto* connectionPanel=new QWidget;auto* connectionBox=new QVBoxLayout(connectionPanel);connectionBox->setContentsMargins(0,0,0,0);auto* connection=new QFormLayout;Ui::styleForm(connection);connectionBox->addLayout(connection);pageLayout->addWidget(connectionPanel);connectionPanel_=connectionPanel;
 endpointHint_=new EndpointLabel;endpointHint_->setObjectName("s3EndpointValue");endpointHint_->setWordWrap(true);endpointHint_->setTextInteractionFlags(Qt::TextSelectableByMouse);Ui::role(endpointHint_,"technical");auto* endpointCaption=new QLabel(putgd::strings::settings::settings_window::endpoint_field());connection->addRow(endpointCaption,endpointHint_);Ui::alignFormValue(endpointCaption,endpointHint_);
 auto* customEndpoint=new QCheckBox(putgd::strings::settings::settings_window::use_a_custom_endpoint());customEndpoint->setObjectName("customEndpoint");auto* customEndpointRow=Ui::settingRow(putgd::strings::settings::settings_window::use_a_custom_endpoint(),settingHelp({},"customEndpoint"),customEndpoint,this);connection->addRow(QString(),customEndpointRow);setting(connection,putgd::strings::settings::settings_window::endpoint_field(),s3_["endpoint"],"/profiles/{profile}/settings/endpoint");// Picking a service switches to it (#1699): Amazon S3 sets an AWS region and its standard endpoint and
 // keeps the other service's region and endpoint, which come back when Other S3-compatible is picked.
 connect(s3Service,&QComboBox::activated,this,[=,this](int index){
  auto* region=s3_["region"];auto* endpoint=s3_["endpoint"];
  const bool aws=s3AmazonEndpoint(endpoint->text());if((index==0)==aws)return;
  const auto set=[](QLineEdit* field,const QString& value){const QSignalBlocker block(field);field->setText(value);};
  if(index==0){
   s3OtherService_={region->text(),endpoint->text()};
   const auto awsRegion=s3Regions().contains(region->text())?region->text():QStringLiteral("us-east-1");
   set(region,awsRegion);region->setProperty("previousRegion",awsRegion);set(endpoint,"https://s3."+awsRegion+".amazonaws.com");customEndpoint->setChecked(false);queueEdit(region);
  }else{
   advanced->setChecked(true);customEndpoint->setChecked(true);endpoint->setPlaceholderText("https://your-storage-endpoint");
   if(!s3OtherService_.second.isEmpty()){set(region,s3OtherService_.first);region->setProperty("previousRegion",s3OtherService_.first);set(endpoint,s3OtherService_.second);queueEdit(region);}
   else{set(endpoint,QString());endpoint->setFocus();}
  }
  updateProviderVisibility_();
 });

 QHash<QString,QWidget*> connectionRows;QList<std::function<void()>> connectionDefaults;addressing_=choices(this,"s3Addressing",{"path","virtual","auto"});for(int i=0;i<addressing_->count();++i)addressing_->setItemData(i,addressing_->itemText(i));addressing_->setItemText(0,putgd::strings::settings::settings_window::bucket_in_url_path());addressing_->setItemText(1,putgd::strings::settings::settings_window::bucket_in_hostname());addressing_->setItemText(2,putgd::strings::settings::settings_window::automatic());
 for(const auto& key:QStringList{"storageClass","connectTimeoutMs","requestTimeoutMs","lowSpeedBytesPerSecond","lowSpeedTimeSeconds"}){auto* field=s3_[key];QWidget* control=field;const auto suffix=key.endsWith("Ms")||key=="lowSpeedTimeSeconds"?putgd::strings::settings::settings_window::seconds():key=="lowSpeedBytesPerSecond"?putgd::strings::settings::settings_window::kb_s():QString{};if(!suffix.isEmpty()){auto* spin=new ConnectionSpin(connectionUnit(key),this);spin->setSuffix(" "+suffix);spin->setObjectName(field->objectName()+"Control");spin->editor()->setObjectName(field->objectName());delete field;field=s3_[key]=spin->editor();bind(field,"/profiles/{profile}/settings/"+key);control=spin;}
  auto* row=setting(connection,s3Labels[key],control,"/profiles/{profile}/settings/"+key);if(control!=field){errors_[field]=errors_[control];errors_[field]->setObjectName(field->objectName()+"Error");field->setAccessibleName(control->accessibleName());field->setAccessibleDescription(control->accessibleDescription());field->setToolTip(control->toolTip());field->setProperty("settingDescription",control->property("settingDescription"));}connectionRows.insert(key,row);const QJsonValue value=s3Profile("default")["settings"].toObject()[key];const auto text=value.isDouble()?ByteSize::exact(value.toInteger(),connectionUnit(key)):value.toString();auto* reset=new QPushButton(putgd::strings::settings::settings_window::reset());reset->setObjectName(field->objectName()+"Reset");reset->hide();reset->setAccessibleName(putgd::strings::settings::settings_window::reset_named(s3Labels[key]));reset->setToolTip(key=="lowSpeedBytesPerSecond"?putgd::strings::settings::settings_window::default_value(putgd::strings::settings::settings_window::any_progress()):suffix.isEmpty()?putgd::strings::settings::settings_window::default_value(text):putgd::strings::settings::settings_window::default_value_unit(text,suffix));auto* line=qobject_cast<QHBoxLayout*>(row->layout()->itemAt(0)->layout());if(control==field){field->setMinimumWidth(0);field->setMaximumWidth(Ui::scaled(320));}for(int i=0;i<line->count();++i)line->setStretch(i,0);line->setStretch(0,control==field?1:0);line->addStretch(control==field?0:1);line->addWidget(reset);auto update=[=]{const bool changed=(control==field?QJsonValue(inputText(field)):connectionValue(key,inputText(field)))!=value;reset->setVisible(changed);if(row->property("changed").toBool()!=changed){row->setProperty("changed",changed);row->style()->unpolish(row);row->style()->polish(row);}};connectionDefaults.append(update);connect(field,&QLineEdit::textChanged,this,update);connect(reset,&QPushButton::clicked,this,[=,this]{setInputText(field,text);queueEdit(field);});}

 auto* addressRow=setting(connection,putgd::strings::settings::settings_window::addressing(),addressing_,"/profiles/{profile}/settings/addressing");auto* resetAddress=new QPushButton(putgd::strings::settings::settings_window::reset());resetAddress->setAccessibleName(putgd::strings::settings::settings_window::reset_addressing_to_automatic());resetAddress->setToolTip(putgd::strings::settings::settings_window::automatic_default());resetAddress->hide();auto* addressLine=qobject_cast<QHBoxLayout*>(addressRow->layout()->itemAt(0)->layout());for(int i=0;i<addressLine->count();++i)addressLine->setStretch(i,0);addressLine->addStretch(1);addressLine->addWidget(resetAddress);connect(addressing_,&QComboBox::currentIndexChanged,this,[=,this]{const bool changed=addressing_->currentData()!="auto";resetAddress->setVisible(changed);addressRow->setProperty("changed",changed);addressRow->style()->unpolish(addressRow);addressRow->style()->polish(addressRow);});connect(resetAddress,&QPushButton::clicked,this,[this]{addressing_->setCurrentIndex(addressing_->findData("auto"));});
 gcsStorageClass_=choices(this,"gcsStorageClass",{});gcsStorageClass_->addItem(putgd::strings::settings::settings_window::bucket_default_choice(),"DEFAULT");gcsStorageClass_->addItem(putgd::strings::settings::settings_window::standard_choice(),"STANDARD");gcsStorageClass_->addItem(putgd::strings::settings::settings_window::nearline(),"NEARLINE");gcsStorageClass_->addItem(putgd::strings::settings::settings_window::coldline(),"COLDLINE");gcsStorageClass_->addItem(putgd::strings::settings::settings_window::archive(),"ARCHIVE");
 auto* gcsStorageClassRow=setting(connection,putgd::strings::settings::settings_window::storage(),gcsStorageClass_,"/profiles/{profile}/settings/storageClass",putgd::strings::settings::settings_window::bucket_uses_the_buckets_storage());
 connect(gcsStorageClass_,&QComboBox::activated,this,[this]{queueEdit(gcsStorageClass_);if(updateProviderVisibility_)updateProviderVisibility_();});
 reference_=input(this,"credentialReference");setting(connection,putgd::strings::settings::settings_window::secret_store_reference(),reference_,"/profiles/{profile}/credentials/reference");
 auto* credentialForm=PreferenceRows::card(pageLayout,putgd::strings::settings::settings_window::credentials_card(),putgd::strings::settings::settings_window::credentials_card_hint());credentialForm->setProperty("separateFieldHints",false);credentialForm->setVerticalSpacing(space(Space::xs));auto* credentialsEditor=credentialForm->parentWidget();credentialsEditor->setObjectName("credentialsEditor");
 // #1892: an SFTP destination calls this card Sign-in; these are its heading and its line.
 QLabel* credentialHeading=nullptr;QLabel* credentialCaption=nullptr;// The card's own heading and caption, found by their role (card() marks them), never by their words.
 for(auto* label:PreferenceRows::sectionFor(credentialForm)->findChildren<QLabel*>(QString(),Qt::FindDirectChildrenOnly)){if(label->property("preferenceHeading").toBool())credentialHeading=label;else if(label->property("preferenceCaption").toBool())credentialCaption=label;}
 // One status row says which key is stored and where; the fields below only take a replacement.
 credentialHint_=new QLabel;credentialHint_->setObjectName("storedCredentialHint");credentialHint_->setWordWrap(true);auto* currentKeyRow=new FormRow;auto* currentKeyBox=new QVBoxLayout(currentKeyRow);currentKeyBox->setContentsMargins(0,0,0,0);auto* currentKeyLine=new QHBoxLayout;currentKeyLine->setSpacing(space(Space::l));auto* currentKeyCaption=Ui::label(putgd::strings::settings::settings_window::current_key(),"body");currentKeyCaption->setBuddy(credentialHint_);currentKeyLine->addWidget(currentKeyCaption,0,Qt::AlignBaseline);currentKeyLine->addWidget(credentialHint_,1,Qt::AlignBaseline);credentialHint_->setAlignment(Qt::AlignRight|Qt::AlignVCenter);Ui::role(credentialHint_,"bodySecondary");currentKeyBox->addLayout(currentKeyLine);credentialHint_->setProperty("preferenceRowContainer",QVariant::fromValue(static_cast<QObject*>(currentKeyRow)));credentialForm->addRow(currentKeyRow);credentialForm_=credentialForm;credentialForm->setRowVisible(PreferenceRows::rowFor(credentialHint_),false);
 access_=input(this,"credentialAccessKey");secret_=input(this,"credentialSecretKey");token_=input(this,"credentialSessionToken");secret_->setEchoMode(QLineEdit::Password);token_->setEchoMode(QLineEdit::Password);auto* accessRow=setting(credentialForm,putgd::strings::settings::settings_window::access_key_id(),access_,{});auto* secretRow=setting(credentialForm,putgd::strings::settings::settings_window::secret_access_key(),secret_,{});showSecret_=new QPushButton(putgd::strings::settings::settings_window::show(),this);showSecret_->setObjectName("showCredentialSecret");showSecret_->setCheckable(true);showSecret_->hide();auto* reveal=secret_->addAction(Ui::icon("eye"),QLineEdit::TrailingPosition);reveal->setObjectName("showCredentialSecretAction");reveal->setText(putgd::strings::settings::settings_window::show_secret_access_key());reveal->setToolTip(reveal->text());reveal->setCheckable(true);connect(reveal,&QAction::toggled,showSecret_,&QPushButton::setChecked);connect(showSecret_,&QPushButton::toggled,reveal,&QAction::setChecked);connect(showSecret_,&QPushButton::toggled,this,&SettingsWindow::toggleCredentialSecret);connect(showSecret_,&QPushButton::toggled,reveal,[this,reveal](bool){reveal->setText(revealName(secret_,showSecret_->isChecked()));reveal->setToolTip(reveal->text());});token_->setPlaceholderText(putgd::strings::settings::settings_window::paste_a_session_token_optional());auto* tokenRow=setting(credentialForm,putgd::strings::settings::settings_window::session_token(),token_,{});credentialMode_=choices(this,"credentialMode",{"keychain","session"});for(int i=0;i<credentialMode_->count();++i)credentialMode_->setItemData(i,credentialMode_->itemText(i));credentialMode_->setItemText(0,putgd::strings::settings::settings_window::system_keychain());credentialMode_->setItemText(1,putgd::strings::settings::settings_window::session_only());auto* storageRow=setting(credentialForm,putgd::strings::settings::settings_window::credential_storage(),credentialMode_,"/profiles/{profile}/credentials");credentialStorageNotice_=new QLabel(putgd::strings::settings::settings_window::existing_credentials_arent_copied_to());credentialStorageNotice_->setObjectName("credentialStorageNotice");credentialStorageNotice_->setWordWrap(true);Ui::role(credentialStorageNotice_,"muted");storageRow->layout()->addWidget(credentialStorageNotice_);credentialStorageNotice_->hide();connect(credentialMode_,&QComboBox::currentIndexChanged,this,[this]{if(loading_)return;credentialStorageNotice_->show();if(credentialMode_->currentData()=="keychain"&&reference_->text().isEmpty())reference_->setText("putgd/"+profileId_->text());});
 // Content-sized and in the field column, 8 px apart side by side or stacked.
 auto* credentialActionRow=new QWidget;credentialActionRow->setObjectName("credentialActions");auto* credentialActions=new QHBoxLayout(credentialActionRow);credentialActions->setContentsMargins(0,0,0,0);credentialActions->setSpacing(space(Space::s));auto* credentials=credentialStoreButton_=new QPushButton;credentials->setObjectName("storeCredentials");Ui::role(credentials,"primary");auto* credentialLifetime=PreferenceRows::caption({});auto credentialLabel=[this,credentials,credentialLifetime]{credentialLifetime->setText(credentialMode_->currentData()=="session"?putgd::strings::settings::settings_window::will_be_kept_until_put():putgd::strings::settings::settings_window::will_be_saved_in_the());credentials->setText(credentialMode_->currentData()=="session"?putgd::strings::settings::settings_window::use_session():putgd::strings::settings::settings_window::save_to_keychain());const auto help=credentialMode_->currentData()=="session"?putgd::strings::settings::settings_window::select_to_use_session(credentials->text()):putgd::strings::settings::settings_window::select_to_save_keychain(credentials->text());for(auto* field:QList<QWidget*>{credentialMode_,access_,secret_,token_}){field->setToolTip(help);field->setAccessibleDescription(help);field->setProperty("settingDescription",help);}};connect(credentialMode_,&QComboBox::currentIndexChanged,credentials,credentialLabel);credentialLabel();auto* unlock=new QPushButton(putgd::strings::settings::settings_window::unlock_saved_credentials());unlock->setObjectName("unlockCredentials");unlock->hide();for(auto* button:{credentials,unlock}){button->setMinimumHeight(Ui::scaled(Ui::Metric::control));button->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);credentialActions->addWidget(button,0,Qt::AlignRight);}auto* applyCredentials=PreferenceRows::action(credentialForm,{}, {},credentialActionRow);auto* applyCaptions=qobject_cast<QBoxLayout*>(applyCredentials->layout()->itemAt(0)->layout()->itemAt(0)->layout());auto* applyHeading=applyCaptions->itemAt(0)->widget();applyHeading->hide();applyCaptions->addWidget(credentialLifetime);auto* applyLine=qobject_cast<QBoxLayout*>(applyCredentials->layout()->itemAt(0)->layout());Ui::responsiveColumns(applyLine,destinationScroll->viewport(),640);Ui::responsiveColumns(credentialActions,destinationScroll->viewport(),600);credentialStoreReason_=new QLabel;credentialStoreReason_->setObjectName("credentialStoreReason");credentialStoreReason_->setWordWrap(true);Ui::role(credentialStoreReason_,"muted");applyCaptions->addWidget(credentialStoreReason_);
 // #1361: the custom uploader's Request and Response cards sit above Credentials,
 // where its secret values are stored. Its rows use this window's row style.
 uploader_=new CustomUploaderPanel(this);
 uploader_->build([&](QFormLayout* form,const QString& label,QWidget* control,const QString& hint){return setting(form,label,control,{},hint);});
 pageLayout->insertWidget(pageLayout->indexOf(PreferenceRows::sectionFor(credentialForm)),uploader_);
 connect(uploader_,&CustomUploaderPanel::edited,this,[this]{if(loading_)return;dirty();queueEdit(uploader_,"/profiles/{profile}/settings");});
 connect(uploader_,&CustomUploaderPanel::secretsEdited,this,[this]{if(!loading_){updateStoreButtons();refreshDestinationList();emit viewStateChanged();}});
 // #1872: the Nextcloud and WebDAV cards sit above Credentials too, where a WebDAV password and a
 // Nextcloud app password (the fallback to signing in) are stored.
 dav_=new DavDestinationPanel(this);
 dav_->build([&](QFormLayout* form,const QString& label,QWidget* control,const QString& hint){return setting(form,label,control,{},hint);});
 pageLayout->insertWidget(pageLayout->indexOf(PreferenceRows::sectionFor(credentialForm)),dav_);
 // Each setting saves on its own, so a refused address never holds back the folder (#1872). An
 // address and the plain HTTP switch it may need go together.
 connect(dav_,&DavDestinationPanel::edited,this,[this](const QString& field){if(loading_)return;dirty();
  // An address and the plain HTTP switch are one field group (fieldGroups): one edit queues the group.
  queueEdit(dav_,"/profiles/{profile}/settings/"+field);
  if(updateProviderVisibility_)updateProviderVisibility_();});
 connect(dav_,&DavDestinationPanel::signInRequested,this,[this]{if(!admitSetup())return;dav_->setSignIn(DavDestinationPanel::SignIn::Starting);beginSetup("connectAccount");});
 connect(dav_,&DavDestinationPanel::cancelSignInRequested,this,&SettingsWindow::cancelDavSignIn);
 connect(dav_,&DavDestinationPanel::browserRequested,this,&SettingsWindow::openDavBrowser);
 connect(dav_,&DavDestinationPanel::signOutRequested,this,[this]{if(admitSetup())beginSetup("signOut");});
 connect(dav_,&DavDestinationPanel::createFolderRequested,this,[this]{if(admitSetup())beginSetup("createFolder",{{"name","folder"}});});
 connect(dav_,&DavDestinationPanel::appPasswordToggled,this,[this]{if(updateProviderVisibility_)updateProviderVisibility_();});
 // #1871: the SFTP form's cards sit above Credentials, whose Save button stores its password and passphrase.
 // #1892: its SSH key, Password and Key passphrase rows open that card, which an SFTP destination
 // calls Sign-in: one section for how ssh signs in and where the secrets are kept.
 sftpPanel_=new SftpPanel(this);
 int sftpSignInAt=0;
 sftpPanel_->build([&](QFormLayout* form,const QString& label,QWidget* control,const QString& hint){return setting(form,label,control,{},hint);},
  [&](QFormLayout*,const QString& label,QWidget* control,const QString& hint){
   auto* made=setting(credentialForm,label,control,{},hint);int at=-1;QFormLayout::ItemRole role;credentialForm->getWidgetPosition(made,&at,&role);
   if(at>=0){auto taken=credentialForm->takeRow(at);QWidget* caption=taken.labelItem?taken.labelItem->widget():nullptr;delete taken.labelItem;delete taken.fieldItem;credentialForm->insertRow(sftpSignInAt++,caption,made);}
   return made;});
 pageLayout->insertWidget(pageLayout->indexOf(PreferenceRows::sectionFor(credentialForm)),sftpPanel_);
 connect(sftpPanel_,&SftpPanel::edited,this,[this]{if(loading_)return;dirty();queueEdit(sftpPanel_,"/profiles/{profile}/settings");if(updateProviderVisibility_)updateProviderVisibility_();});
 // #2145: the Encrypted links card comes and goes with the Link address as it is typed, before the edit is sent.
 if(auto* link=sftpPanel_->findChild<QLineEdit*>("sftpPublicUrlBase"))connect(link,&QLineEdit::textChanged,this,[this]{if(!loading_&&providerType_->currentData()==SftpPanel::provider())loadEncryptPanel(true);});
 connect(sftpPanel_,&SftpPanel::secretsEdited,this,[this]{if(!loading_){updateStoreButtons();emit viewStateChanged();}});
 connect(sftpPanel_,&SftpPanel::addressChanged,this,[this]{sftpInspected_.clear();QTimer::singleShot(900,this,[this]{inspectSftp();});});
 connect(sftpPanel_,&SftpPanel::trustRequested,this,[this](const QString& fingerprint){if(admitSetup())beginSetup("trustHostKey",{{"fingerprint",fingerprint}});});
 // A Clear keeps what is typed in the other field: only the Store button empties both.
 connect(sftpPanel_,&SftpPanel::clearRequested,this,[this](const QString& name){if(admitSetup()){sftpClearPending_=true;beginSetup("storeCredentials",{{"values",QJsonObject{{name,QString()}}}});}});
 connect(sftpPanel_,&SftpPanel::createFolderRequested,this,[this](const QString& folder,const QString& path){if(admitSetup())beginSetup("createFolder",{{"name",folder},{"path",path}});});
 // #2339: Google Cloud Storage Service Account JSON key controls sit inside Credentials.
 gcsPanel_=new GcsPanel(this);
 int gcsCredAt=0;
 gcsPanel_->build([&](QFormLayout*,const QString& label,QWidget* control,const QString& hint){
  auto* made=setting(credentialForm,label,control,{},hint);int at=-1;QFormLayout::ItemRole role;credentialForm->getWidgetPosition(made,&at,&role);
  if(at>=0){auto taken=credentialForm->takeRow(at);QWidget* caption=taken.labelItem?taken.labelItem->widget():nullptr;delete taken.labelItem;delete taken.fieldItem;credentialForm->insertRow(gcsCredAt++,caption,made);}
  return made;});
 connect(gcsPanel_,&GcsPanel::secretsEdited,this,[this]{if(!loading_){updateStoreButtons();refreshDestinationList();emit viewStateChanged();}});
 // #2346: Google Drive cards (Account, Where files go, Links) sit above Credentials, and its
 // optional BYO OAuth Desktop client JSON row sits inside Credentials.
 gdrivePanel_=new GDrivePanel(this);
 int gdriveCredAt=gcsCredAt;
 gdrivePanel_->build(
  [&](QFormLayout* form,const QString& label,QWidget* control,const QString& hint){return setting(form,label,control,{},hint);},
  [&](QFormLayout*,const QString& label,QWidget* control,const QString& hint){
   auto* made=setting(credentialForm,label,control,{},hint);int at=-1;QFormLayout::ItemRole role;credentialForm->getWidgetPosition(made,&at,&role);
   if(at>=0){auto taken=credentialForm->takeRow(at);QWidget* caption=taken.labelItem?taken.labelItem->widget():nullptr;delete taken.labelItem;delete taken.fieldItem;credentialForm->insertRow(gdriveCredAt++,caption,made);}
   return made;});
 pageLayout->insertWidget(pageLayout->indexOf(PreferenceRows::sectionFor(credentialForm)),gdrivePanel_);
 connect(gdrivePanel_,&GDrivePanel::edited,this,[this](const QString& field){
  if(loading_)return;
  dirty();
  queueEdit(gdrivePanel_,"/profiles/{profile}/settings");
  if(field=="shareByDefault"){updateCaptureInheritance();if(updateProviderVisibility_)updateProviderVisibility_();}
  refreshDestinationList();
 });
 connect(gdrivePanel_,&GDrivePanel::secretsEdited,this,[this]{if(!loading_){updateStoreButtons();refreshDestinationList();emit viewStateChanged();}});
 connect(gdrivePanel_,&GDrivePanel::signInRequested,this,[this]{if(admitSetup()){gdriveSignInSetup_.clear();gdriveAdoptedSetup_.clear();gdriveCancelPending_=false;gdrivePanel_->setSignIn(GDrivePanel::SignIn::Starting);beginSetup("connectAccount");}});
 connect(gdrivePanel_,&GDrivePanel::cancelSignInRequested,this,&SettingsWindow::cancelGDriveSignIn);
 connect(gdrivePanel_,&GDrivePanel::browserRequested,this,&SettingsWindow::openGDriveBrowser);
 connect(gdrivePanel_,&GDrivePanel::signOutRequested,this,[this]{if(admitSetup())beginSetup("signOut");});
 connect(gdrivePanel_,&GDrivePanel::refreshFoldersRequested,this,[this]{if(admitSetup())beginSetup("inspectAccount");});
 connect(gdrivePanel_,&GDrivePanel::createFolderRequested,this,[this]{bool ok=false;const auto name=Ui::askText(this,putgd::strings::settings::settings_window::new_gdrive_folder_title(),putgd::strings::settings::settings_window::folder_name(),"put.gd",putgd::strings::settings::settings_window::create_folder(),&ok);if(ok&&!name.trimmed().isEmpty()&&admitSetup())beginSetup("createFolder",{{"name",name.trimmed()}});});
 connect(gdrivePanel_,&GDrivePanel::clearClientRequested,this,[this]{if(admitSetup())beginSetup("storeCredentials",{{"values",QJsonObject{{gdrive::oauthClientKey(),QString()}}}});});
 connect(gdrivePanel_,&GDrivePanel::customClientToggled,this,[this]{if(updateProviderVisibility_)updateProviderVisibility_();});
 // #2359: Dropbox cards (Account, Where files go, Links) sit above Credentials, and its
 // optional BYO App key row sits inside Credentials.
 dropboxPanel_=new DropboxPanel(this);
 int dropboxCredAt=gdriveCredAt;
 dropboxPanel_->build(
  [&](QFormLayout* form,const QString& label,QWidget* control,const QString& hint){return setting(form,label,control,{},hint);},
  [&](QFormLayout*,const QString& label,QWidget* control,const QString& hint){
   auto* made=setting(credentialForm,label,control,{},hint);int at=-1;QFormLayout::ItemRole role;credentialForm->getWidgetPosition(made,&at,&role);
   if(at>=0){auto taken=credentialForm->takeRow(at);QWidget* caption=taken.labelItem?taken.labelItem->widget():nullptr;delete taken.labelItem;delete taken.fieldItem;credentialForm->insertRow(dropboxCredAt++,caption,made);}
   return made;});
 pageLayout->insertWidget(pageLayout->indexOf(PreferenceRows::sectionFor(credentialForm)),dropboxPanel_);
 connect(dropboxPanel_,&DropboxPanel::edited,this,[this](const QString& field){
  if(loading_)return;
  dirty();
  queueEdit(dropboxPanel_,"/profiles/{profile}/settings");
  if(field=="shareByDefault"){updateCaptureInheritance();if(updateProviderVisibility_)updateProviderVisibility_();}
  refreshDestinationList();
 });
 connect(dropboxPanel_,&DropboxPanel::secretsEdited,this,[this]{if(!loading_){updateStoreButtons();refreshDestinationList();emit viewStateChanged();}});
 connect(dropboxPanel_,&DropboxPanel::signInRequested,this,[this]{if(admitSetup()){dropboxSignInSetup_.clear();dropboxAdoptedSetup_.clear();dropboxCancelPending_=false;dropboxPanel_->setSignIn(DropboxPanel::SignIn::Starting);beginSetup("connectAccount");}});
 connect(dropboxPanel_,&DropboxPanel::cancelSignInRequested,this,&SettingsWindow::cancelDropboxSignIn);
 connect(dropboxPanel_,&DropboxPanel::browserRequested,this,&SettingsWindow::openDropboxBrowser);
 connect(dropboxPanel_,&DropboxPanel::signOutRequested,this,[this]{if(admitSetup())beginSetup("signOut");});
 connect(dropboxPanel_,&DropboxPanel::refreshFoldersRequested,this,[this]{if(admitSetup())beginSetup("inspectAccount");});
 connect(dropboxPanel_,&DropboxPanel::createFolderRequested,this,[this]{bool ok=false;const auto name=Ui::askText(this,putgd::strings::settings::settings_window::new_dropbox_folder_title(),putgd::strings::settings::settings_window::folder_name(),putgd::strings::settings::settings_window::screenshots(),putgd::strings::settings::settings_window::create_folder(),&ok);if(ok&&!name.trimmed().isEmpty()&&admitSetup())beginSetup("createFolder",{{"name",name.trimmed()}});});
 connect(dropboxPanel_,&DropboxPanel::clearClientRequested,this,[this]{if(admitSetup())beginSetup("storeCredentials",{{"values",QJsonObject{{dropbox::appKeyKey(),QString()}}}});});
 connect(dropboxPanel_,&DropboxPanel::customClientToggled,this,[this]{if(updateProviderVisibility_)updateProviderVisibility_();});
 // Uguu: the disclosure and its Server card sit above Credentials, which it never shows (it
 // takes no credentials); the connection test sits in the Server card.
 uguuPanel_=new UguuPanel(this);
 uguuPanel_->build([&](QFormLayout* form,const QString& label,QWidget* control,const QString& hint){return setting(form,label,control,{},hint);});
 pageLayout->insertWidget(pageLayout->indexOf(PreferenceRows::sectionFor(credentialForm)),uguuPanel_);
 connect(uguuPanel_,&UguuPanel::edited,this,[this]{
  if(loading_)return;
  dirty();
  queueEdit(uguuPanel_,"/profiles/{profile}/settings");
  if(updateProviderVisibility_)updateProviderVisibility_();
  refreshDestinationList();
 });
 // Catbox and Litterbox: the host's disclosure and its Uploads or Expiry card sit above
 // Credentials, where only a Catbox destination with a userhash keeps that one value.
 catboxPanel_=new CatboxPanel(this);
 // On the page before its cards are made, so their wrapped text is sized for the page's width.
 pageLayout->insertWidget(pageLayout->indexOf(PreferenceRows::sectionFor(credentialForm)),catboxPanel_);
 int catboxCredAt=dropboxCredAt;
 catboxPanel_->build(
  [&](QFormLayout* form,const QString& label,QWidget* control,const QString& hint){return setting(form,label,control,{},hint);},
  [&](QFormLayout*,const QString& label,QWidget* control,const QString& hint){
   auto* made=setting(credentialForm,label,control,{},hint);int at=-1;QFormLayout::ItemRole role;credentialForm->getWidgetPosition(made,&at,&role);
   if(at>=0){auto taken=credentialForm->takeRow(at);QWidget* caption=taken.labelItem?taken.labelItem->widget():nullptr;delete taken.labelItem;delete taken.fieldItem;credentialForm->insertRow(catboxCredAt++,caption,made);}
   return made;});
 connect(catboxPanel_,&CatboxPanel::edited,this,[this]{
  if(loading_)return;
  dirty();
  queueEdit(catboxPanel_,"/profiles/{profile}/settings");
  if(updateProviderVisibility_)updateProviderVisibility_();
  refreshDestinationList();
 });
 connect(catboxPanel_,&CatboxPanel::secretsEdited,this,[this]{if(!loading_){updateStoreButtons();refreshDestinationList();emit viewStateChanged();}});
 connect(catboxPanel_,&CatboxPanel::clearUserhashRequested,this,[this]{if(admitSetup())beginSetup("storeCredentials",{{"values",QJsonObject{{catbox::userhashKey(),QString()}}}});});
 // Imgur: what it takes, its Account and Upload with cards, then the Upload page card, where its
 // test sits. It takes no credentials: Sign in signs a browser profile in, never settings.
 imgurPanel_=new ImgurPanel(this);
 pageLayout->insertWidget(pageLayout->indexOf(PreferenceRows::sectionFor(credentialForm)),imgurPanel_);
 imgurPanel_->build([&](QFormLayout* form,const QString& label,QWidget* control,const QString& hint){return setting(form,label,control,{},hint);});
 connect(imgurPanel_,&ImgurPanel::edited,this,[this]{
  if(loading_)return;
  dirty();
  queueEdit(imgurPanel_,"/profiles/{profile}/settings");
  if(updateProviderVisibility_)updateProviderVisibility_();
  refreshDestinationList();
 });
 connect(imgurPanel_,&ImgurPanel::signInRequested,this,[this]{if(admitSetup()){imgurPanel_->setBusy(ImgurPanel::Busy::SigningIn);beginSetup("connectAccount");}});
 connect(imgurPanel_,&ImgurPanel::signOutRequested,this,[this]{if(admitSetup()){imgurPanel_->setBusy(ImgurPanel::Busy::SigningOut);beginSetup("signOut");}});
 connect(imgurPanel_,&ImgurPanel::checkRequested,this,[this]{if(admitSetup()){imgurPanel_->setBusy(ImgurPanel::Busy::Checking);imgurPanel_->setCheckResult({});beginSetup("inspectAccount");}});
 // "Other uploads go to": one card, moved to whichever destination page takes only some types.
 otherUploads_=new OtherUploadsCard(this);
 pageLayout->insertWidget(pageLayout->indexOf(PreferenceRows::sectionFor(credentialForm)),otherUploads_);
 otherUploads_->build([&](QFormLayout* form,const QString& label,QWidget* control,const QString& hint){return setting(form,label,control,{},hint);});
 connect(otherUploads_,&OtherUploadsCard::chosen,this,[this](const QString& id){
  if(loading_||profileIndex_<0)return;
  auto profiles=draft_["profiles"].toArray();if(profileIndex_>=profiles.size())return;
  auto profile=profiles[profileIndex_].toObject();if(id.isEmpty())profile.remove("otherUploads");else profile["otherUploads"]=id;profiles[profileIndex_]=profile;draft_["profiles"]=profiles;
  dirty();
  queueEdit(otherUploads_,"/profiles/{profile}/otherUploads");
  updateCaptureInheritance();
  emit viewStateChanged();
 });
 // Add destination…: the add menu opens as Add destination's does; a destination added from
 // it is linked once the file holds it (finishOtherUploadsLink), never before and never silently.
 connect(otherUploads_,&OtherUploadsCard::addRequested,this,[this]{if(!addDestination_||profileIndex_<0)return;otherUploadsAddFor_=profileId_->text();addDestination_->showMenu();otherUploadsAddFor_.clear();});
 connect(&settings_,&UiSession::accepted,this,[this]{finishOtherUploadsLink();});
 // An import names a destination still called by the name Add destination offers a Custom uploader, read from its
 // saved profile (#2483), so it holds after switching destinations, after reopening Settings and for older files.
 connect(uploader_,&CustomUploaderPanel::imported,this,[this](const QString& name){if(name.isEmpty())return;flushTyping();storeProfile();const auto profiles=draft_["profiles"].toArray();if(profileIndex_<0||profileIndex_>=profiles.size())return;const auto offered=putgd::strings::settings::settings_window::custom_uploader_default();if(offered==profiles[profileIndex_].toObject().value("label").toString()){profileLabel_->setText(name.left(128));queueEdit(profileLabel_);}});
 protonPanel_=new QWidget;protonPanel_->setObjectName("protonDestinationEditor");auto* protonLayout=new QVBoxLayout(protonPanel_);protonLayout->setContentsMargins(0,0,0,0);protonLayout->setSpacing(space(Space::xxl));pageLayout->addWidget(protonPanel_);// #2149: the loading strip opens above Account and owns the gap under it, so nothing jumps.
 auto* protonTop=new QVBoxLayout;protonTop->setContentsMargins(0,0,0,0);protonTop->setSpacing(0);protonLayout->addLayout(protonTop);protonLoading_=new Ui::ActivityStrip;protonLoading_->setObjectName("protonLoading");protonTop->addWidget(protonLoading_);auto* protonForm=PreferenceRows::card(protonTop,putgd::strings::settings::settings_window::account());auto* folderPrerequisite=new QLabel(putgd::strings::settings::settings_window::proton_folder_prerequisite());folderPrerequisite->setObjectName("protonFolderPrerequisite");folderPrerequisite->setWordWrap(true);Ui::role(folderPrerequisite,"muted");protonLayout->addWidget(folderPrerequisite);auto* folderForm=PreferenceRows::card(protonLayout,putgd::strings::settings::settings_window::where_files_go());folderForm->parentWidget()->setObjectName("protonFolderSection");auto* publicationForm=PreferenceRows::card(protonLayout,putgd::strings::settings::settings_window::links());auto* protonAdvancedPanel=new QWidget;auto* protonAdvancedBox=new QVBoxLayout(protonAdvancedPanel);protonAdvancedBox->setContentsMargins(0,0,0,0);auto* protonAdvancedForm=new QFormLayout;Ui::styleForm(protonAdvancedForm);protonAdvancedBox->addLayout(protonAdvancedForm);protonLayout->addWidget(protonAdvancedPanel);protonAdvancedForm->parentWidget()->setObjectName("protonAdvancedSettings");// The account and its Reconnect action share the field column.
 auto* accountField=new QWidget;auto* accountLayout=new QVBoxLayout(accountField);accountLayout->setContentsMargins(0,0,0,0);accountLayout->setSpacing(space(Space::s));
 protonAccount_=new QLabel(putgd::strings::settings::settings_window::proton_signed_out());protonAccount_->setObjectName("protonAccountStatus");protonAccount_->setWordWrap(true);protonAccount_->setProperty("uiStatus",true);Ui::role(protonAccount_,"secondary");accountLayout->addWidget(protonAccount_);protonBrowserRetry_=new QPushButton(putgd::strings::settings::settings_window::opening_browser_again());protonBrowserRetry_->setObjectName("retryProtonBrowser");accountLayout->addWidget(protonBrowserRetry_,0,Qt::AlignLeft);protonBrowserRetry_->hide();connect(protonBrowserRetry_,&QPushButton::clicked,this,&SettingsWindow::retryProtonBrowser);auto* connectProton=new QPushButton(putgd::strings::settings::settings_window::connect_account());connectProton->setObjectName("connectProtonAccount");connectProton->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);auto* accountRow=new FormRow;auto* accountRowBox=new QVBoxLayout(accountRow);accountRowBox->setContentsMargins(0,0,0,0);auto* accountLine=new QHBoxLayout;accountLine->setSpacing(space(Space::l));auto* accountText=new QVBoxLayout;accountText->setSpacing(space(Space::xs));accountText->addWidget(Ui::label(putgd::strings::settings::settings_window::proton_account(),"body"));accountText->addWidget(accountField);accountLine->addLayout(accountText,1);auto* accountActions=new QWidget;accountActions->setObjectName("protonAccountActions");auto* accountButtons=new QVBoxLayout(accountActions);accountButtons->setContentsMargins(0,0,0,0);accountButtons->setSpacing(space(Space::s));accountButtons->addWidget(connectProton);accountButtons->addWidget(protonBrowserRetry_);accountLine->addWidget(accountActions,0,Qt::AlignRight|Qt::AlignVCenter);accountRowBox->addLayout(accountLine);protonForm->addRow(accountRow);new AccountActionSizer(accountRow,accountLine,accountText,accountActions);
 auto* inspectProton=new QPushButton(putgd::strings::settings::settings_window::refresh_folders());inspectProton->setObjectName("inspectProtonAccount");inspectProton->setAccessibleName(putgd::strings::settings::settings_window::refresh_folders());inspectProton->setText({});inspectProton->setIcon(Ui::icon("refresh"));inspectProton->setFixedSize(Ui::scaled(36),Ui::scaled(36));inspectProton->setProperty("uiIconBase",QSize(20,20));inspectProton->setIconSize(QSize(Ui::scaled(20),Ui::scaled(20)));inspectProton->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);inspectProton->setToolTip(putgd::strings::settings::settings_window::refresh_folders_tip());
 protonFolder_=choices(this,"protonFolder",{});auto* folderRow=setting(folderForm,putgd::strings::settings::settings_window::upload_folder(),protonFolder_,"/profiles/{profile}/settings",putgd::strings::settings::settings_window::choose_top_level_folder());folderRow->setProperty("preferenceStacked",true);auto* createProton=new QPushButton(putgd::strings::settings::settings_window::new_folder_button());createProton->setObjectName("createProtonFolder");createProton->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);
 // The folder fills the value column beside Refresh folders and New folder…, 8 px
 // apart; the two actions move under the folder when the page is narrow.
 {auto* line=qobject_cast<QHBoxLayout*>(folderRow->layout()->itemAt(0)->layout());auto* folderPicker=new QWidget;auto* pickerLayout=new QHBoxLayout(folderPicker);pickerLayout->setContentsMargins(0,0,0,0);pickerLayout->setSpacing(space(Space::s));while(auto* item=line->takeAt(0)){if(auto* widget=item->widget()){const auto alignment=item->alignment();delete item;pickerLayout->addWidget(widget,0,alignment);}else if(item->spacerItem())delete item;else pickerLayout->addItem(item);}pickerLayout->setStretchFactor(protonFolder_,1);line->addWidget(folderPicker,1);auto* folderActions=new QWidget;folderActions->setObjectName("protonFolderActions");auto* actionsLayout=new QHBoxLayout(folderActions);actionsLayout->setContentsMargins(0,0,0,0);actionsLayout->setSpacing(space(Space::s));actionsLayout->addStretch();actionsLayout->addWidget(inspectProton);actionsLayout->addWidget(createProton);line->addWidget(folderActions);new FieldActionsSizer(folderRow,line,folderPicker,folderActions);}protonShare_=new QCheckBox(putgd::strings::settings::settings_window::create_a_share_link());protonShare_->setObjectName("protonShareDefault");protonShare_->setParent(this);bind(protonShare_,"/profiles/{profile}/settings/shareByDefault");auto* privateMode=new PreferenceRadio(sharingLabel("private"));privateMode->setObjectName("protonKeepPrivate");auto* publicMode=new PreferenceRadio(sharingLabel("share"));publicMode->setObjectName("protonCreateShareLink");protonShare_->hide();auto* shareChoice=PreferenceRows::radio(publicMode,putgd::strings::settings::settings_window::anyone_with_the_link_can(),{});publicationForm->addRow(shareChoice);publicationForm->addRow(PreferenceRows::radio(privateMode,putgd::strings::settings::settings_window::proton_private_hint(),{}));
 // In separate rows neither choice knows the other, so a click on the selected one would clear it (#3140).
 auto* shareModes=new QButtonGroup(this);shareModes->addButton(publicMode);shareModes->addButton(privateMode);
 // protonShare_ starts off, so loading a private destination first changes nothing that would mark a choice.
 privateMode->setChecked(true);
 connect(publicMode,&QRadioButton::clicked,this,[this]{protonShare_->setChecked(true);});connect(privateMode,&QRadioButton::clicked,this,[this]{protonShare_->setChecked(false);});connect(protonShare_,&QCheckBox::toggled,this,[=,this](bool share){publicMode->setChecked(share);privateMode->setChecked(!share);if(!loading_)updateCaptureInheritance();});
 protonExpiration_=Ui::wheelSafe<QSpinBox>();protonExpiration_->setObjectName("protonExpiration");protonExpiration_->setRange(0,365);protonExpiration_->setSpecialValueText(putgd::strings::settings::settings_window::no_expiration());protonExpiration_->setSuffix(QLatin1Char(' ')+putgd::strings::settings::settings_window::days_suffix());setting(protonAdvancedForm,putgd::strings::settings::settings_window::link_expiration(),protonExpiration_,"/profiles/{profile}/settings/linkExpirationDays");protonTimeout_=new ConnectionSpin(1000);protonTimeout_->setObjectName("protonRequestTimeout");protonTimeout_->setDecimals(3);protonTimeout_->setRange(1,ProtonProvider::MaximumRequestTimeoutMs/1000);protonTimeout_->setSuffix(QLatin1Char(' ')+putgd::strings::settings::settings_window::seconds_suffix());setting(protonAdvancedForm,putgd::strings::settings::settings_window::request_deadline(),protonTimeout_,"/profiles/{profile}/settings/requestTimeoutMs");protonPassword_=input(this,"protonSharePassword");protonPassword_->setEchoMode(QLineEdit::Password);setting(protonAdvancedForm,putgd::strings::settings::settings_window::link_password(),protonPassword_,{});auto* storePassword=new QPushButton(putgd::strings::settings::settings_window::store_link_password());storePassword->setObjectName("storeProtonPassword");protonAdvancedForm->addRow(storePassword);passwordStoreReason_=new QLabel;passwordStoreReason_->setObjectName("passwordStoreReason");passwordStoreReason_->setWordWrap(true);Ui::role(passwordStoreReason_,"muted");protonAdvancedForm->addRow(passwordStoreReason_);auto* clearPassword=new QPushButton(putgd::strings::settings::settings_window::use_no_link_password());clearPassword->setObjectName("clearProtonPassword");protonAdvancedForm->addRow(clearPassword);
 connect(connectProton,&QPushButton::clicked,this,[this]{protonBrowserOpened_=false;pendingProtonUrl_.clear();pendingProtonSetup_.clear();protonBrowserOpening_=false;protonBrowserRetry_->hide();sizeProtonAccountButtons();beginSetup("connectAccount");});connect(inspectProton,&QPushButton::clicked,this,[this]{beginSetup("inspectAccount");});connect(createProton,&QPushButton::clicked,this,[this]{bool ok=false;const auto name=Ui::askText(this,putgd::strings::settings::settings_window::new_proton_folder_title(),putgd::strings::settings::settings_window::folder_name(),"put.gd",putgd::strings::settings::settings_window::create_folder(),&ok);if(ok&&!name.isEmpty())beginSetup("createFolder",{{"name",name}});});
 connect(storePassword,&QPushButton::clicked,this,[this]{if(!admitSetup())return;const auto reference="putgd/proton/link/"+QUuid::createUuid().toString(QUuid::Id128);auto value=protonPassword_->text();beginSetup("storeSharePassword",{{"password",value},{"reference",reference}});value.fill(QChar{});});connect(clearPassword,&QPushButton::clicked,this,[this]{auto profiles=draft_["profiles"].toArray();if(profileIndex_<0||profileIndex_>=profiles.size())return;auto p=profiles[profileIndex_].toObject();auto s=p["settings"].toObject();s["sharePasswordReference"]=QJsonValue::Null;p["settings"]=s;profiles[profileIndex_]=p;draft_["profiles"]=profiles;queueEdit(protonShare_,"/profiles/{profile}/settings");});
 auto formRow=[this](QWidget* field)->QWidget*{return errors_.contains(field)?errors_[field]->parentWidget():field;};
 const auto relabel=[](QFormLayout* form,QWidget* row,const QString& text){auto* holder=PreferenceRows::labelFor(form,row);if(auto* label=holder?holder->findChild<QLabel*>():nullptr)label->setText(text);};
 auto* publicLinks=PreferenceRows::card(pageLayout,strings::settings::shorteners::card());
 shortenerSection_=PreferenceRows::sectionFor(publicLinks);
 shortener_=choices(this,"destinationShortener",{});
 setting(publicLinks,strings::settings::shorteners::choice(),shortener_,{},strings::settings::shorteners::hint());
 connect(shortener_,&QComboBox::activated,this,[this]{
  if(loading_||profileIndex_<0)return;
  auto profiles=draft_["profiles"].toArray();if(profileIndex_>=profiles.size())return;
  auto profile=profiles[profileIndex_].toObject();
  const auto id=shortener_->currentData().toString();
  if(id.isEmpty())profile.remove("shortener");else profile["shortener"]=id;
  profiles[profileIndex_]=profile;draft_["profiles"]=profiles;
  dirty();queueEdit(shortener_,"/profiles/{profile}/shortener");emit viewStateChanged();
 });
 // #2079: Encrypted links, after Credentials: Test upload and link there decides whether it's offered.
 auto* encryptForm=PreferenceRows::card(pageLayout,putgd::strings::settings::settings_window::encrypted_links(),putgd::strings::settings::settings_window::encrypts_uploads_on_computer_only());
 encryptForm->parentWidget()->setObjectName("encryptedLinksSection");encryptSection_=PreferenceRows::sectionFor(encryptForm);
 encryptPanel_=new EncryptedLinksPanel(this);
 encryptPanel_->build(encryptForm,[&](QFormLayout* form,const QString& label,QWidget* control,const QString& hint){return setting(form,label,control,{},hint);});
 connect(encryptPanel_,&EncryptedLinksPanel::edited,this,[this]{if(loading_)return;dirty();queueEdit(encryptPanel_->control(),"/profiles/{profile}/encrypt");emit viewStateChanged();});
 // #2103: a save's answer, a conflict or a stop settles the ui.encryptedLinks calls waiting on it.
 connect(this,&SettingsWindow::viewStateChanged,this,[this]{if(!encryptWaits_.isEmpty())settleEncryptWaits();});
 connect(encryptPanel_,&EncryptedLinksPanel::storePassphrase,this,[this](const QString& text){if(admitSetup())beginSetup("storeEncryptPassphrase",{{"passphrase",text}});});
 connect(encryptPanel_,&EncryptedLinksPanel::unlockPassphrase,this,[this]{if(admitSetup())beginSetup("unlockEncryptPassphrase");});
 // #2118: the card's Test upload and link is the destination's own test, as its header button starts it.
 connect(encryptPanel_,&EncryptedLinksPanel::testRequested,this,[this]{if(auto* test=findControl<QPushButton*>("testDestination");test&&test->isEnabled())test->click();});
 connect(&settings_,&UiSession::destinationStatusChanged,this,[this]{loadEncryptPanel(true);});
 updateProviderVisibility_=[=,this]{for(const auto& update:connectionDefaults)update();const auto provider=providerType_->currentData().toString();for(auto* action:services->actions())action->setChecked(action->data()==provider);const bool s3=provider=="s3";const bool b2=provider=="backblaze-b2";const bool r2=provider==r2::providerId;const bool gcsDest=provider==gcs::providerId;const bool gdriveDest=provider==gdrive::providerId;const bool dropboxDest=provider==dropbox::providerId;const bool catboxDest=CatboxPanel::handles(provider);if(catboxDest)catboxPanel_->setProvider(provider);const bool catboxCredentials=catboxDest&&catboxPanel_->usesUserhash();const bool uguuDest=UguuPanel::handles(provider);const bool imgurDest=ImgurPanel::handles(provider);const bool storage=s3||b2||r2||gcsDest;const bool http=provider==CustomUploaderPanel::provider();const bool sftpDest=provider==SftpPanel::provider();const bool dav=dav::isDav(provider);const bool davCredentials=provider==dav::webdavId||(provider==dav::nextcloudId&&dav_->appPasswordShown());const bool gdriveClientRow=gdriveDest&&gdrivePanel_->needsCustomClientRow();const bool dropboxClientRow=dropboxDest&&dropboxPanel_->needsCustomClientRow();const bool authorized=(b2&&b2LinkMode_->currentData()=="authorized")||((s3||r2)&&b2LinkMode_->currentData()=="presigned")||(gcsDest&&b2LinkMode_->currentData()=="signed");const bool expanded=advanced->isChecked();updateR2Feedback();s3_["publicUrlBase"]->setPlaceholderText(r2?"https://pub-….r2.dev":"https://i.example.com");links->setRowVisible(r2LinkWarning,r2&&!authorized&&s3_["publicUrlBase"]->text().trimmed().isEmpty());advancedCaption->setText(storage?putgd::strings::settings::settings_window::advanced_connection_settings():putgd::strings::settings::settings_window::advanced_link_settings());advanced->setAccessibleName(advancedCaption->text());description->setProperty("compactText",s3?"Amazon S3":r2?"Cloudflare R2":b2?putgd::strings::settings::settings_window::backblaze_b2_native_api():gcsDest?"Google Cloud Storage":gdriveDest?"Google Drive":dropboxDest?"Dropbox":uguuDest?putgd::strings::settings::settings_window::uguu_your_own_server():provider==catbox::catboxId?putgd::strings::settings::settings_window::catbox_file_host():provider==catbox::litterboxId?putgd::strings::settings::settings_window::litterbox_temporary_file_host():imgurDest?putgd::strings::settings::settings_window::imgur_image_host():http?putgd::strings::settings::settings_window::custom_uploader_http():provider==dav::nextcloudId?"Nextcloud":provider==dav::webdavId?"WebDAV":sftpDest?putgd::strings::settings::settings_window::sftp_your_own_server():putgd::strings::settings::settings_window::proton_drive_third_party_integration());description->setProperty("fullText",s3?putgd::strings::settings::settings_window::amazon_s3_compatible_storage():r2?putgd::strings::settings::settings_window::cloudflare_r2_through_its_s3():b2?putgd::strings::settings::settings_window::backblaze_b2_through_its_native():gcsDest?putgd::strings::settings::settings_window::google_cloud_storage_through_its():gdriveDest?putgd::strings::settings::settings_window::gdrive_description():dropboxDest?putgd::strings::settings::settings_window::dropbox_description():uguuDest?putgd::strings::settings::settings_window::your_own_uguu_server_anyone():provider==catbox::catboxId?putgd::strings::settings::settings_window::links_on_catbox_moe_a():provider==catbox::litterboxId?putgd::strings::settings::settings_window::links_on_litterbox_catbox_moe():imgurDest?putgd::strings::settings::settings_window::image_links_on_imgur_com():http?putgd::strings::settings::settings_window::your_own_server_any_sharex():provider==dav::nextcloudId?putgd::strings::settings::settings_window::nextcloud_description():provider==dav::webdavId?putgd::strings::settings::settings_window::webdav_description():sftpDest?putgd::strings::settings::settings_window::your_own_server_over_sftp():putgd::strings::settings::settings_window::third_party_proton_drive_integration());description->setText(description->property("fullText").toString());
  // For S3 the location already identifies the service. Other providers can
  // have important disclosures, for example about third-party integrations.
  description->setVisible(!s3);
  for(auto* field:{s3_["bucket"],s3_["objectPrefix"]})destinationDetails->setRowVisible(formRow(field),storage);PreferenceRows::sectionFor(destinationDetails)->setVisible(storage);destinationDetails->setRowVisible(formRow(providerType_),false);destinationDetails->setRowVisible(s3ServiceRow,s3);destinationDetails->setRowVisible(r2AccountRow,r2);destinationDetails->setRowVisible(r2JurisdictionRow,r2);destinationDetails->setRowVisible(moveToR2Row,s3&&r2::fromS3Settings(editedProfile()["settings"].toObject()).has_value());destinationDetails->setRowVisible(formRow(regionChoices_),s3);connection->setRowVisible(PreferenceRows::rowFor(endpointHint_),(s3&&!customEndpoint->isChecked())||r2);connection->setRowVisible(customEndpointRow,s3);connection->setRowVisible(formRow(s3_["endpoint"]),s3&&customEndpoint->isChecked());PreferenceRows::sectionFor(links)->setVisible(storage);links->setRowVisible(aclRow,s3&&!authorized);aclHint->setVisible(s3&&!authorized);links->setRowVisible(b2ModeRow,storage);links->setRowVisible(b2DaysRow,authorized);if(b2DaysHint){const auto hint=gcsDest?putgd::strings::settings::settings_window::links_last_1_7_days():s3||r2?putgd::strings::settings::settings_window::presigned_expiry_details():putgd::strings::settings::settings_window::link_expiry_hint();b2DaysHint->setText(hint);b2LinkDays_->setAccessibleDescription(hint);b2LinkDays_->setToolTip(hint);b2LinkDays_->setProperty("settingDescription",hint);}links->setRowVisible(formRow(s3_["publicUrlBase"]),storage&&!authorized);auto* exampleHost=(s3||r2||gcsDest)&&authorized?b2DaysRow:linkDomainRow;if(exampleLine->parentWidget()!=exampleHost){exampleHost->layout()->addWidget(exampleLine);exampleLine->show();}connectionPanel_->setVisible(storage&&expanded);for(auto it=connectionRows.begin();it!=connectionRows.end();++it)connection->setRowVisible(it.value(),s3||(r2&&it.key()!="storageClass")||it.key()=="connectTimeoutMs"||it.key()=="requestTimeoutMs");connection->setRowVisible(gcsStorageClassRow,gcsDest);connection->setRowVisible(addressRow,s3);PreferenceRows::sectionFor(credentialForm)->setVisible(storage||http||dav||sftpDest||gdriveDest||dropboxDest||catboxCredentials);for(auto* row:sftpPanel_->signInRows())credentialForm->setRowVisible(row,sftpDest);for(auto* row:gcsPanel_->credentialRows())credentialForm->setRowVisible(row,gcsDest);for(auto* row:gdrivePanel_->credentialRows())credentialForm->setRowVisible(row,gdriveClientRow);for(auto* row:dropboxPanel_->credentialRows())credentialForm->setRowVisible(row,dropboxClientRow);for(auto* row:catboxPanel_->credentialRows())credentialForm->setRowVisible(row,catboxCredentials);if(credentialHeading)credentialHeading->setText(sftpDest?putgd::strings::settings::settings_window::sign_in():putgd::strings::settings::settings_window::credentials_card());if(credentialCaption)credentialCaption->setText(sftpDest?putgd::strings::settings::settings_window::all_optional_leave_them_empty():putgd::strings::settings::settings_window::credentials_card_hint());relabel(credentialForm,storageRow,sftpDest?putgd::strings::settings::settings_window::keep_secrets_in():putgd::strings::settings::settings_window::credential_storage());credentialMode_->setAccessibleName(sftpDest?putgd::strings::settings::settings_window::keep_secrets_in():putgd::strings::settings::settings_window::credential_storage());credentialForm->setRowVisible(tokenRow,s3);credentialForm->setRowVisible(accessRow,(s3||b2||r2)||davCredentials);credentialForm->setRowVisible(secretRow,(s3||b2||r2)||davCredentials);currentKeyCaption->setText(http||sftpDest?putgd::strings::settings::settings_window::stored_values():gcsDest?putgd::strings::settings::settings_window::service_account():gdriveDest||dropboxDest?putgd::strings::settings::settings_window::oauth_credentials():catboxDest?putgd::strings::settings::settings_window::userhash():dav?putgd::strings::settings::settings_window::stored_login():putgd::strings::settings::settings_window::current_key());uploader_->setVisible(http);sftpPanel_->setVisible(sftpDest);gdrivePanel_->setVisible(gdriveDest);dropboxPanel_->setVisible(dropboxDest);catboxPanel_->setVisible(catboxDest);uguuPanel_->setVisible(uguuDest);imgurPanel_->setVisible(imgurDest);
 // "Other uploads go to" sits under Imgur's Upload with card, or above Credentials for a custom uploader.
 if(otherUploads_->property("inImgur").toBool()!=imgurDest){if(imgurDest){pageLayout->removeWidget(otherUploads_);imgurPanel_->otherUploadsSlot()->addWidget(otherUploads_);}else{imgurPanel_->otherUploadsSlot()->removeWidget(otherUploads_);pageLayout->insertWidget(pageLayout->indexOf(PreferenceRows::sectionFor(credentialForm)),otherUploads_);}otherUploads_->setProperty("inImgur",imgurDest);}
 refreshOtherUploads();dav_->setProvider(dav?provider:dav_->provider());dav_->setVisible(dav);if(dav){findControl<QPushButton*>("storeCredentials")->setVisible(davCredentials);access_->setVisible(davCredentials);secret_->setVisible(davCredentials);}else if(gdriveDest){findControl<QPushButton*>("storeCredentials")->setVisible(gdriveClientRow);}else if(dropboxDest){findControl<QPushButton*>("storeCredentials")->setVisible(dropboxClientRow);}else if(catboxDest){findControl<QPushButton*>("storeCredentials")->setVisible(catboxCredentials);}const auto accessLabel=b2?putgd::strings::settings::settings_window::application_key_id():provider==dav::nextcloudId?putgd::strings::settings::settings_window::login_name():provider==dav::webdavId?putgd::strings::settings::settings_window::user():putgd::strings::settings::settings_window::access_key_id();const auto secretLabel=b2?putgd::strings::settings::settings_window::application_key():provider==dav::nextcloudId?putgd::strings::settings::settings_window::app_password():provider==dav::webdavId?putgd::strings::settings::settings_window::password():putgd::strings::settings::settings_window::secret_access_key();relabel(credentialForm,accessRow,accessLabel);relabel(credentialForm,secretRow,secretLabel);access_->setAccessibleName(accessLabel);secret_->setAccessibleName(secretLabel);secret_->setProperty("secretKind",b2?"b2":provider==dav::nextcloudId?"nextcloud":provider==dav::webdavId?"webdav":"s3");protonPanel_->setVisible(provider=="proton-drive");// The connection test sits in Credentials, Proton's Account card, Uguu's Server card, or, for a Catbox or Litterbox
 // destination without Credentials, its Uploads or Expiry card: wherever it is, it moves to that one.
 if(auto* footer=findControl<QWidget*>("destinationTestSection")){QFormLayout* host=(storage||http||dav||sftpDest||gdriveDest||dropboxDest||catboxCredentials)?credentialForm:catboxDest?catboxPanel_->testHost():imgurDest?imgurPanel_->testHost():uguuDest?uguuPanel_->testHost():protonForm;if(footer->parentWidget()!=host->parentWidget()){QList<QFormLayout*> hosts{credentialForm,protonForm,uguuPanel_->testHost(),imgurPanel_->testHost()};hosts.append(catboxPanel_->testHosts());for(auto* form:std::as_const(hosts)){int at=-1;QFormLayout::ItemRole role;form->getWidgetPosition(footer,&at,&role);if(at<0)continue;auto taken=form->takeRow(at);delete taken.fieldItem;delete taken.labelItem;break;}host->addRow(footer);footer->show();}}if(auto* footer=findControl<QWidget*>("destinationTestSection"))footer->show();test->setVisible(storage||http||dav||sftpDest||gdriveDest||dropboxDest||catboxDest||uguuDest||imgurDest||provider=="proton-drive");test->setText(sftpDest?sftpPanel_->testLabel():gdriveDest?gdrivePanel_->testLabel():dropboxDest?dropboxPanel_->testLabel():catboxDest?catboxPanel_->testLabel():imgurDest?imgurPanel_->testLabel():uguuDest?uguuPanel_->testLabel():storage||http||dav?putgd::strings::settings::settings_window::test_upload_link():putgd::strings::settings::settings_window::check_account_folder());sizeProtonAccountButtons();test->setAccessibleName(test->text());testScope->setText(catboxDest?catboxPanel_->testScope():imgurDest?imgurPanel_->testScope():uguuDest?uguuPanel_->testScope():storage?putgd::strings::settings::settings_window::tests_an_upload_its_link():gdriveDest?(gdrivePanel_->shareByDefault()?putgd::strings::settings::settings_window::gdrive_test_scope_share():putgd::strings::settings::settings_window::gdrive_test_scope_private()):dropboxDest?(dropboxPanel_->shareByDefault()?putgd::strings::settings::settings_window::dropbox_test_scope_share():putgd::strings::settings::settings_window::dropbox_test_scope_private()):dav?putgd::strings::settings::settings_window::dav_link_test():sftpDest?putgd::strings::settings::settings_window::connects_signs_in_uploads_a():http?putgd::strings::settings::settings_window::custom_uploader_test():putgd::strings::settings::settings_window::proton_test_scope());showSecret_->setAccessibleName(revealName(secret_,showSecret_->isChecked()));reveal->setText(showSecret_->accessibleName());reveal->setToolTip(reveal->text());test->setToolTip(catboxDest?catboxPanel_->testToolTip():imgurDest?imgurPanel_->testToolTip():uguuDest?uguuPanel_->testToolTip():sftpDest?putgd::strings::settings::settings_window::sftp_test_tip():gcsDest?putgd::strings::settings::settings_window::test_service_account_upload_link():gdriveDest?putgd::strings::settings::settings_window::gdrive_test_tip():dropboxDest?putgd::strings::settings::settings_window::dropbox_test_tip():s3||r2?putgd::strings::settings::settings_window::test_upload_link_access_cleanup():dav?putgd::strings::settings::settings_window::upload_a_test_file_verify():http?putgd::strings::settings::settings_window::upload_a_test_file_open():b2?putgd::strings::settings::settings_window::test_application_key_upload_link():putgd::strings::settings::settings_window::proton_test_tip());if(advancedRow->parentWidget()!=(storage?destinationDetails->parentWidget():publicationForm->parentWidget())){auto* previous=storage?publicationForm:destinationDetails;auto taken=previous->takeRow(advancedRow);delete taken.fieldItem;delete taken.labelItem;auto* target=storage?destinationDetails:publicationForm;int row=-1;QFormLayout::ItemRole role;target->getWidgetPosition(storage?connectionPanel_:protonAdvancedPanel,&row,&role);target->insertRow(row<0?target->rowCount():row,advancedRow);}advancedRow->show();advanced->setVisible(true);if(http||dav||gdriveDest||dropboxDest||catboxDest||uguuDest||imgurDest)advancedRow->hide();QStringList departures;if(s3&&s3_["storageClass"]->text()!="STANDARD")departures.append(storageClassLabel(s3_["storageClass"]->text()));if(gcsDest&&gcsStorageClass_->currentData()!="DEFAULT")departures.append(gcsStorageClass_->currentText());if(s3&&addressing_->currentData()!="auto")departures.append(addressing_->currentText());for(const auto& timeout:{QString("connectTimeoutMs"),QString("requestTimeoutMs")})if(inputText(s3_[timeout]).toDouble()!=(timeout=="connectTimeoutMs"?5:60))departures.append(timeout=="connectTimeoutMs"?putgd::strings::settings::settings_window::seconds_connect(inputText(s3_[timeout])):putgd::strings::settings::settings_window::seconds_request(inputText(s3_[timeout])));connectionSummary->setText(departures.join(" · "));connectionSummary->setVisible(storage&&!expanded&&!departures.isEmpty());protonAdvancedForm->parentWidget()->setVisible(provider=="proton-drive"&&expanded);endpointHint_->setText(r2?r2::endpoint(r2AccountId_->text(),r2Jurisdiction_->currentData().toString()):s3_["endpoint"]->text());updateBucketHint();{const QSignalBlocker block(s3Service);const auto endpoint=s3_["endpoint"]->text();s3Service->setCurrentIndex(s3AmazonEndpoint(endpoint)?0:1);}if(b2){const auto settings=editedProfile()["settings"].toObject();static_cast<Ui::ElidedLabel*>(linkExample_)->setText(b2::fileUrl(settings,"https://f000.backblazeb2.com",b2::fileName(settings,"Screenshot.png"))+(authorized?QStringLiteral("?Authorization=…"):QString()));}else if(gcsDest){auto settings=editedProfile()["settings"].toObject();if(authorized)settings["publicUrlBase"]=QJsonValue::Null;static_cast<Ui::ElidedLabel*>(linkExample_)->setText(gcs::publicUrl(settings,gcs::objectName(settings,"Screenshot.png"))+(authorized?QStringLiteral("?X-Goog-Algorithm=GOOG4-RSA-SHA256&…"):QString()));}else{auto settings=editedProfile()["settings"].toObject();if(r2)settings=r2::s3Settings(settings);if((s3||r2)&&authorized)settings["publicUrlBase"]=QJsonValue::Null;static_cast<Ui::ElidedLabel*>(linkExample_)->setText(publicObjectUrl(settings,s3_["objectPrefix"]->text()+"Screenshot.png")+((s3||r2)&&authorized?QStringLiteral("?X-Amz-Signature=…"):QString()));}};
 // Keep advanced controls and the connection test inside the provider's cards.
 pageLayout->removeWidget(advanced);pageLayout->removeWidget(connectionPanel_);destinationDetails->addRow(connectionPanel_);protonLayout->removeWidget(protonAdvancedForm->parentWidget());publicationForm->addRow(protonAdvancedForm->parentWidget());
 for(const auto& key:QStringList{"publicUrlBase","bucket","objectPrefix","endpoint"})connect(s3_[key],&QLineEdit::textChanged,this,[this]{if(!loading_&&updateProviderVisibility_)updateProviderVisibility_();});connect(r2AccountId_,&QLineEdit::textChanged,this,[this]{if(!loading_&&updateProviderVisibility_)updateProviderVisibility_();});
 connect(advanced,&QToolButton::toggled,this,[this]{updateProviderVisibility_();emit viewStateChanged();});connect(customEndpoint,&QCheckBox::toggled,this,[this]{updateProviderVisibility_();});
 connect(providerType_,&QComboBox::currentIndexChanged,this,&SettingsWindow::switchProvider);
 connect(destinationList_,&QListWidget::currentRowChanged,this,[this](int index){if(!loading_)profile_->setCurrentIndex(index);refreshUploadedCount();});
 // Kept current while Destinations shows: a new upload or a History change counts at once.
 connect(&settings_,&UiSession::statusChanged,this,[this]{if(destinationPage_&&destinationPage_->isVisible())refreshUploadedCount();});connect(profile_,&QComboBox::currentIndexChanged,this,[this]{if(loading_)return;flushTyping();storeProfile();loadProfile();refreshDestinationList();if(destinationPage_->isVisible())activateDestinations();emit viewStateChanged();});
 connect(defaultButton_,&QPushButton::clicked,this,[this]{if(checkState(editedProfile())!="passed"&&!Ui::confirm(this,putgd::strings::settings::settings_window::untested_destination_title(),putgd::strings::settings::settings_window::use_untested_destination(profileLabel_->text()),putgd::strings::settings::settings_window::make()))return;{const QSignalBlocker block(captureProfile_);captureProfile_->setCurrentIndex(captureProfile_->findData(profileId_->text()));}queueCaptureEdit(defaultButton_);});
 removeShown_=[this]{flushTyping();
 // #1759: the confirmation says how many History items went to it (counted when it was selected); their files stay there.
 const auto all=candidate()["profiles"].toArray();const int at=profile_->currentIndex();if(at<0||at>=all.size())return;const auto label=profileLabel_->text();
 const int uploaded=uploadedCounts_.value(all[at].toObject()["id"].toString(),-1);
 const auto files=uploaded<0?putgd::strings::settings::settings_window::files_stay():uploaded==0?putgd::strings::settings::settings_window::no_history_items_uploaded():putgd::strings::settings::settings_window::history_items_uploaded(uploaded);
 const auto removing=all[at].toObject()["id"].toString();
 if(!loginForgetting_.isEmpty())return;     // the keychain may be asking for its password
 if(loginRemoving_!=removing&&davRemoving_!=removing&&gdriveRemoving_!=removing&&dropboxRemoving_!=removing&&!Ui::confirm(this,putgd::strings::settings::settings_window::remove_destination_title(),putgd::strings::settings::settings_window::remove_destination_body(label,files),putgd::strings::settings::settings_window::remove_destination(),true))return;
 // #1872: a Nextcloud destination's app password is revoked on the server first (SettingsDav.cpp);
 // the removal follows once that has an answer, whatever it is.
 if(all[at].toObject()["provider"]==dav::nextcloudId&&davRemoving_!=removing&&!loginShared(removing)&&!selectedDestinationChanged()){revokeBeforeRemoving(removing);return;}
 if(all[at].toObject()["provider"]==gdrive::providerId&&gdriveRemoving_!=removing&&!selectedDestinationChanged()){revokeGDriveBeforeRemoving(removing);return;}
 const auto savedDropbox=[&]{for(const auto& value:acceptedDocument()["profiles"].toArray()){const auto saved=value.toObject();if(saved["id"]==removing)return saved["provider"]==dropbox::providerId;}return false;};
 if(dropboxRemoving_!=removing&&savedDropbox()){revokeDropboxBeforeRemoving(removing);return;}
 if(loginRemoving_!=removing&&loginToForget(removing)){forgetLoginBeforeRemoving(removing);return;}
 loginRemoving_.clear();davRemoving_.clear();gdriveRemoving_.clear();dropboxRemoving_.clear();storeProfile();draft_=candidate();auto profiles=draft_["profiles"].toArray();const int index=profile_->currentIndex();if(index<0||index>=profiles.size())return;const auto id=profiles[index].toObject()["id"].toString();// Routes to it go back to what the file has: no destination where the file routes to it too.
  const auto accepted=acceptedDocument();const auto back=[&](const QJsonValue& route){const auto object=route.toObject();const auto named=object.value("profileId").toString();return object.value("destination")=="upload"&&named!=id?named:QString();};
  if(captureProfile_->currentData()==id){const QSignalBlocker block(captureProfile_);captureProfile_->setCurrentIndex(qMax(0,captureProfile_->findData(back(accepted.value("captureDefaults")))));updateCaptureInheritance();}
  {// Quietly: the removal's own fallback, worked out from the file when it is sent, covers these.
   const QScopedValueRollback quiet(loading_,true);for(const auto& action:Settings::presentationOrder())if(actionProfiles_[action]->currentData()==id)actionProfiles_[action]->setCurrentIndex(qMax(0,actionProfiles_[action]->findData(back(accepted.value("actions").toObject().value(action)))));}
  updateCaptureInheritance();
  // Routes the draft itself holds stop naming it, as the removal saves them, so nothing of it is
  // left unsaved (#1762); the form's routes stay unedited unless they were edited already.
  if(auto capture=draft_.value("captureDefaults").toObject();capture.value("profileId")==QJsonValue(id)){const auto file=accepted.value("captureDefaults");if(file.isObject()&&file.toObject().value("profileId")!=QJsonValue(id))draft_["captureDefaults"]=file;else{capture["destination"]="local";capture["profileId"]=QJsonValue::Null;draft_["captureDefaults"]=capture;}}
  {auto actions=draft_.value("actions").toObject();const auto saved=accepted.value("actions").toObject();for(auto it=actions.begin();it!=actions.end();++it){auto action=it.value().toObject();if(action.value("profileId")!=QJsonValue(id))continue;const auto file=saved.value(it.key()).toObject();if(file.value("profileId")!=QJsonValue(id)&&file.contains("destination")){for(const auto* key:{"destination","profileId","publicationMode"}){if(file.contains(key))action[key]=file.value(key);else action.remove(key);}}else{action["destination"]="local";action["profileId"]=QJsonValue::Null;}it.value()=action;}draft_["actions"]=actions;}
  profiles.removeAt(index);
  // A destination that sent its other uploads here sends them nowhere now (Settings::normalized does the same for any document).
  for(qsizetype i=0;i<profiles.size();++i){auto other=profiles.at(i).toObject();if(other.value("otherUploads")==QJsonValue(id)){other.remove("otherUploads");profiles[i]=other;}}
  if(index<profileEditors_.size())profileEditors_.removeAt(index);if(index<credentialDrafts_.size())credentialDrafts_.removeAt(index);draft_["profiles"]=profiles;rebuildProfiles(qMin(index,int(profiles.size())-1));queueRemoval(id);refreshDestinationList();};
 connect(remove,&QPushButton::clicked,this,removeShown_);
 connect(dev,&QPushButton::clicked,this,&SettingsWindow::importDevelopmentProfile);
 connect(s3_["region"],&QLineEdit::textChanged,this,[this](const QString& region){if(loading_)return;auto* endpoint=s3_["endpoint"];const auto previous=s3_["region"]->property("previousRegion").toString();if(endpoint->text()=="https://s3."+previous+".amazonaws.com")endpoint->setText("https://s3."+region+".amazonaws.com");s3_["region"]->setProperty("previousRegion",region);updateProviderVisibility_();});
 // A Region message follows Endpoint: moving a destination to Cloudflare R2, which ignores Region,
 // clears it at once, under the field, in the footer and in the destination status. It is only
 // ever cleared here; a save reports a Region that is still wrong.
 // A message that clears goes at once; a new one waits until typing pauses, so "us-" doesn't flash.
 auto* settle=new QTimer(this);settle->setSingleShot(true);settle->setInterval(400);connect(settle,&QTimer::timeout,this,[this]{if(!loading_)updateRegionFeedback();});
 for(auto* field:{s3_["endpoint"],s3_["region"]}){
  connect(field,&QLineEdit::textChanged,this,[this,settle]{if(loading_)return;if(updateRegionFeedback(true))settle->stop();else settle->start();});
  connect(field,&QLineEdit::editingFinished,this,[this,settle]{if(loading_)return;settle->stop();updateRegionFeedback();});
 }
 connect(credentials,&QPushButton::clicked,this,[this]{if(!admitSetup())return;resetCredentialSecretDisplay();
  // #1361: a custom uploader stores the values typed into its Secret rows, by name.
  if(providerType_->currentData()==CustomUploaderPanel::provider()){QJsonObject values;const auto typed=uploader_->typedSecrets();for(auto it=typed.cbegin();it!=typed.cend();++it)values[it.key()]=it.value();if(values.isEmpty()){status({"credential_invalid",putgd::strings::settings::settings_window::enter_a_value_in_a(),{}});return;}beginSetup("storeCredentials",{{"values",values}});return;}
  // #1871: an SFTP destination stores its password and key passphrase by name; an empty one is not used.
  if(providerType_->currentData()==SftpPanel::provider()){if(!sftpPanel_->hasTypedSecrets()){status({"credential_invalid",putgd::strings::settings::settings_window::type_a_password_a_key(),{}});return;}QJsonObject values;const auto typed=sftpPanel_->typedSecrets();for(auto it=typed.cbegin();it!=typed.cend();++it)values[it.key()]=it.value();beginSetup("storeCredentials",{{"values",values}});return;}
  // #2339: a Google Cloud Storage destination stores its Service Account JSON key by name.
  if(providerType_->currentData()==gcs::providerId){if(!gcsPanel_->hasTypedSecrets()){status({"credential_invalid",putgd::strings::settings::settings_window::paste_a_google_cloud_service(),{}});return;}QJsonObject values;const auto typed=gcsPanel_->typedSecrets();for(auto it=typed.cbegin();it!=typed.cend();++it)values[it.key()]=it.value();beginSetup("storeCredentials",{{"values",values}});return;}
  // #2346: Google Drive stores an optional BYO Google OAuth Desktop client JSON by name.
  if(providerType_->currentData()==gdrive::providerId){if(!gdrivePanel_->hasTypedSecrets()){status({"credential_invalid",putgd::strings::settings::settings_window::paste_a_google_oauth_desktop(),{}});return;}QJsonObject values;const auto typed=gdrivePanel_->typedSecrets();for(auto it=typed.cbegin();it!=typed.cend();++it)values[it.key()]=it.value();beginSetup("storeCredentials",{{"values",values}});return;}
  // Catbox stores its userhash by name; Litterbox stores nothing.
  if(CatboxPanel::handles(providerType_->currentData().toString())){if(!catboxPanel_->hasTypedSecrets()){status({"credential_invalid",putgd::strings::settings::settings_window::paste_your_catbox_userhash_first(),{}});return;}if(!catboxPanel_->inputValid()){status({"credential_invalid",putgd::strings::settings::settings_window::that_doesnt_look_like_a(),{}});return;}QJsonObject values;const auto typed=catboxPanel_->typedSecrets();for(auto it=typed.cbegin();it!=typed.cend();++it)values[it.key()]=it.value();beginSetup("storeCredentials",{{"values",values}});return;}
  // #2359: Dropbox stores an optional BYO App key override by name.
  if(providerType_->currentData()==dropbox::providerId){if(!dropboxPanel_->hasTypedSecrets()){status({"credential_invalid",putgd::strings::settings::settings_window::enter_a_dropbox_app_key(),{}});return;}QJsonObject values;const auto typed=dropboxPanel_->typedSecrets();for(auto it=typed.cbegin();it!=typed.cend();++it)values[it.key()]=it.value();beginSetup("storeCredentials",{{"values",values}});return;}
  QJsonObject value{{"accessKey",access_->text()},{"secretKey",secret_->text()},{"sessionToken",token_->text()}};beginSetup("storeCredentials",value);});connect(unlock,&QPushButton::clicked,this,[this]{beginSetup("unlockCredentials");});connect(test,&QPushButton::clicked,this,[this]{
  // Uguu: a typed address that can't be used is never quietly replaced by the last saved one.
  if(UguuPanel::handles(providerType_->currentData().toString()))uguuPanel_->commitTyped();
  if(UguuPanel::handles(providerType_->currentData().toString())&&!uguuPanel_->problem().isEmpty()){status({"uguu_settings_invalid",uguuPanel_->problem(),{{"field","server"}}});return;}
  // Flush just-typed settings so filling the form top to bottom and clicking Test tests what is on screen.
  flushTyping();drainSaves();
  const auto startTest=[this]{beginSetup("testDestination",typedTestCredentials());};
  if(!conflict_&&!autosaveBlocked_&&savePending()){
   const auto target=profileId_->text();
   testAccepting_=true;updateSetupButton();
   saveWaiters_.append([g=QPointer<SettingsWindow>(this),target,startTest](const Error& saveError){
    if(!g)return;
    g->testAccepting_=false;g->updateSetupButton();
    if(saveError||g->profileId_->text()!=target){
     if(auto reply=std::exchange(g->encryptTestReply_,{})){g->encryptTestFor_.clear();reply(saveError?saveError:Error{"save_first",putgd::strings::settings::settings_window::finish_edits_before_connecting(),{}},{});}
     return;
    }
    startTest();
   });
   return;
  }
  startTest();});
 // Each page's status line carries its recovery actions beside the message:
 // Reload from file… for a conflict, Retry saving for a refused save. Saved
 // notes stay meta type; errors take body type (the style's meta role).
 // #1675: a configuration file the resident refused has its own line, which form feedback never
 // writes or clears; only a successful reload or save does (configurationChanged).
 for(auto** line:{&fileError_,&destinationFileError_}){*line=new MetadataLabel;(*line)->setTextInteractionFlags(Qt::TextSelectableByMouse);(*line)->setObjectName(line==&fileError_?"configFileError":"destinationConfigFileError");(*line)->setWordWrap(true);(*line)->setTextFormat(Qt::PlainText);Ui::role(*line,"error");(*line)->hide();}
 showFileError();
 {
  settingsReceipt_=Ui::floatingFeedback(this);
  destinationReceipt_=Ui::floatingFeedback(destinationContent);
 }
 status_=new QLabel;status_->setObjectName("settingsStatus");status_->setWordWrap(true);Ui::role(status_,"meta");destinationStatus_=new QLabel;destinationStatus_->setObjectName("destinationStatus");destinationStatus_->setWordWrap(true);Ui::role(destinationStatus_,"muted");
 for(auto* line:{status_,destinationStatus_})line->setProperty("statusLine",true);     // read aloud (#2977)
 // Settings' status is a footer under the scrolling page, set off by a hairline.
 QList<SettingsStatusRow*> feedbackRows;QList<QHBoxLayout*> statusRows;for(int i=0;i<2;++i){auto* message=new QWidget;auto* text=new QVBoxLayout(message);text->setContentsMargins(0,0,0,0);text->setSpacing(space(Space::xs));auto* holder=new QWidget;auto* held=new QVBoxLayout(holder);held->setContentsMargins(0,0,0,0);held->addWidget(i?destinationStatus_:status_);text->addWidget(holder);text->addWidget(i?destinationFileError_:fileError_);auto* row=new SettingsStatusRow(message,i==1);row->setObjectName(i?"destinationStatusRow":"settingsStatusRow");feedbackRows.append(row);statusRows.append(row->actions());if(i){destinationPane->addWidget(row);}else layout->addWidget(row);}
 // Council 22: a conflict is a warning, not a failure: a banner with Reload from file…, not red text.
 for(int i=0;i<2;++i){auto* banner=new Ui::Banner(Ui::Banner::Tone::Warning,conflictMessage());banner->setObjectName(i?"destinationConflictBanner":"settingsConflictBanner");banner->setAction(putgd::strings::settings::settings_window::reload_from_file());auto* reload=banner->actionButton();reload->setObjectName(i?"reloadDestinationConflict":"reloadConflict");reload->setAccessibleName(putgd::strings::settings::settings_window::reload_settings_from_file());reload->setToolTip(putgd::strings::settings::settings_window::reload_settings_from_file_asking());reload->hide();banner->hide();reloadConflict_.insert(i,reload);conflictBanners_.insert(i,banner);feedbackRows[i]->addBanner(banner);connect(reload,&QPushButton::clicked,this,&SettingsWindow::reloadFromFile);}
 for(int i=0;i<2;++i){auto* retry=new QPushButton(putgd::strings::settings::settings_window::retry_saving());retry->setObjectName(i?"retryDestinationAutosave":"retryAutosave");retry->hide();retryAutosave_.append(retry);statusRows[i]->addWidget(retry,0,Qt::AlignTop);connect(retry,&QPushButton::clicked,this,&SettingsWindow::retrySaving);}
 for(int i=0;i<2;++i)new VisibleWithParts(feedbackRows[i],{i?destinationStatus_:status_,conflictBanners_[i],retryAutosave_[i],i?destinationFileError_:fileError_});
 auto* testSection=new FormRow;testSection->setObjectName("destinationTestSection");auto* testBox=new QVBoxLayout(testSection);testBox->setContentsMargins(space(Space::l),space(Space::s),space(Space::l),space(Space::s));testBox->setSpacing(space(Space::s));auto* testLine=new QHBoxLayout;testLine->setSpacing(space(Space::l));auto* testText=new QVBoxLayout;testText->setSpacing(space(Space::xs));testText->setAlignment(Qt::AlignVCenter);testText->addWidget(Ui::label(putgd::strings::settings::settings_window::connection_test(),"body"));testText->addWidget(testScope);testLine->addLayout(testText,1);testLine->addWidget(test,0,Qt::AlignRight|Qt::AlignVCenter);testBox->addLayout(testLine);new ConnectionTestSizer(testSection,testLine,testScope,test);credentialForm->addRow(testSection);testSection->setProperty("preferenceRow",true);testSection->setProperty("preferenceRowInset",true);testSection->setProperty("preferenceNaturalHeight",true);
 connect(scrollHeight_,&QSpinBox::valueChanged,this,[this]{queueEdit(scrollHeight_);});
 connect(randomLength_,&QSpinBox::valueChanged,this,[this]{queueEdit(randomLength_);});
 // #1704: typed text is queued once typing pauses or the field is left; a choice, a toggle, a
 // paste or a value set for the user is queued at once.
 typingPause_=new QTimer(this);typingPause_->setSingleShot(true);typingPause_->setInterval(600);connect(typingPause_,&QTimer::timeout,this,&SettingsWindow::flushTyping);
 const auto typing=[this](QWidget* control){if(!control->hasFocus()||pasting_==control)return false;if(typingControl_&&typingControl_!=control)flushTyping();typingControl_=control;typingPause_->start();return true;};
 // A paste is marked for the change it makes, then forgotten.
 const auto pasted=[this](QWidget* control){pasting_=control;QTimer::singleShot(0,this,[this]{pasting_=nullptr;});};
 const auto leftField=[this](QWidget* control){if(control==typingControl_)flushTyping();};
 for(auto* edit:findChildren<QLineEdit*>()){if(edit==access_||edit==secret_||edit==token_||edit==protonPassword_||edit->property("configPath").toString().isEmpty())continue;new TypingWatch(edit,pasted,leftField);connect(edit,&QLineEdit::textChanged,this,[this,edit,typing]{if(loading_||edit->property("presetLabel").toBool())return;dirty();if(!edit->isReadOnly()&&typing(edit))return;
  // Endpoint follows a Region being typed and saves with it.
  if(edit==s3_.value("endpoint")&&s3_.value("region")&&s3_.value("region")->hasFocus())return;queueEdit(edit);});connect(edit,&QLineEdit::editingFinished,this,[this,edit]{queueEdit(edit);});}
 for(auto* edit:{access_,secret_,token_,protonPassword_})connect(edit,&QLineEdit::textChanged,this,&SettingsWindow::viewStateChanged);
 for(auto* combo:findChildren<QComboBox*>())if(combo!=profile_&&combo->objectName()!="previewCacheChoice"&&!combo->property("configPath").toString().isEmpty())connect(combo,&QComboBox::currentIndexChanged,this,[this,combo]{queueEdit(combo);});
 for(auto* box:{quickRedactTerms_,quickRedactPatterns_}){new TypingWatch(box,pasted,leftField);connect(box,&QPlainTextEdit::textChanged,this,[this,box,typing]{if(loading_)return;dirty();if(!typing(box))queueEdit(box);});}
 for(auto* check:findChildren<QCheckBox*>())if(!check->property("configPath").toString().isEmpty())connect(check,&QCheckBox::toggled,this,[this,check]{queueEdit(check);});
 // #237: a picked theme applies at once and saves without the autosave delay,
 // so the resident passes it to putgd-record straight away too.
 connect(appearance_,&QComboBox::currentIndexChanged,this,[this]{
  if(loading_||resetting_)return;
  appearancePreviewed_=true;emit appearancePreview(appearance_->currentData().toString());
  // Nothing to save, or saving is blocked until Retry saving or Reload: the
  // accepted theme stays.
  if(!queued(themePath)||autosaveBlocked_||conflict_)endAppearancePreview();
 });
 for(auto* spin:findChildren<QAbstractSpinBox*>())connect(spin,&QAbstractSpinBox::editingFinished,this,[this,spin]{queueEdit(spin);});
 // Editable values use the interface face; read-only commands and paths keep mono.
 // Trailing actions share their field's line box, including enlarged text.
 for(auto* button:findChildren<QPushButton*>())if(button->property("uiDensity")!="compact"&&button->maximumHeight()>=Ui::scaled(Ui::Metric::control)){auto policy=button->sizePolicy();policy.setVerticalPolicy(QSizePolicy::Preferred);button->setSizePolicy(policy);button->setMinimumHeight(Ui::scaled(Ui::Metric::control));}
 // The form owns the helper line, so its height participates in row allocation.
 for(int row=0;row<credentialForm->rowCount();++row)if(auto* item=credentialForm->itemAt(row,QFormLayout::FieldRole);item&&item->widget()){auto* field=item->widget();if(field->property("visualRole")=="settingRow"||field->property("separateFieldHint").toBool())continue;if(auto* box=field->layout()){auto margins=box->contentsMargins();margins.setBottom(margins.bottom()+space(Space::s));box->setContentsMargins(margins);field->setMinimumHeight(box->totalMinimumSize().height());}else{field->setContentsMargins(0,0,0,space(Space::s));field->setMinimumHeight(Ui::scaled(Ui::Metric::control)+space(Space::s));}}
 // Keep each existing field as the form's row, so autosave and row visibility keep their identities.
 auto privacyRow=updatesForm->takeRow(privacy);auto privacyNote=updatesForm->takeRow(privacyText);delete privacyRow.fieldItem;delete privacyNote.fieldItem;updatesForm->addRow(privacy);updatesForm->addRow(privacyText);
 for(auto* form:preferenceForms)PreferenceRows::box(form);
 shortenersPanel_->refresh();
 // One label column across Settings, measured from the captions that sit in it, so values stay at
 // one x when you move between pages.
 PreferenceRows::alignChoices(tabs_);
 for(auto* box:preferencePages){box->setSizeConstraint(QLayout::SetMinimumSize);auto* body=box->parentWidget();auto* scroll=qobject_cast<QScrollArea*>(body->parentWidget()->parentWidget());auto* column=new FormRow;column->setObjectName(box==general?"generalPreferenceColumn":box==capture?"capturePreferenceColumn":box==output?"outputPreferenceColumn":box==shortenersPage?"shortenersPreferenceColumn":box==textPage?"textPreferenceColumn":box==shortcutsPage?"shortcutsPreferenceColumn":"advancedPreferenceColumn");auto* centered=new QVBoxLayout(column);centered->setContentsMargins(0,0,0,0);centered->setSpacing(0);
  // The page header spans the content; its sections flow into one column, or two on a wide window
  // (Ui::CardColumns), in their reading order. Hotkeys has one section that splits by itself.
  auto* sections=new FormRow;sections->setObjectName(column->objectName().replace("PreferenceColumn","PreferenceSections"));sections->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Minimum);auto* flow=new Ui::CardColumns(sections);flow->setSpacing(space(Space::xxl));
  while(auto* item=box->takeAt(0)){if(!centered->count()){if(auto* widget=item->widget()){addPreferenceWidget(centered,widget);delete item;centered->addSpacing(box==shortcutsPage?space(Space::s):space(Space::xl));centered->addWidget(sections);continue;}}
   if(auto* widget=item->widget()){flow->addWidget(widget);delete flow->takeAt(flow->count()-1);flow->addItem(new QWidgetItem(widget));delete item;}else if(auto* nested=item->layout()){auto* holder=new QWidget;nested->setParent(nullptr);holder->setLayout(nested);flow->addWidget(holder);}else delete item;}
  column->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Minimum);box->addWidget(column,0,Qt::AlignLeft);if(scroll){scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);// A page splits when it shows two sections or more; Hotkeys splits its groups.
   const bool groups=box==shortcutsPage;auto* splitter=groups?dynamic_cast<Ui::CardColumns*>(shortcuts_->findChild<QWidget*>("shortcutGroups")->layout()):flow;new PreferenceColumnSizer(column,scroll->viewport(),[splitter](int width){return splitter&&splitter->splitsAt(width);},groups?Ui::keyRows:Ui::ColumnRule{},groups?shortcuts_->findChild<QWidget*>("shortcutGroups"):sections);}}
 for(auto* field:destinationBody->findChildren<QWidget*>())if((qobject_cast<QLineEdit*>(field)&&!qobject_cast<QAbstractSpinBox*>(field->parentWidget()))||qobject_cast<QComboBox*>(field)){field->setProperty("uiFullWidth",true);if(auto* combo=qobject_cast<QComboBox*>(field))combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);field->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);field->setMaximumWidth(QWIDGETSIZE_MAX);for(auto* line:destinationBody->findChildren<QLayout*>())line->setAlignment(field,{});}
 for(auto* form:destinationBody->findChildren<QFormLayout*>()){for(int row=0;row<form->rowCount();++row)if(auto* item=form->itemAt(row,QFormLayout::FieldRole);item&&item->widget())item->widget()->setProperty("preferenceResponsive",true);PreferenceRows::box(form);}PreferenceRows::alignChoices(destinationBody,true);
 for(auto* field:destinationBody->findChildren<QWidget*>())if(qobject_cast<QLineEdit*>(field)&&field!=profileLabel_&&!qobject_cast<QComboBox*>(field->parentWidget())&&!qobject_cast<QAbstractSpinBox*>(field->parentWidget()))Ui::role(field,QStringList{"s3PublicUrlBase","s3Endpoint"}.contains(field->objectName())?"technical":"body");
 for(auto* spin:destinationBody->findChildren<QAbstractSpinBox*>()){spin->ensurePolished();spin->setFixedWidth(qMax(Ui::scaled(120),spin->sizeHint().width()));}
 for(auto* label:destinationBody->findChildren<QLabel*>())if(label->property("visualRole")=="meta"||label->property("visualRole")=="muted"){label->setProperty("uiStatus",true);Ui::role(label,"secondary");}


 auto* destinationColumn=new FormRow;destinationColumn->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Minimum);destinationColumn->setObjectName("destinationPreferenceColumn");auto* destinationColumnBox=new QVBoxLayout(destinationColumn);destinationColumnBox->setContentsMargins(0,0,0,0);destinationColumnBox->setSpacing(space(Space::xxl));while(auto* item=pageLayout->takeAt(0)){if(auto* widget=item->widget()){addPreferenceWidget(destinationColumnBox,widget);delete item;}else destinationColumnBox->addItem(item);}pageLayout->addWidget(destinationColumn,0,Qt::AlignLeft);destinationScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);new PreferenceColumnSizer(destinationColumn,destinationScroll->viewport(),{});
 const auto sharedForms=tabs_->findChildren<QFormLayout*>();for(int page=0;page<tabs_->count();++page)if(auto* scroll=qobject_cast<QScrollArea*>(tabs_->widget(page)))Ui::alignForms(scroll->widget(),sharedForms);Ui::alignChoices(tabs_,sharedForms);
 for(auto* field:findChildren<QLineEdit*>())if(field!=profileLabel_&&!qobject_cast<QComboBox*>(field->parentWidget())&&!qobject_cast<QAbstractSpinBox*>(field->parentWidget())&&field->maximumWidth()==QWIDGETSIZE_MAX&&!field->property("uiFullWidth").toBool())field->setMaximumWidth(Ui::scaled(480));
 connect(&settings_,&UiSession::accepted,this,[this]{configurationChanged();refreshEffectiveLimits();});connect(&settings_,&UiSession::statusChanged,this,[this]{configurationChanged();refreshDiagnostics();});connect(&settings_,&UiSession::destinationStatusChanged,this,[this]{refreshDestinationList();updateProtonAccountDisplay();});
 // The resident's startup unlock can end after Destinations opened; show the key it read (#600).
 connect(&settings_,&UiSession::credentialsChanged,this,[this]{refreshCredentialHint();});connect(tabs_,&QTabWidget::currentChanged,this,&SettingsWindow::viewStateChanged);
 // #348: Updates stays in view while a freshly shown window settles its size and
 // rows, until the user scrolls or leaves the page.
 if(auto* scroll=qobject_cast<QScrollArea*>(tabs_->widget(pageIndex("General")))){
  connect(scroll->verticalScrollBar(),&QScrollBar::rangeChanged,this,[this]{if(revealUpdates_)revealUpdates();});
  connect(scroll->verticalScrollBar(),&QScrollBar::actionTriggered,this,[this]{revealUpdates_=false;});
  generalPage_=scroll;updatesCard_=updatesForm_->parentWidget();scroll->installEventFilter(this);updatesCard_->installEventFilter(this);
 }
 connect(this,&SettingsWindow::viewStateChanged,this,&SettingsWindow::updateStoreButtons);
 setupTimer_=new QTimer(this);setupTimer_->setInterval(500);connect(setupTimer_,&QTimer::timeout,this,&SettingsWindow::pollSetup);
 for(auto* label:findChildren<QLabel*>())label->setTextFormat(Qt::PlainText);
 // #2151: Tab follows the rows as they show. Controls made before their row joined the window (a
 // disclosure's chevron, its help) otherwise sit at the end of the focus chain and Tab skips them.
 {std::function<void(QLayout*,QList<QWidget*>&)> collect=[&](QLayout* layout,QList<QWidget*>& order){
   // A form's items are indexed in insertion order, which boxing changes: walk it by rows.
   QList<QLayoutItem*> items;if(auto* form=qobject_cast<QFormLayout*>(layout)){for(int row=0;row<form->rowCount();++row)for(auto role:{QFormLayout::LabelRole,QFormLayout::FieldRole,QFormLayout::SpanningRole})if(auto* item=form->itemAt(row,role))items.append(item);}else for(int i=0;layout&&i<layout->count();++i)items.append(layout->itemAt(i));
   for(auto* item:std::as_const(items)){if(auto* nested=item->layout()){collect(nested,order);continue;}auto* widget=item->widget();if(!widget)continue;
    if(widget->focusPolicy()&Qt::TabFocus)order.append(widget);
    if(widget->layout())collect(widget->layout(),order);
    else if(!qobject_cast<QAbstractSpinBox*>(widget)&&!qobject_cast<QComboBox*>(widget))for(auto* child:widget->findChildren<QWidget*>(Qt::FindDirectChildrenOnly))if(child->focusPolicy()&Qt::TabFocus)order.append(child);}};
  for(auto* box:{capture,output,textPage}){QList<QWidget*> order;collect(box,order);for(int i=1;i<order.size();++i)QWidget::setTabOrder(order[i-1],order[i]);}}
 refresh();refreshDiagnostics();refreshDestinationList();updateProviderVisibility_();refreshEffectiveLimits();fitRails();
}
const QList<SettingsWindow::DestinationType>& SettingsWindow::destinationTypes(){
 // #2088: one ordered list for Add destination, Storage service and the hidden provider selector.
 // Grouped by how the user thinks about the destination, and sorted alphabetically within each
 // group so a new provider slots into place by its group and label.
 static const QList<DestinationType> types=[]{
  // Public file hosts come after the user's own storage: hosts they don't control, kept secondary.
  const QStringList groupOrder{putgd::strings::settings::settings_window::object_storage(),putgd::strings::settings::settings_window::cloud_drives(),putgd::strings::settings::settings_window::file_servers(),putgd::strings::settings::settings_window::file_hosts(),putgd::strings::settings::settings_window::image_hosts(),{}};
  QList<DestinationType> list{
   {"s3",putgd::strings::settings::settings_window::amazon_s3_s3_compatible(),putgd::strings::settings::settings_window::s3_destination(),"addS3",putgd::strings::settings::settings_window::object_storage()},
   {"backblaze-b2","Backblaze B2","Backblaze B2","addBackblazeB2",putgd::strings::settings::settings_window::object_storage()},
   {r2::providerId,"Cloudflare R2","Cloudflare R2","addCloudflareR2",putgd::strings::settings::settings_window::object_storage()},
   {gcs::providerId,"Google Cloud Storage","Google Cloud Storage","addGoogleCloudStorage",putgd::strings::settings::settings_window::object_storage()},
   {dropbox::providerId,"Dropbox","Dropbox","addDropbox",putgd::strings::settings::settings_window::cloud_drives()},
   {gdrive::providerId,"Google Drive","Google Drive","addGoogleDrive",putgd::strings::settings::settings_window::cloud_drives()},
   {dav::nextcloudId,"Nextcloud","Nextcloud","addNextcloud",putgd::strings::settings::settings_window::cloud_drives()},
   {"proton-drive","Proton Drive","Proton Drive","addProtonDrive",putgd::strings::settings::settings_window::cloud_drives()},
   {SftpPanel::provider(),"SFTP","SFTP","addSftp",putgd::strings::settings::settings_window::file_servers()},
   {dav::webdavId,"WebDAV","WebDAV","addWebdav",putgd::strings::settings::settings_window::file_servers()},
   {uguu::providerId,"Uguu","Uguu","addUguu",putgd::strings::settings::settings_window::file_servers()},
   {catbox::catboxId,"Catbox","Catbox","addCatbox",putgd::strings::settings::settings_window::file_hosts()},
   {catbox::litterboxId,putgd::strings::settings::settings_window::litterbox_temporary(),"Litterbox","addLitterbox",putgd::strings::settings::settings_window::file_hosts()},
    {imgur::providerId,"Imgur","Imgur","addImgur",putgd::strings::settings::settings_window::image_hosts()},
   {CustomUploaderPanel::provider(),putgd::strings::settings::settings_window::http_destination_type(),putgd::strings::settings::settings_window::custom_uploader_default(),"addCustomUploader",{}},
  };
  const auto rank=[&](const QString& group){const auto i=groupOrder.indexOf(group);return i<0?groupOrder.size():i;};
  std::stable_sort(list.begin(),list.end(),[&](const DestinationType& a,const DestinationType& b){
   const auto ga=rank(a.group),gb=rank(b.group);
   return ga!=gb?ga<gb:a.label.compare(b.label,Qt::CaseInsensitive)<0;
  });
  return list;
 }();
 return types;
}
SettingsWindow::~SettingsWindow(){
 revealUpdates_=false;
 for(auto& wait:std::exchange(encryptWaits_,{}))wait.reply({"ui_view_closed",putgd::strings::settings::settings_window::settings_closed_before_encrypted_links(),{}},{});
 if(auto pending=std::exchange(encryptTestReply_,{}))pending({"ui_view_closed",putgd::strings::settings::settings_window::settings_closed_before_test_upload(),{}},{});
 for(auto* child:findChildren<QObject*>())disconnect(child,nullptr,this,nullptr);
 if(destinationPage_)for(auto* child:destinationPage_->findChildren<QObject*>())disconnect(child,nullptr,this,nullptr);
 disconnect(&settings_,nullptr,this,nullptr);
}
bool SettingsWindow::eventFilter(QObject* watched,QEvent* event){
 if(watched==destinationPage_&&event->type()==QEvent::Hide)resetCredentialSecretDisplay();
 // A destination opened before its page was on screen scrolls to its Endpoint problem now (#1676).
 if(watched==destinationPage_&&event->type()==QEvent::Show&&!loading_)showS3SettingsProblems();
 // #2118: Encrypted links asked for before the page was on screen is scrolled to now, once laid out.
 if(watched==destinationPage_&&event->type()==QEvent::Show){revealEncryptedLinks();revealOtherUploads();}
 if(watched==destinationPage_&&event->type()==QEvent::Hide)s3_["endpoint"]->setProperty("revealedFor",{});
 if(watched==destinationPage_&&(event->type()==QEvent::Resize||event->type()==QEvent::Show))fitRails();
 if(revealUpdates_&&(event->type()==QEvent::Move||event->type()==QEvent::Resize)&&watched==updatesCard_)revealUpdates();
 if(event->type()==QEvent::Hide&&watched==generalPage_&&!event->spontaneous())revealUpdates_=false;
 return RetainedWindow::eventFilter(watched,event);
}
void SettingsWindow::refreshMetadata(){if(configPath_)static_cast<Ui::ElidedLabel*>(configPath_)->setText(settings_.path());metadataText_=putgd::strings::settings::settings_window::configuration_metadata(settings_.path(),settings_.revision(),settings_.metadata()["observedRevision"].toString());
  // Paths and 64-digit revisions may break at a slash or every 16 digits, so a
  // narrow page wraps them instead of growing; the accessible name stays exact.
  static_cast<MetadataLabel*>(metadata_)->setExact(metadataText_);
  const auto accepted=settings_.revision(),observed=settings_.metadata()["observedRevision"].toString();const bool differs=accepted!=observed;
  for(const auto& key:QStringList{"accepted","observed"}){auto* value=static_cast<MetadataLabel*>(capabilities_->findChild<QLabel*>(key+"Revision"));value->setExact(key=="accepted"?accepted:observed);value->setVisible(differs);capabilities_->findChild<QLabel*>(key+"RevisionLabel")->setVisible(differs);}
}
void SettingsWindow::dirty(){if(loading_)return;dirty_=true;emit viewStateChanged();}
// #1675: Region feedback comes only from the shown destination's current Endpoint and Region,
// checked as the provider checks them, here and nowhere else: no save answer writes or restores
// it. It sets or clears the message under Region, in the footer and in the destination status.
void SettingsWindow::updateR2Feedback(){
 if(!r2AccountId_||!r2UnitStatus_)return;
 const bool r2=providerType_->currentData()==r2::providerId;
 const auto settings=r2?editedProfile()["settings"].toObject():QJsonObject{};
 const QList<QPair<QString,QWidget*>> fields{{"accountId",r2AccountId_},{"jurisdiction",r2Jurisdiction_},{"bucket",s3_["bucket"]},{"publicUrlBase",s3_["publicUrlBase"]}};
 QString problem;
 for(const auto& [key,control]:fields){
  const auto message=r2?r2::problem(settings,key):QString();if(problem.isEmpty())problem=message;
  // Only this check writes or clears these messages while the destination is Cloudflare R2.
  if(r2||control->property("r2Feedback").toBool())inlineError(control,message);control->setProperty("r2Feedback",r2&&!message.isEmpty());
 }
 // The line under Bucket: the queue holds Account ID, Jurisdiction and Bucket back, as one group, because
 // they aren't valid yet or were refused (#1704's record of what isn't saved).
 QString unitLine;
 if(r2){
  const auto shown=editedProfile();
  const auto reason=notSaved_.value(shown["id"].toString()+"|"+r2Group().join('+'));
  if(!reason.isEmpty())unitLine=localProblem(shown,r2Group()).isEmpty()?putgd::strings::settings::settings_window::r2_not_saved(reason):putgd::strings::settings::settings_window::account_id_jurisdiction_bucket_save();
 }
 r2UnitStatus_->setText(unitLine);r2UnitStatus_->setVisible(!unitLine.isEmpty());
 if(problem.isEmpty()&&!unitLine.isEmpty())problem=unitLine;
 if(conflict_)return;
 for(auto* label:{status_,destinationStatus_}){if(!label)continue;
  if(!problem.isEmpty()){plain(label);label->setProperty("errorCode",QStringLiteral("s3_settings_invalid"));label->setProperty("errorField",QStringLiteral("r2"));label->setToolTip(QStringLiteral("s3_settings_invalid"));Ui::feedback(label,problem,true);}
  else if(label->property("errorField").toString()=="r2"){label->setProperty("errorField",QString{});Ui::feedback(plain(label),{});}
 }
}
bool SettingsWindow::updateRegionFeedback(bool clearOnly){
 // #1676: Endpoint feedback comes from the same check of the shown destination, never from an answer.
 const bool s3=providerType_->currentData()=="s3";
 const auto problem=s3&&!s3CloudflareR2Endpoint(s3_["endpoint"]->text())?s3RegionProblem(s3_["region"]->text(),s3_["endpoint"]->text()):QString();
 const auto endpointProblem=s3?s3EndpointProblem(s3_["endpoint"]->text(),true):QString();
 // The Endpoint message quotes what was typed: shown as text, never as markup.
 if(auto* label=errors_.value(s3_["endpoint"]))label->setTextFormat(Qt::PlainText);
 if(clearOnly){if(problem.isEmpty())inlineError(s3_["region"],{});if(endpointProblem.isEmpty())inlineError(s3_["endpoint"],{});
  for(auto* label:{status_,destinationStatus_})if(label){const auto field=label->property("errorField").toString();if((field=="region"&&problem.isEmpty())||(field=="endpoint"&&endpointProblem.isEmpty())){label->setProperty("errorField",QString{});Ui::feedback(plain(label),{});}}
  if(!problem.isEmpty()||!endpointProblem.isEmpty())return false;}
 inlineError(s3_["region"],problem);inlineError(s3_["endpoint"],endpointProblem);
 if(conflict_)return true;
 const auto message=problem.isEmpty()?endpointProblem:problem;const QString field=problem.isEmpty()?"endpoint":"region";
 for(auto* label:{status_,destinationStatus_}){if(!label)continue;
  if(!message.isEmpty()){plain(label);label->setTextFormat(Qt::PlainText);label->setProperty("errorCode",QStringLiteral("s3_settings_invalid"));label->setProperty("errorField",field);label->setToolTip(QStringLiteral("s3_settings_invalid"));Ui::feedback(label,message,true);}
  else if(QStringList{"region","endpoint"}.contains(label->property("errorField").toString())){label->setProperty("errorField",QString{});Ui::feedback(plain(label),{});}
 }
 return true;
}
// #1675: the refused-file line follows the configuration's validation state alone. #2803: it says a
// refused file is copied before a save replaces it, then where that copy is.
void SettingsWindow::showFileError(){
 const auto error=settings_.metadata()["validation"].toObject()["error"].toObject();const auto code=error["code"].toString();const bool refused=!code.isEmpty()&&code!="config_missing";
 if(const auto older=settings_.metadata()["olderVersionCopy"].toString();olderVersionCopy_){
  const auto line=older.isEmpty()?QString():putgd::strings::settings::settings_window::older_version_copy(older);
  static_cast<MetadataLabel*>(olderVersionCopy_)->setExact(line);updatesForm_->setRowVisible(olderVersionCopy_,!line.isEmpty());
 }
 const auto copy=settings_.metadata()["unreadableCopy"].toString();QString text;
 if(refused){
  text=putgd::strings::settings::settings_window::config_load_failed(error["message"].toString());
  // A file put.gd can't open or that is over the limit is never replaced.
  if(code!="config_unreadable"&&code!="config_too_large")text=putgd::strings::settings::notice::followed_by(text,putgd::strings::settings::settings_window::config_copied_before_saving());
 }else if(!copy.isEmpty())text=putgd::strings::settings::settings_window::config_copy_kept(copy);
 for(auto* line:{fileError_,destinationFileError_})if(line){
  static_cast<MetadataLabel*>(line)->setExact(text);Ui::role(line,refused?"error":"secondary");
  line->setToolTip(refused?code:QString());line->setVisible(!text.isEmpty());
 }
}
bool SettingsWindow::formOwnsFeedback(QWidget* control)const{
 // Cloudflare R2's fields are the form's too (#1699): updateR2Feedback() alone writes their messages.
 const bool r2=providerType_->currentData()==r2::providerId&&(control==r2AccountId_||control==r2Jurisdiction_||control==s3_.value("bucket")||control==s3_.value("publicUrlBase"));
 return control&&(r2||control==s3_.value("region")||control==s3_.value("endpoint"));}
void SettingsWindow::status(const Error& error){
 // A save or test answer about a Cloudflare R2 field doesn't decide what the form shows (updateR2Feedback).
 if(error.code=="s3_settings_invalid"&&providerType_->currentData()==r2::providerId&&QStringList{"accountId","jurisdiction","bucket","publicUrlBase"}.contains(error.details["field"].toString())){updateR2Feedback();return;}
 // A save or test answer about Region or Endpoint shows nothing: the form's own check, after typing pauses,
 // is the only thing that publishes Region feedback (updateRegionFeedback).
 // It still ends whatever the footer was showing, such as "Testing upload, link and cleanup…".
 if(error.code=="s3_settings_invalid"&&QStringList{"region","endpoint"}.contains(error.details["field"].toString())){
  for(auto* label:{status_,destinationStatus_}){if(!label)continue;
   // Marked with its field, so the form's own check clears it once the field is fixed or another destination shows.
   if(label->property("setupProgress").toBool()){plain(label);label->setProperty("errorCode",error.code);label->setProperty("errorField",error.details["field"].toString());Ui::feedback(label,error.message,true);}
   else if(!QStringList{"region","endpoint"}.contains(label->property("errorField").toString()))Ui::feedback(plain(label),{});}
  return;}
 auto e=error;
 if(e.code=="s3_settings_invalid"&&providerType_->currentData()=="s3"){
  const auto bucket=s3_["bucket"]->text();QString reason;
  if(bucket.isEmpty())reason=putgd::strings::settings::settings_window::enter_bucket_name();
  else if(bucket.contains('/')||bucket.contains(':')||bucket.contains(' '))reason=putgd::strings::settings::settings_window::bucket_name_only();
  else if(bucket.toUtf8().size()<3||bucket.toUtf8().size()>63)reason=putgd::strings::settings::settings_window::bucket_length();
  if(!reason.isEmpty()){e.message=putgd::strings::settings::settings_window::invalid_s3_settings(reason);inlineError(s3_["bucket"],reason);}
  // #1675, #1676: a refused Region or Endpoint is shown at that field.
  else if(const auto field=e.details["field"].toString();s3_.contains(field))inlineError(s3_[field],e.message);
 }
 // People read the message; the code and path go to the tooltip, the
 // accessible description and errorCode, for a report or an agent.
 const auto detail=e?(e.code+(e.details["path"].toString().isEmpty()?QString{}:" · "+e.details["path"].toString())):QString{};
 for(auto* label:{status_,destinationStatus_}){if(!label)continue;label->setProperty("setupProgress",{});label->setProperty("errorCode",e?e.code:QString{});label->setProperty("errorField",e?e.details["field"].toString():QString{});label->setToolTip(detail);label->setAccessibleDescription(detail);}
 if(destinationStatus_)Ui::feedback(destinationStatus_,e.message,bool(e));
 if(e.code=="config_missing"&&settings_.revision().isEmpty()){Ui::feedback(status_,QString{});if(destinationStatus_)Ui::feedback(destinationStatus_,QString{});placeConflictBanners();return;}
 if(settingsReceipt_){
  Ui::feedback(status_,e.message,bool(e));
  Ui::feedback(settingsReceipt_,{});
  Ui::feedback(destinationReceipt_,{});
 }else Ui::feedback(status_,e?e.message:putgd::strings::settings::settings_window::done(),bool(e));
 placeConflictBanners();
}
// The adapter's reason a capture kind is unavailable, or empty while it is available or unreported (#1295).
static QString captureGap(const QJsonValue& value){const auto status=value.toObject();if(!value.isObject()||status["available"].toBool(true))return {};const auto error=status["error"];const auto message=error.isObject()?error.toObject()["message"].toString():error.toString();return message.isEmpty()?putgd::strings::settings::settings_window::desktop_doesnt_provide_it():message;}
// #1364: the inputs to choose from and whether this desktop can highlight clicks.
// Both are asked of the resident; neither opens a device.
void SettingsWindow::showEvent(QShowEvent* event){RetainedWindow::showEvent(event);refreshRecordingInputs(true);if(tabs_->currentIndex()==pageIndex("Advanced"))previewRequest({{"action","status"}});}
void SettingsWindow::refreshRecordingInputs(bool force){
 // Every status change comes through here. The sound server is asked only while this page can show
 // the answer and not more often than every ten seconds: each ask runs the recording helper once.
 if(!isVisible())return;
 if(!force&&recordingInputsAsked_.isValid()&&recordingInputsAsked_.elapsed()<recordingInputsEveryMs)return;
 recordingInputsAsked_.start();
 const QString device=recordingMicrophone_->currentData().toString();
 QJsonObject params;if(!device.isEmpty())params["device"]=device;
 settings_.request("recording.microphones",params,this,[g=QPointer<SettingsWindow>(this)](Error error,QJsonObject microphones){if(g&&!error)g->showRecordingMicrophones(microphones);});
 // What the desktop offers for click highlights does not change while Settings is open; its capability
 // answer also asks the sound server, so it is fetched once.
 if(std::exchange(clickHighlightsAsked_,true))return;
 settings_.request("recording.capabilities",{},this,[g=QPointer<SettingsWindow>(this)](Error error,QJsonObject capabilities){if(!g)return;if(error){g->clickHighlightsAsked_=false;return;}g->showClickHighlights(capabilities["clickHighlights"].toObject());});
}
void SettingsWindow::showRecordingMicrophones(const QJsonObject& microphones){
 const QString chosen=recordingMicrophone_->currentData().toString();
 // The same devices as last time (and the choice still among them): the list stays as it is, open or not.
 if(const auto devices=microphones["devices"].toArray();!std::exchange(recordingDevicesShown_,true)||devices!=recordingDevices_||recordingMicrophone_->findData(chosen)<0){
  recordingDevices_=devices;
  const bool wasLoading=std::exchange(loading_,true);
  recordingMicrophone_->clear();recordingMicrophone_->addItem(putgd::strings::settings::settings_window::system_default_choice(),QString());
  bool listed=chosen.isEmpty();
  for(const auto& value:devices){const auto device=value.toObject();const auto id=device["id"].toString();if(id.isEmpty())continue;recordingMicrophone_->addItem(device["label"].toString(id),id);recordingMicrophone_->setItemData(recordingMicrophone_->count()-1,id,Qt::ToolTipRole);listed=listed||id==chosen;}
  if(!listed)recordingMicrophone_->addItem(putgd::strings::settings::settings_window::microphone_not_connected(chosen),chosen);
  recordingMicrophone_->setCurrentIndex(std::max(0,recordingMicrophone_->findData(chosen)));
  loading_=wasLoading;
 }
 // What the bar's toggle would do right now with this choice.
 const bool available=microphones["available"].toBool();
 recordingMicrophoneStatus_->setText(available?putgd::strings::settings::settings_window::records_from(microphones["device"].toObject()["label"].toString()):putgd::strings::settings::settings_window::no_microphone(microphones["message"].toString(putgd::strings::settings::settings_window::no_input_device_was_found())));
 recordingMicrophoneStatus_->setProperty("microphoneAvailable",available);
 recordingMicrophoneStatus_->show();
}
void SettingsWindow::showClickHighlights(const QJsonObject& capability){
 const bool available=capability["available"].toBool();
 const QString route=capability["route"].toString();
 const QString how=route=="kwin-mouseclick-effect"?putgd::strings::settings::settings_window::drawn_by_kwins_mouse_click():route=="x11-xinput2"?putgd::strings::settings::settings_window::drawn_by_put_gd_from():route=="gnome-shell-extension"?putgd::strings::settings::settings_window::gnome_click_source():route=="hyprland-mouse-binds"?putgd::strings::settings::settings_window::hyprland_click_source():route=="labwc-mouse-binds"?putgd::strings::settings::settings_window::labwc_click_source():putgd::strings::settings::settings_window::drawn_by_put_gd();
 QString text=available?putgd::strings::settings::settings_window::available_how(how):putgd::strings::settings::settings_window::unavailable_why(capability["message"].toString(putgd::strings::settings::settings_window::desktop_reports_no_pointer_clicks()));
 // A kind of recording this desktop leaves out is named here with the adapter's reason, not left to be found at Record.
 const auto targets=capability["targets"].toArray();
 if(available&&!targets.isEmpty()&&!targets.contains("window"))text+=QLatin1Char('\n')+putgd::strings::settings::settings_window::not_in_window_recordings(capability["targetReasons"].toObject()["window"].toString(putgd::strings::settings::settings_window::desktop_gives_no_clicks_a()));
 if(auto* value=capabilities_->findChild<QLabel*>("desktopSupportClickHighlights")){value->setText(text);value->show();if(auto* label=capabilities_->findChild<QLabel*>("desktopSupportClickHighlightsLabel"))label->show();}
 recordingClicks_->setEnabled(available||recordingClicks_->isChecked());
 recordingClicksStatus_->setText(available?QString{}:putgd::strings::settings::settings_window::not_available_desktop(capability["message"].toString(putgd::strings::settings::settings_window::it_reports_no_pointer_clicks())));
 recordingClicksStatus_->setVisible(!available);
 recordingClicks_->setProperty("clickHighlightsAvailable",available);
}
bool SettingsWindow::usesPaddle() const{
 if(!textEngine_)return false;
 const auto engine=textEngine_->currentData().toString();
 return engine==QLatin1String("paddle")||(engine.isEmpty()&&textCapabilities_.value("paddle").toObject()["available"].toBool());
}
void SettingsWindow::showTextLanguages(){
 if(textLanguages_.isEmpty())return;
 textCapabilities_=settings_.diagnostics()["capabilities"].toObject()["text"].toObject();
 QList<textjob::Language> installed;for(const auto& value:textCapabilities_.value("languages").toArray()){const auto language=value.toObject();installed.append({language["id"].toString(),language["kind"].toString(),{},language["bytes"].toInteger()});}
 const bool isPaddle=usesPaddle();
 QStringList paddleLanguages;
 if(isPaddle){
  const auto packLangs=textCapabilities_.value("paddle").toObject()["pack"].toObject()["languages"].toArray();
  if(!packLangs.isEmpty()){
   for(const auto& entry:packLangs)if(entry.isString())paddleLanguages.append(entry.toString());
  }else{
   paddleLanguages=paddleModel::defaultPack().languages;
  }
  paddleLanguages.removeDuplicates();
  std::sort(paddleLanguages.begin(),paddleLanguages.end());
 }
 const QString locale=localeOverride_.isEmpty()?textjob::systemLocaleName():localeOverride_;
 // "German (deu)"; the identifier alone when Qt does not know the code.
 const auto name=[](const QString& id){const auto language=QLocale::codeToLanguage(id.section('_',0,0));return language==QLocale::AnyLanguage||language==QLocale::C?id:QLocale::languageToString(language)+" ("+id+")";};
 const auto listed=[&](const QString& id){
  if(isPaddle)return paddleLanguages.contains(id);
  return std::any_of(installed.begin(),installed.end(),[&](const textjob::Language& language){return language.id==id;});
 };
 QStringList automatic;
 if(isPaddle){
  // PaddleOCR covers English, Simplified Chinese, and Latin-script languages;
  // never claim Automatic covers an uncovered script (Sol S5).
  const auto autoLang=textjob::paddleAutomaticLanguages(locale);
  if(autoLang.uncoveredLocale)automatic<<name(QStringLiteral("eng"));
  else for(const auto& id:autoLang.languages)automatic<<name(id);
 }else{
  for(const auto& id:textjob::defaultLanguages({},locale,installed))automatic<<name(id);
 }
 QStringList saved;
 if(loading_)saved=Settings::fromValidated(draft_).textRecognitionLanguages;
 else for(auto* combo:std::as_const(textLanguages_))saved.append(combo->currentData().toString());
 QStringList missing;
 for(qsizetype i=0;i<textLanguages_.size();++i){
  auto* combo=textLanguages_[i];const QSignalBlocker block(combo);combo->clear();
  combo->addItem(i==0?putgd::strings::settings::settings_window::automatic_languages(std::accumulate(std::next(automatic.cbegin(),qMin<qsizetype>(1,automatic.size())),automatic.cend(),automatic.value(0),[](const QString& first,const QString& next){return putgd::strings::settings::settings_window::then_list(first,next);})):putgd::strings::settings::settings_window::none(),QString());
  if(isPaddle){
   for(const auto& id:std::as_const(paddleLanguages))combo->addItem(name(id),id);
  }else{
   for(const auto& language:std::as_const(installed))combo->addItem(name(language.id),language.id);
  }
  // A saved language not available in the selected engine stays chosen, and says so.
  const auto chosen=saved.value(i);
  if(!chosen.isEmpty()&&!listed(chosen)){
   combo->addItem(isPaddle?putgd::strings::settings::settings_window::language_not_covered(name(chosen)):putgd::strings::settings::settings_window::language_not_installed(name(chosen)),chosen);
   missing<<name(chosen);
  }
  combo->setCurrentIndex(qMax(0,combo->findData(chosen)));combo->setEnabled(i==0||!saved.value(0).isEmpty());
 }
 const auto tesseractCaps=textCapabilities_.value("tesseract").toObject();
 const bool unavailable=!tesseractCaps.isEmpty()?!tesseractCaps["available"].toBool():(textCapabilities_.contains("available")&&!textCapabilities_.value("available").toBool());
 const QString unavailableMessage=!tesseractCaps.isEmpty()?tesseractCaps["error"].toObject()["message"].toString():textCapabilities_.value("error").toObject()["message"].toString();
 const QString baseErrorCode=textCapabilities_.value("error").toObject()["code"].toString();
 const bool commonFailure=baseErrorCode==QLatin1String("text_helper_missing")||baseErrorCode==QLatin1String("helper_sandbox_unavailable");
 if(isPaddle){
  textRecognitionStatus_->setVisible(commonFailure);
  if(commonFailure)textRecognitionStatus_->setText(putgd::strings::settings::settings_window::recognition_unavailable(textCapabilities_.value("error").toObject()["message"].toString()));
 }else{
  textRecognitionStatus_->setVisible(true);
  textRecognitionStatus_->setText(unavailable?putgd::strings::settings::settings_window::recognition_unavailable(unavailableMessage)
   :!missing.isEmpty()?(missing.size()==1?putgd::strings::settings::settings_window::language_data_missing(missing.first()):putgd::strings::settings::settings_window::languages_data_missing(putgd::strings::list(missing,putgd::strings::Conjunction::None)))
   :putgd::strings::settings::settings_window::more_languages());
 }
 textRecognitionStatus_->setProperty("textRecognitionUnavailable",unavailable);
 showTextEngineStatus();
 showSensitiveCheck();
}
void SettingsWindow::showTextEngineStatus(){
 if(!textForm_||!textEngine_||!paddleModelRow_)return;
 const bool isPaddle=textEngine_->currentData()!=QLatin1String("tesseract");
 const auto paddle=textCapabilities_.value("paddle").toObject();
 const auto ort=paddle["ort"].toObject();
 const auto model=paddle["model"].toObject();
 const auto download=paddle["download"].toObject();
 const auto pack=paddle["pack"].toObject();
 const bool running=download["running"].toBool();
 const bool showRow=isPaddle||running||paddleDownloadStarting_;
 textForm_->setRowVisible(paddleModelRow_,showRow);
 if(!showRow)return;

 const auto& defaultPack=paddleModel::defaultPack();
 const qint64 totalBytes=qint64(pack["totalBytes"].toDouble(model["totalBytes"].toDouble(double(defaultPack.totalBytes()))));
 const QString sizeLabel=ByteSize::fileSummary(totalBytes);
 const QString packName=pack["name"].toString(defaultPack.name);
 const bool ortKnown=paddle.contains("ort");
 const bool ortAvailable=!ortKnown||ort["available"].toBool();
 const QString modelState=model["state"].toString(QStringLiteral("missing"));
 const bool installed=model["installed"].toBool();
 const QString dlState=download["state"].toString(QStringLiteral("idle"));

 const bool hasRemovableDir=model["directoryExists"].toBool()||modelState==QLatin1String("corrupt");
 const bool bundled=paddle["bundled"].toBool();
 paddleModelAction_->setVisible(!bundled||running||paddleDownloadStarting_);
 const bool canDeleteForRecovery=!running&&!paddleDownloadStarting_&&(!installed||bundled)&&modelState!=QLatin1String("unsafe")&&hasRemovableDir;
 if(paddleModelDelete_){
  if(bundled){
   paddleModelDelete_->setText(putgd::strings::settings::settings_window::delete_user_copy());
   paddleModelDelete_->setAccessibleName(paddleModelDelete_->text());
   paddleModelDelete_->setToolTip(putgd::strings::settings::settings_window::remove_the_downloaded_paddleocr_model());
  }else{
   paddleModelDelete_->setText(putgd::strings::settings::settings_window::model());
   paddleModelDelete_->setAccessibleName(putgd::strings::settings::settings_window::damaged_paddleocr_model());
   paddleModelDelete_->setToolTip(putgd::strings::settings::settings_window::remove_the_incomplete_damaged_paddleocr());
  }
  paddleModelDelete_->setVisible(canDeleteForRecovery);
  paddleModelDelete_->setEnabled(canDeleteForRecovery);
 }
 if(paddleDownloadStarting_&&!running){
  paddleModelStatus_->setText(putgd::strings::settings::settings_window::starting_download());
  paddleModelProgress_->setRange(0,0);
  paddleModelProgress_->show();
  paddleModelAction_->setIcon(Ui::icon("download"));
  paddleModelAction_->setText(putgd::strings::settings::settings_window::download_model());
  paddleModelAction_->setEnabled(false);
 }else if(running){
  const qint64 bytes=qint64(download["bytes"].toDouble());
  const qint64 dlTotal=qint64(download["total"].toDouble(double(totalBytes)));
  const QString phase=download["phase"].toString();
  if(phase==QLatin1String("verifying")){
   paddleModelStatus_->setText(putgd::strings::settings::settings_window::verifying_sha_256_checksums());
   paddleModelProgress_->setRange(0,0);
  }else if(dlTotal>0&&bytes>0){
   paddleModelStatus_->setText(putgd::strings::settings::settings_window::downloading_pack_name_bytes_of(packName, ByteSize::fileSummary(bytes), ByteSize::fileSummary(dlTotal)));
   paddleModelProgress_->setRange(0,1000);
   paddleModelProgress_->setValue(int(qBound(qint64(0),bytes*1000/dlTotal,qint64(1000))));
  }else{
   paddleModelStatus_->setText(putgd::strings::settings::settings_window::downloading_pack_name(packName));
   paddleModelProgress_->setRange(0,0);
  }
  paddleModelProgress_->show();
  paddleModelAction_->setIcon(QIcon());
  paddleModelAction_->setText(putgd::strings::settings::settings_window::cancel());
  paddleModelAction_->setAccessibleName(putgd::strings::settings::settings_window::cancel_paddleocr_model_download());
  Ui::role(paddleModelAction_,"quiet");
  paddleModelAction_->setEnabled(true);
  paddleModelAction_->setToolTip(QString());
 }else{
  paddleModelProgress_->hide();
  if(bundled){
   paddleModelStatus_->setText(putgd::strings::settings::settings_window::included_model(packName,sizeLabel));
  }else if(installed&&ortAvailable){
   paddleModelStatus_->setText(putgd::strings::settings::settings_window::ready_pack_name_size_label(packName, sizeLabel));
   paddleModelAction_->setIcon(Ui::icon("remove"));
   paddleModelAction_->setText(putgd::strings::settings::settings_window::model());
   paddleModelAction_->setAccessibleName(putgd::strings::settings::settings_window::paddleocr_model());
   Ui::role(paddleModelAction_,"quiet");
   paddleModelAction_->setEnabled(true);
   paddleModelAction_->setToolTip(putgd::strings::settings::settings_window::remove_the_downloaded_paddleocr_model());
  }else if(installed&&!ortAvailable){
   paddleModelStatus_->setText(putgd::strings::settings::settings_window::downloaded_pack_name_size_label(packName, sizeLabel));
   paddleModelAction_->setIcon(Ui::icon("remove"));
   paddleModelAction_->setText(putgd::strings::settings::settings_window::model());
   paddleModelAction_->setAccessibleName(putgd::strings::settings::settings_window::paddleocr_model());
   Ui::role(paddleModelAction_,"quiet");
   paddleModelAction_->setEnabled(true);
   paddleModelAction_->setToolTip(putgd::strings::settings::settings_window::remove_the_downloaded_paddleocr_model());
  }else{
   const QString modelError=model["error"].toString();
   if(modelState==QLatin1String("corrupt")&&modelError==QLatin1String("outdated_pack"))paddleModelStatus_->setText(putgd::strings::settings::settings_window::update_available_pack_name_size(packName, sizeLabel));
   else if(modelState==QLatin1String("corrupt"))paddleModelStatus_->setText(putgd::strings::settings::settings_window::model_files_are_incomplete_damaged(sizeLabel));
   else if(modelState==QLatin1String("unsafe"))paddleModelStatus_->setText(putgd::strings::settings::settings_window::model_unsafe());
   else paddleModelStatus_->setText(putgd::strings::settings::settings_window::not_downloaded_pack_name_size(packName, sizeLabel));
   paddleModelAction_->setIcon(Ui::icon("download"));
   paddleModelAction_->setText(putgd::strings::settings::settings_window::download_model());
   paddleModelAction_->setAccessibleName(putgd::strings::settings::settings_window::download_paddleocr_model());
   Ui::role(paddleModelAction_,"primary");
   const bool canDownload=ortAvailable&&modelState!=QLatin1String("unsafe");
   paddleModelAction_->setEnabled(canDownload);
   paddleModelAction_->setToolTip(canDownload?putgd::strings::settings::settings_window::model_pack_download(packName):putgd::strings::settings::settings_window::onnx_runtime_must_be_installed());
  }
 }

 QStringList warnings;
 if(!paddleTransientNotice_.isEmpty())warnings.append(paddleTransientNotice_);
 if(textEngine_->currentData().toString().isEmpty()&&!paddle["available"].toBool()&&textCapabilities_.value("tesseract").toObject()["available"].toBool())
  warnings.append(putgd::strings::settings::settings_window::using_tesseract());
 if(!ortAvailable){
  warnings.append(putgd::strings::settings::settings_window::ort_missing(ort["hint"].toString(putgd::strings::settings::settings_window::install_libonnxruntime1_21_debian_libonnxruntime1())));
 }else if(!bundled&&modelState==QLatin1String("unsafe")){
  warnings.append(putgd::strings::settings::settings_window::model_symlink(paddleModel::displayDirectory()));
 }else if(dlState==QLatin1String("failed")&&!download["error"].toObject()["message"].toString().isEmpty()){
  warnings.append(putgd::strings::settings::settings_window::download_failed(download["error"].toObject()["message"].toString()));
 }
 const QString warning=warnings.join(QLatin1Char('\n'));
 paddleModelWarning_->setText(warning);
 paddleModelWarning_->setVisible(!warning.isEmpty());

 QSet<QString> coveredLanguages;
 const auto packLangs=pack["languages"].toArray();
 if(!packLangs.isEmpty()){
  for(const auto& entry:packLangs)if(entry.isString())coveredLanguages.insert(entry.toString());
 }else{
  for(const auto& id:defaultPack.languages)coveredLanguages.insert(id);
 }
 const bool automaticMode=textLanguages_.isEmpty()||textLanguages_.first()->currentData().toString().isEmpty();
 QStringList uncovered;
 if(!automaticMode){
  for(auto* combo:std::as_const(textLanguages_)){
   const QString id=combo->currentData().toString();
   if(!id.isEmpty()&&!coveredLanguages.contains(id)){
    const auto language=QLocale::codeToLanguage(id.section('_',0,0));
    uncovered.append(language==QLocale::AnyLanguage||language==QLocale::C?id:(QLocale::languageToString(language)+QStringLiteral(" (")+id+QLatin1Char(')')));
   }
  }
 }
 if(usesPaddle()&&!uncovered.isEmpty()){
  paddleLanguageNote_->setText(putgd::strings::settings::settings_window::paddle_covers(packName,putgd::strings::list(uncovered,putgd::strings::Conjunction::None)));
  paddleLanguageNote_->show();
 }else if(usesPaddle()&&automaticMode){
  const QString locale=localeOverride_.isEmpty()?textjob::systemLocaleName():localeOverride_;
  const auto autoLang=textjob::paddleAutomaticLanguages(locale);
  if(autoLang.uncoveredLocale){
   paddleLanguageNote_->setText(putgd::strings::settings::settings_window::paddle_languages(packName, autoLang.uncoveredLabel));
   paddleLanguageNote_->show();
  }else{
   paddleLanguageNote_->clear();
   paddleLanguageNote_->hide();
  }
 }else{
  paddleLanguageNote_->clear();
  paddleLanguageNote_->hide();
 }
}
// #1893: the controls from styleDraft_. The Look names the preset the draft matches, or Custom, which
// also shows the backdrop rows (Custom stays chosen while it is being edited).
void SettingsWindow::syncCaptureStyle(){
 if(!styleEnabled_)return;
 const QScopedValueRollback quiet(loading_,true);
 const auto& style=styleDraft_;const auto preset=style.presetId();
 if(preset=="custom")styleCustom_=true;
 styleEnabled_->setChecked(style.enabled);
 styleLook_->setCurrentIndex(styleLook_->findData(styleCustom_?QStringLiteral("custom"):preset));
 styleBackdrop_->setCurrentIndex(styleBackdrop_->findData(style.backdrop));
 stylePadding_->setCurrentIndex(stylePadding_->findData(style.padding));
 styleCorners_->setChecked(style.corners);styleShadow_->setChecked(style.shadow);
 const auto swatch=[](QToolButton* button,const QString& color){
  QPixmap chip(Ui::scaled(16),Ui::scaled(16));chip.fill(QColor(color));button->setIcon(QIcon(chip));button->setText(color);button->setToolTip(putgd::strings::settings::settings_window::choose_color(color));
 };
 swatch(styleColor_,style.color);swatch(styleColorEnd_,style.colorEnd);
 styleColorEnd_->setVisible(style.backdrop=="gradient");
 stylePictureName_->setText(style.picture.isEmpty()?putgd::strings::settings::settings_window::no_picture_chosen():QFileInfo(style.picture).fileName());stylePictureName_->setToolTip(style.picture);
 for(auto* row:std::as_const(styleRows_))row->setVisible(style.enabled);
 for(auto* row:std::as_const(styleCustomRows_))row->setVisible(style.enabled&&styleCustom_);
 styleColorsRow_->setVisible(style.enabled&&styleCustom_&&(style.backdrop=="color"||style.backdrop=="gradient"));
 stylePictureRow_->setVisible(style.enabled&&styleCustom_&&style.backdrop=="picture");
 if(style.enabled)renderStylePreview();
}
void SettingsWindow::editCaptureStyle(const std::function<void(CaptureStyle&)>& change){
 auto style=styleDraft_;change(style);
 if(style==styleDraft_){syncCaptureStyle();return;}
 styleDraft_=style;syncCaptureStyle();queueEdit(styleEnabled_);
}
void SettingsWindow::pickStyleColor(bool end){
 const auto chosen=Ui::chooseColor(QColor(end?styleDraft_.colorEnd:styleDraft_.color),this,end?putgd::strings::settings::settings_window::gradient_end_color_topic():putgd::strings::settings::settings_window::backdrop_color_topic());
 if(!chosen.isValid())return;
 editCaptureStyle([end,name=chosen.name()](CaptureStyle& style){(end?style.colorEnd:style.color)=name;});
}
// The chosen picture is decoded once, here, and kept as put.gd's own PNG in its data folder, named by
// its digest: the backdrop never depends on the user's original file, and the resident never decodes it.
void SettingsWindow::chooseStylePicture(){
 pictureChooser_->open({FileDialog::Mode::Open,putgd::strings::core::window::title(putgd::strings::settings::settings_window::choose_a_backdrop_picture_topic()),{},{},{{putgd::strings::settings::settings_window::images(),{"*.png","*.jpg","*.jpeg"}}}},[this](const FileDialog::Result& result){
  if(!result.chosen()){if(result.failed())stylePictureName_->setText(result.error);return;}
  const auto picture=style::loadPicture(result.path,QSize(style::maximumPictureEdge,style::maximumPictureEdge));
  if(picture.isNull()){stylePictureName_->setText(putgd::strings::settings::settings_window::couldnt_use_that_picture_choose());return;}
  QByteArray png;{QBuffer buffer(&png);buffer.open(QIODevice::WriteOnly);QImageWriter writer(&buffer,"png");if(!writer.write(picture))png.clear();}
  const auto folder=QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)+"/putgd/backdrops";
  const auto path=folder+"/"+QString::fromLatin1(QCryptographicHash::hash(png,QCryptographicHash::Sha256).toHex())+".png";
  QSaveFile file(path);
  if(png.isEmpty()||!QDir().mkpath(folder)||!file.open(QIODevice::WriteOnly)||file.write(png)!=png.size()||!putgd::commitSaved(file)){stylePictureName_->setText(putgd::strings::settings::settings_window::picture_save_failed());return;}
  QFile::setPermissions(path,QFile::ReadOwner|QFile::WriteOwner);
  styleCustom_=true;editCaptureStyle([path](CaptureStyle& style){style.backdrop="picture";style.picture=path;});
 });
}
QImage SettingsWindow::captureStyleSample(const CaptureStyle& requested){
 // A synthetic light window: a title bar with three dots and grey text bars, from the light theme's
 // tokens so the sample is the same in either scheme. Never a real capture.
 const auto& tone=Theme::palette(Theme::Scheme::Light);
 QImage sample(1200,750,QImage::Format_RGB32);
 {
  QPainter painter(&sample);painter.setRenderHint(QPainter::Antialiasing);painter.setPen(Qt::NoPen);
  painter.fillRect(sample.rect(),tone.bg);
  painter.fillRect(QRect(0,0,1200,72),tone.surfaceRaised);
  for(int index=0;index<3;++index){painter.setBrush(index==0?tone.accent:tone.textMuted);painter.drawEllipse(QPointF(40+index*36,36),11,11);}
  painter.setBrush(tone.surface);painter.drawPath(Ui::roundedPath(QRectF(48,120,300,580),14));
  for(int row=0;row<7;++row){painter.setBrush(tone.textMuted);painter.drawPath(Ui::roundedPath(QRectF(80,160+row*72,row%2?170:230,20),10));}
  for(int row=0;row<9;++row){painter.setBrush(row==0?tone.text:tone.textMuted);painter.drawPath(Ui::roundedPath(QRectF(400,140+row*60,row==0?420:(row%3==2?520:700),row==0?30:18),9));}
 }
 auto style=requested;style.enabled=true;
 const auto geometry=style.geometry(sample.size());
 const auto picture=style.backdrop=="picture"?style::loadPicture(style.picture,geometry.canvas):QImage();
 return style::render(sample,style,geometry,picture);
}
void SettingsWindow::renderStylePreview(){
 const auto styled=captureStyleSample(styleDraft_);if(styled.isNull()){stylePreview_->clear();return;}
 const qreal ratio=devicePixelRatioF();const QSize box=stylePreview_->size()*ratio;
 QPixmap shown(box);shown.setDevicePixelRatio(ratio);shown.fill(Qt::transparent);
 {
  QPainter painter(&shown);painter.setRenderHint(QPainter::SmoothPixmapTransform);
  const auto size=QSizeF(styled.size()).scaled(QSizeF(stylePreview_->size()),Qt::KeepAspectRatio);const QRectF target(QPointF(0,(stylePreview_->height()-size.height())/2),size);
  // A transparent backdrop shows as a checkerboard, as image viewers show transparency.
  if(styleDraft_.backdrop=="none"){const int cell=Ui::scaled(8);for(int y=0;y*cell<target.height();++y)for(int x=0;x*cell<target.width();++x)painter.fillRect(QRectF(target.left()+x*cell,target.top()+y*cell,cell,cell).intersected(target),(x+y)%2?QColor(200,200,200):QColor(240,240,240));}
  painter.drawImage(target,styled);
 }
 stylePreview_->setPixmap(shown);
 const auto example=styleDraft_.geometry(QSize(1920,1080));
 const auto sizeNotice=putgd::strings::settings::settings_window::capture_becomes(example.canvas.width(),example.canvas.height());
 styleSize_->setText(styleDraft_.backdrop=="picture"&&style::loadPicture(styleDraft_.picture,QSize(64,64)).isNull()
  ?strings::settings::notice::followed_by(sizeNotice,strings::settings::settings_window::picture_unreadable()):sizeNotice);
}
void SettingsWindow::showSensitiveCheck(){
 // Without text recognition there is nothing to check with; a saved choice stays as it was, and a
 // check left on can still be turned off. #2151: the four states (check × recognizer) say so in
 // one line inside the checkbox's row; the kinds show only while they can apply. Hiding resets
 // nothing: turning the check back on brings back the saved choices.
 const bool isPaddle=usesPaddle();
 bool unavailable=textCapabilities_.contains("available")&&!textCapabilities_.value("available").toBool();
 if(isPaddle&&textCapabilities_.contains("paddle"))unavailable=!textCapabilities_.value("paddle").toObject()["available"].toBool();
 else if(!isPaddle&&textCapabilities_.contains("tesseract"))unavailable=!textCapabilities_.value("tesseract").toObject()["available"].toBool();
 const QString baseErrorCode=textCapabilities_.value("error").toObject()["code"].toString();
 if(baseErrorCode==QLatin1String("text_helper_missing")||baseErrorCode==QLatin1String("helper_sandbox_unavailable"))unavailable=true;
 const bool on=sensitiveCheck_->isChecked();
 sensitiveCheck_->setEnabled(!unavailable||on);sensitiveCheck_->setToolTip({});
 if(sensitiveUnavailable_){
  // On, put.gd treats each check as one that couldn't finish and asks first (SensitivePrompt).
  sensitiveUnavailable_->setVisible(unavailable&&on);sensitiveCannotCheck_->setVisible(unavailable&&!on);
  sensitiveCheck_->setAccessibleDescription(sensitiveCheck_->property("settingDescription").toString()+(unavailable?" "+(on?sensitiveUnavailable_:sensitiveCannotCheck_)->text():QString()));
 }
 const bool kinds=on&&!unavailable;
 if(sensitiveForm_){
  const auto rowOf=[this](QWidget* widget){while(widget&&sensitiveForm_->indexOf(widget)<0)widget=widget->parentWidget();return widget;};
  if(auto* row=rowOf(sensitiveApplyRow_))sensitiveForm_->setRowVisible(row,kinds);
  for(auto* kind:std::as_const(sensitiveKinds_))if(auto* row=rowOf(kind))sensitiveForm_->setRowVisible(row,kinds);
 }
 for(auto* kind:std::as_const(sensitiveKinds_))kind->setEnabled(kinds);
 if(sensitiveApplyAll_)sensitiveApplyAll_->setEnabled(kinds);
}
void SettingsWindow::refreshDiagnostics(){
 refreshRecordingInputs();
 // The installed languages or the engine's state changed while Settings is open.
 if(!loading_&&settings_.diagnostics()["capabilities"].toObject()["text"].toObject()!=textCapabilities_)showTextLanguages();
 refreshLoggingStatus();refreshUpdateStatus();refreshCommandLineToolsStatus();const auto data=settings_.diagnostics();const auto source=data["capabilities"].toObject()["source"].toObject();const auto capture=source["capture"].toObject();const auto shortcuts=data.contains("shortcuts")?data["shortcuts"].toObject():source["shortcuts"].toObject();
 const auto availability=[](const QJsonValue& value){const auto state=value.isObject()?value.toObject().value("available"):value;return state.isBool()?QString(state.toBool()?putgd::strings::settings::settings_window::availability_ready():putgd::strings::settings::settings_window::availability_missing()):putgd::strings::settings::settings_window::not_reported();};
 const auto set=[this](const QString& key,const QString& value){capabilities_->findChild<QLabel*>("desktopSupport"+title(key))->setText(value);};
 const auto adapter=source["adapter"].toString();const QHash<QString,QString> adapters{{"gnome-wayland",putgd::strings::settings::settings_window::gnome_wayland()},{"kde-wayland",putgd::strings::settings::settings_window::kde_plasma_wayland()},{"budgie-wayland",putgd::strings::settings::settings_window::budgie_wayland()},{"wayland-data-control",putgd::strings::settings::settings_window::wayland_limited()},{"x11","X11"},{"x11-core","X11"},{"cinnamon-x11",putgd::strings::settings::settings_window::cinnamon_x11()},{"cinnamon-core-x11",putgd::strings::settings::settings_window::cinnamon_x11()},{"portal",putgd::strings::settings::settings_window::desktop_portal()}};set("integration",adapters.value(adapter,adapter.isEmpty()?putgd::strings::settings::settings_window::not_reported():adapter));for(const auto& action:QStringList{"region","window","desktop"})set(action,availability(capture.contains(action)?capture[action]:source[action]));QString shortcutState=availability(shortcuts);if(shortcuts["available"].toBool())for(const auto& binding:shortcuts["bindings"].toObject())if(binding.toObject()["state"]=="pending"){shortcutState=putgd::strings::settings::settings_window::waiting_confirmation();break;}set("shortcuts",shortcutState);set("tray",availability(data["trayAvailable"]));shortcuts_->setCommandReadiness(data["capabilities"].toObject());shortcuts_->setStatus(shortcuts);
 for(const auto& kind:QStringList{"window","desktop","monitor","delay"}){const auto reason=captureGap(capture.contains(kind)?capture[kind]:source[kind]);auto* label=capabilities_->findChild<QLabel*>("desktopSupport"+title(kind)+"GapLabel");auto* value=capabilities_->findChild<QLabel*>("desktopSupport"+title(kind)+"Gap");value->setText(reason.isEmpty()?QString{}:putgd::strings::settings::settings_window::unavailable_why(reason));label->setVisible(!reason.isEmpty());value->setVisible(!reason.isEmpty());}
}

void SettingsWindow::refresh(bool preserveDrafts){
 if(!preserveDrafts){serviceSwitched_.clear();r2BucketFrom_.clear();}
 if(preserveDrafts)rememberCredentialInputs();else{clearCredentialInputs();profileEditors_={};provisionalProfile_={};}
 autosaveBlocked_=false;restoredDraft_=false;restoredBase_={};for(auto* button:std::as_const(retryAutosave_))button->hide();reorderPending_=false;
 loading_=true;draft_=settings_.document().isEmpty()?Settings::defaults():settings_.document();baseDocument_=draft_;baseRevision_=settings_.revision();observed_=settings_.metadata()["observedRevision"].toString();dirty_=conflict_=false;refreshMetadata();
 Ui::feedback(plain(status_),{});plain(destinationStatus_);showConflictActions();
 // Destinations are created only by an explicit Add action. Keep the legacy
 // first-launch draft flag only for restoring an older UI checkpoint.
 initialProfile_=false;
 populate();for(auto* field:errors_.keys())inlineError(field,{});showS3SettingsProblems();refreshDestinationList();refreshCredentialHint();
}
void SettingsWindow::populate(){
 loading_=true;const auto profiles=draft_["profiles"].toArray();const auto actions=draft_["actions"].toObject();
 auto selected=profile_->currentData().toString();profileIndex_=-1;profile_->clear();for(auto p:profiles)profile_->addItem(p.toObject()["label"].toString(),p.toObject()["id"].toString());int selectedIndex=profile_->findData(selected);if(selectedIndex>=0)profile_->setCurrentIndex(selectedIndex);loadProfile();
 captureDefaultsEnabled_=draft_.contains("captureDefaults");captureRoutingEdited_=false;recordingRoutingEdited_=false;
 auto base=captureDefaultsEnabled_?draft_["captureDefaults"].toObject():Settings::effectiveAction(draft_,"region");
 for(const auto& name:Settings::presentationOrder()){
  const auto effective=Settings::effectiveAction(draft_,name);const auto raw=actions[name].toObject();
  bool inherit=name=="record"?!raw.contains("destination"):captureDefaultsEnabled_?raw["destination"]=="default":effective["destination"]==base["destination"]&&effective["profileId"]==base["profileId"]&&effective["publicationMode"].toString("default")==base["publicationMode"].toString("default");
  useCaptureDefault_[name]->setChecked(inherit);
  publicationModes_[name]->setCurrentIndex(publicationModes_[name]->findData(effective["publicationMode"].toString("default")));auto* c=actionProfiles_[name];c->clear();c->addItem(putgd::strings::settings::settings_window::no_destination(),QString{});for(auto p:profiles)c->addItem(p.toObject()["label"].toString(),p.toObject()["id"].toString());c->setCurrentIndex(c->findData(effective["destination"]=="local"?QString{}:effective["profileId"].toString()));
 }
 captureProfile_->setCurrentIndex(captureProfile_->findData(base["destination"]=="local"?QString{}:base["profileId"].toString()));captureSharing_->setCurrentIndex(captureSharing_->findData(base["publicationMode"].toString("default")));
 bool exceptions=false;for(auto* inherit:std::as_const(useCaptureDefault_))exceptions|=!inherit->isChecked();captureExceptions_->setChecked(exceptions);
 shortcuts_->setActions(actions);auto archive=draft_["archive"].toObject();root_->setText(archive["root"].toString());keep_->setChecked(archive["keepUploads"].toBool());for(auto it=folders_.begin();it!=folders_.end();++it)it.value()->setText(archive["folders"].toObject()[it.key()].toString());if(auto* toggle=findChild<QToolButton*>("categoryFoldersToggle")){bool overrides=false;for(auto* field:std::as_const(folders_))overrides|=!field->text().isEmpty();toggle->setChecked(overrides);}
 naming_->setCurrentIndex(naming_->findData(draft_["naming"].toObject()["mode"].toString()));const auto effective=Settings::fromValidated(draft_);const QHash<QString,QString> formats{{"fileTemplate",effective.fileTemplate},{"captureTemplate",effective.captureTemplate},{"imageTemplate",effective.imageTemplate},{"textTemplate",effective.textTemplate}};for(auto it=templates_.begin();it!=templates_.end();++it)it.value()->setText(formats.value(it.key()));collision_->setCurrentIndex(collision_->findData(draft_["naming"].toObject()["collisionPolicy"].toString()));randomStyle_->setCurrentIndex(randomStyle_->findData(effective.randomName.style));randomLength_->setValue(effective.randomName.length);randomUppercase_->setChecked(effective.randomName.uppercase);randomDigits_->setChecked(effective.randomName.digits);showRandomNameRows();auto prefs=draft_["preferences"].toObject();uploadClipboard_->setCurrentIndex(uploadClipboard_->findData(effective.uploadClipboardBehavior));linkFormat_->setCurrentIndex(linkFormat_->findData(effective.linkFormat));if(textEngine_){const QSignalBlocker block(textEngine_);textEngine_->setCurrentIndex(qMax(0,textEngine_->findData(draft_["preferences"].toObject()["textRecognitionEngine"].toString())));}showTextLanguages();{const auto joined=[](const QStringList& lines){return lines.join(QChar(0x0A));};quickRedactTerms_->setPlainText(joined(effective.quickRedactTerms));quickRedactPatterns_->setPlainText(joined(effective.quickRedactPatterns));}styleDraft_=effective.captureStyle;styleCustom_=styleDraft_.presetId()=="custom";syncCaptureStyle();sensitiveCheck_->setChecked(effective.sensitiveTextCheck);for(auto it=sensitiveKinds_.begin();it!=sensitiveKinds_.end();++it)it.value()->setCurrentIndex(it.value()->findData(effective.sensitiveTextCover.contains(it.key())?QStringLiteral("redact"):effective.sensitiveTextCategories.contains(it.key())?QStringLiteral("warn"):QStringLiteral("off")));showSensitiveCheck();keepThumbnails_->setChecked(effective.keepHistoryThumbnails);unlimitedPreviews_->setChecked(effective.previewCacheBytes>0&&draft_["retention"].toObject()["unlimitedPreviews"].toBool());historyPreviewQuality_->setCurrentIndex(historyPreviewQuality_->findData(effective.highResolutionPreviews?"high":"low"));
 if(mainCapture_)mainCapture_->setCurrentIndex(mainCapture_->findData(effective.mainCaptureAction));
 annotations_->load(effective.annotationDefaults);
 regionSelection_->setCurrentIndex(regionSelection_->findData(effective.regionSelectionMode));captureDelay_->setCurrentIndex(captureDelay_->findData(effective.captureDelaySeconds));captureDelayShortcuts_->setChecked(effective.captureDelayShortcuts);fileManagerFolders_->setCurrentIndex(fileManagerFolders_->findData(effective.fileManagerFolders));fileManagerMenu_->setChecked(effective.fileManagerMenu||!fileManagerMenu_->isEnabled());commandLineTools_->setChecked(effective.commandLineTools||!commandLineTools_->isEnabled());recordingFrameRate_->setCurrentIndex(recordingFrameRate_->findData(effective.recordingFrameRate));{int chosen=recordingMicrophone_->findData(effective.recordingMicrophoneDevice);if(chosen<0){recordingMicrophone_->addItem(putgd::strings::settings::settings_window::microphone_not_connected(effective.recordingMicrophoneDevice),effective.recordingMicrophoneDevice);chosen=recordingMicrophone_->count()-1;}recordingMicrophone_->setCurrentIndex(chosen);}scrollHeight_->setValue(effective.scrollCaptureMaxHeight);scrollFromTop_->setChecked(effective.scrollCaptureFromTop);scrollAutoScroll_->setChecked(effective.scrollCaptureAutoScroll);recordingClicks_->setChecked(effective.recordingClickHighlights);unhinged_->setChecked(effective.unhingedMode);appearance_->setCurrentIndex(appearance_->findData(effective.appearanceTheme));notifications_->setChecked(prefs["notifications"].toBool());login_->setChecked(prefs["launchAtLogin"].toBool());debugLogging_->setChecked(prefs["diagnostics"].toObject()["debugLogging"].toBool());unlockAtStartup_->setChecked(effective.unlockCredentialsAtStartup);checkUpdates_->setChecked(effective.checkForUpdates);sendVersionCount_->setChecked(effective.sendVersionCount);updateChannelSetting_=effective.updateChannel;updateChannelShown_.clear();showUpdateChannel();
 for(auto it=numbers_.begin();it!=numbers_.end();++it){QJsonValue value=draft_["limits"].toObject().contains(it.key())?draft_["limits"].toObject().value(it.key()):draft_["retention"].toObject().value(it.key());if(it.key()=="pendingImageBytes"&&value.isUndefined())value=effective.limits.pendingImageBytes;it.value()->setText(value.isNull()?QString{}:value.isString()?QStringLiteral("Auto"):ByteSize::exact(value.toInteger(),displayUnit(it.key())));}
 updateCaptureInheritance();loading_=false;updateResourceLimits();
}
void SettingsWindow::refreshEffectiveLimits(){
 settings_.request("settings.get",{},this,[this](Error error,QJsonObject data){if(error)return;effectiveLimits_=data["effectiveLimits"].toObject();updateLimitHints();});
}
// "No limit on this computer · keeps 4 GB free" below a field set to Auto: none of put.gd's own,
// with the free-disk reserve that bounds every import.
void SettingsWindow::updateResourceLimits(){
 if(!resourceLimitsToggle_||loading_)return;for(auto it=numbers_.begin();it!=numbers_.end();++it)if(!Settings::defaults()["retention"].toObject().contains(it.key())&&it.value()->property("invalid").toBool()){resourceLimitsToggle_->setChecked(true);break;}
}
void SettingsWindow::updateLimitHints(){
 const auto disk=effectiveLimits_["disk"].toObject();const auto reserve=disk["reserveBytes"].toInteger(-1);
 bool shared=true;const auto first=effectiveLimits_.value("maxFileBytes");shared=!first.isUndefined();for(const auto& key:Settings::artifactByteLimitKeys())shared&=numbers_.value(key)->text().trimmed().compare("auto",Qt::CaseInsensitive)==0&&effectiveLimits_.value(key)==first;
 {const QString size=first.isNull()?putgd::strings::settings::settings_window::auto_ceiling():first.isDouble()?ByteSize::summary(first.toInteger()):QString{};
  uploadReserveHint_->setText(!shared?QString{}:reserve>0?(size.isEmpty()?putgd::strings::settings::settings_window::keeps_free_after(ByteSize::summary(reserve)):putgd::strings::settings::settings_window::on_this_computer_keeps(size,ByteSize::summary(reserve))):size.isEmpty()?QString{}:putgd::strings::settings::settings_window::on_this_computer(size));}uploadReserveHint_->setVisible(!uploadReserveHint_->text().isEmpty());
 for(auto it=limitHints_.begin();it!=limitHints_.end();++it){
  const bool automatic=numbers_.value(it.key())->text().trimmed().compare("auto",Qt::CaseInsensitive)==0;const auto value=effectiveLimits_.value(it.key());
  QString text;
  if(automatic&&value.isNull())text=reserve>0?putgd::strings::settings::settings_window::on_this_computer_keeps(putgd::strings::settings::settings_window::auto_ceiling(),ByteSize::summary(reserve)):putgd::strings::settings::settings_window::on_this_computer(putgd::strings::settings::settings_window::auto_ceiling());
  else if(automatic&&value.isDouble())text=putgd::strings::settings::settings_window::on_this_computer(ByteSize::summary(value.toInteger()));
  it.value()->setText(text);it.value()->setVisible(!shared&&!text.isEmpty());
  it.value()->setToolTip(text.isEmpty()?QString{}:putgd::strings::settings::settings_window::auto_ceiling_tip(ByteSize::summary(qMax<qint64>(reserve,0))));
 }
}
void SettingsWindow::addS3Profile(const QString& defaultLabel,const QString& name,const QString& provider){
 flushTyping();storeProfile();draft_=candidate();auto profiles=draft_["profiles"].toArray();if(profiles.size()>=32){status({"profile_limit",putgd::strings::settings::settings_window::profile_limit(),{}});return;}
 bool accepted=false;// An agent names the destination itself (ui.r2Destination add); a person types it in the dialog.
 const auto destinationName=name.isEmpty()?Ui::askText(this,putgd::strings::settings::settings_window::add_destination_title(),putgd::strings::settings::settings_window::destination_name(),defaultLabel,putgd::strings::settings::settings_window::add_destination(),&accepted):(accepted=true,name.trimmed());if(!accepted||destinationName.isEmpty())return;
 QJsonObject restored=provisionalProfile_.value("profile").toObject();
 QString id=restored.value("id").toString();int number=1;
 // #1704: a new ID is one neither this window nor the file has, so a destination being removed
 // keeps its own and the new one is an add.
 const auto takenId=[&](const QString& candidateId){return acceptedHas(candidateId)||std::any_of(profiles.begin(),profiles.end(),[&](const QJsonValue& p){return p.toObject()["id"].toString()==candidateId;});};
 if(id.isEmpty()||takenId(id))do{auto slug=destinationName.toLower();static const QRegularExpression runOfOthers("[^a-z0-9]+");slug.replace(runOfOthers,"-");slug=slug.left(48);if(slug.isEmpty()||!slug[0].isLetterOrNumber())slug="destination";id=slug+(number==1?QString{}:"-"+QString::number(number));++number;}while(takenId(id));
 while(profileEditors_.size()<profiles.size())profileEditors_.append(QJsonValue::Null);
 credentialDrafts_.resize(profiles.size()+1);
 // A Cloudflare R2 destination starts as one (#1699), never as an S3 draft that is then switched.
 if(restored.isEmpty()){auto profile=s3Profile(id);if(!provider.isEmpty()){const auto defaults=destinationDefaults(provider,id);profile["provider"]=provider;profile["settings"]=defaults["settings"];profile["credentials"]=defaults["credentials"];}profile["label"]=destinationName;profiles.append(profile);profileEditors_.append(QJsonValue::Null);}
 else{
  restored["id"]=id;profiles.append(restored);auto editor=provisionalProfile_["editor"].toObject();editor["id"]=id;profileEditors_.append(editor);
  credentialDrafts_.last()=std::move(provisionalCredentials_);provisionalProfile_={};provisionalCredentials_.clear();
 }
 draft_["profiles"]=profiles;initialProfile_=false;rebuildProfiles(profiles.size()-1);
 dirty();queueWholeDestination(id,defaultButton_);refreshDestinationList();
}
void SettingsWindow::resetDraft(bool reloadFile){
 if(resetting_||saving_||setupAccepting_)return;
 typingPause_->stop();typingControl_=nullptr;saveQueue_.clear();notSaved_.clear();refusalsSaid_.clear();removedElsewhere_.clear();answered_=false;clearCredentialInputs();resetting_=true;setEnabled(false);destinationPage_->setEnabled(false);emit viewStateChanged();
 endAppearancePreview();
 const auto finish=[g=QPointer<SettingsWindow>(this),reloadFile](Error error){
  if(!g)return;
  g->resetting_=false;g->setEnabled(true);g->destinationPage_->setEnabled(true);
  if(error){g->configurationChanged();g->status(error);emit g->viewStateChanged();return;}
  g->refresh();emit g->viewStateChanged();
  if(reloadFile)Ui::feedback(g->settingsReceipt_?g->settingsReceipt_:plain(g->status_),putgd::strings::settings::settings_window::settings_reloaded_from_file());else g->close();
 };
 if(reloadFile)settings_.reloadAsync([finish](Result result){finish(result.error);});
 else settings_.refreshSnapshot(finish);
}

void SettingsWindow::rebuildProfiles(int selected,const QString& defaultProfile,bool keepEditor){const auto captureProfile=captureProfile_->currentData().toString();const bool previous=loading_;loading_=true;const auto profiles=draft_["profiles"].toArray();profileIndex_=-1;profile_->clear();for(auto p:profiles)profile_->addItem(p.toObject()["label"].toString(),p.toObject()["id"].toString());profile_->setCurrentIndex(selected);if(keepEditor&&selected>=0&&selected<profiles.size()&&profiles[selected].toObject()["id"].toString()==profileId_->text())profileIndex_=selected;else loadProfile();for(auto* combo:actionProfiles_){auto id=combo->currentData().toString();combo->clear();combo->addItem(putgd::strings::settings::settings_window::no_destination(),QString{});for(auto p:profiles)combo->addItem(p.toObject()["label"].toString(),p.toObject()["id"].toString());int index=combo->findData(id.isEmpty()?defaultProfile:id);combo->setCurrentIndex(index<0?0:index);}captureProfile_->setCurrentIndex(captureProfile_->findData(captureProfile.isEmpty()?defaultProfile:captureProfile));if(!defaultProfile.isEmpty()){captureDefaultsEnabled_=true;captureRoutingEdited_=true;}updateCaptureInheritance();loading_=previous;}
void SettingsWindow::loadProfile(){
 const auto shownProfile=profileId_->text();
 if(destinationReceipt_)Ui::feedback(destinationReceipt_,{});
 credentialStorageNotice_->hide();if(destinationStatus_&&!conflict_&&!autosaveBlocked_)Ui::feedback(plain(destinationStatus_),{});bool previous=loading_;loading_=true;profileIndex_=profile_->currentIndex();auto profiles=draft_["profiles"].toArray();auto p=profileIndex_>=0&&profileIndex_<profiles.size()?profiles[profileIndex_].toObject():QJsonObject{};profileId_->setText(p["id"].toString());profileLabel_->setText(p["label"].toString());const auto s=p["settings"].toObject();bool s3=p["provider"]=="s3";const bool b2=p["provider"]=="backblaze-b2";const bool r2=p["provider"]==r2::providerId;const bool gcsDest=p["provider"]==gcs::providerId;const bool gdriveDest=p["provider"]==gdrive::providerId;const bool dropboxDest=p["provider"]==dropbox::providerId;const bool uguuDest=UguuPanel::handles(p["provider"].toString());const bool imgurDest=ImgurPanel::handles(p["provider"].toString());const bool catboxDest=CatboxPanel::handles(p["provider"].toString());const bool storage=s3||b2||r2||gcsDest;const bool http=p["provider"]==CustomUploaderPanel::provider();const bool dav=dav::isDav(p["provider"].toString());
 // #1872: another destination's sign-in, notice and Create folder offer do not follow it.
 if(shownProfile!=p["id"].toString()){dav_->setSignIn(DavDestinationPanel::SignIn::Idle);dav_->setFolderMissing(false);dav_->setNotice({});dav_->setAppPasswordShown(false);dav_->showProblem({},{});davSignInSetup_.clear();}
 if(dav){dav_->setProvider(p["provider"].toString());dav_->setSettings(s);}const bool sftpDest=p["provider"]==SftpPanel::provider();
 // The form shows this destination's request; another destination's notice does not follow it.
 uploader_->setSettings(http?s:CustomUploaderPanel::defaultSettings());sftpPanel_->setSettings(sftpDest?s:SftpPanel::defaultSettings());gcsPanel_->setAllowLoopbackTokenUri(gcsDest&&gcs::isLoopbackUrl(s["apiUrl"].toString()));if(shownProfile!=p["id"].toString()){gdrivePanel_->setSignIn(GDrivePanel::SignIn::Idle);gdrivePanel_->setNotice({});gdrivePanel_->setCustomClientShown(false);gdrivePanel_->setFolders({});gdrivePanel_->clientChooser().cancel();gdriveSignInSetup_.clear();gdriveCancelPending_=false;dropboxPanel_->setSignIn(DropboxPanel::SignIn::Idle);dropboxPanel_->setNotice({});dropboxPanel_->setCustomClientShown(false);dropboxPanel_->setFolders({});dropboxSignInSetup_.clear();dropboxCancelPending_=false;}gdrivePanel_->setSettings(gdriveDest?s:GDrivePanel::defaultSettings());dropboxPanel_->setSettings(dropboxDest?s:DropboxPanel::defaultSettings());uguuPanel_->setSettings(uguuDest?s:UguuPanel::defaultSettings());if(shownProfile!=p["id"].toString())imgurPanel_->forget();imgurPanel_->setSettings(imgurDest?s:ImgurPanel::defaultSettings());if(catboxDest){if(shownProfile!=p["id"].toString())catboxPanel_->clearTypedSecrets();catboxPanel_->setProvider(p["provider"].toString());catboxPanel_->setSettings(s);}if(shownProfile!=p["id"].toString()){sftpClearPending_=false;sftpPanel_->keyChooser().cancel();sftpPanel_->clearOffers();sftpPanel_->setResolved({});sftpInspected_.clear();gcsPanel_->keyChooser().cancel();}if(shownProfile!=p["id"].toString()){uploader_->setNotice({});s3OtherService_={};}
 providerType_->setCurrentIndex(providerType_->findData(p["provider"].toString()));const bool proton=p["provider"]=="proton-drive";protonPanel_->setVisible(proton);protonAccountUid_=s["accountRootUid"].toString();protonAccountEmail_.clear();protonShare_->setChecked(s["shareByDefault"].toBool(true));protonExpiration_->setValue(s["linkExpirationDays"].toInt());protonTimeout_->setValue(s["requestTimeoutMs"].toInt(120000)/1000.0);protonFolder_->clear();addProtonFolder(protonFolder_,s["folderUid"].toString(),s["folderName"].toString());
 findControl<QPushButton*>("storeCredentials")->setVisible(storage||http||dav||sftpDest||gdriveDest||dropboxDest||(catboxDest&&catboxPanel_->usesUserhash()));findControl<QPushButton*>("testDestination")->setVisible(storage||proton||http||dav||sftpDest||gdriveDest||dropboxDest||catboxDest||uguuDest||imgurDest);access_->setVisible((s3||b2||r2)||dav);secret_->setVisible((s3||b2||r2)||dav);token_->setVisible(s3);for(auto it=s3_.begin();it!=s3_.end();++it){auto v=s[it.key()];setInputText(it.value(),v.isDouble()?ByteSize::exact(v.toInteger(),connectionUnit(it.key())):v.toString());allowControl(it.value(),s3||(b2&&b2SharedKeys().contains(it.key()))||(r2&&r2::settingKeys().contains(it.key()))||(gcsDest&&gcs::sharedSettingKeys().contains(it.key())));}allowControl(b2LinkMode_,storage);allowControl(b2LinkDays_,storage);b2LinkMode_->setItemData(1,(s3||r2)?"presigned":gcsDest?"signed":"authorized");b2LinkMode_->setCurrentIndex(qMax(0,b2LinkMode_->findData(s["linkMode"].toString("public"))));b2LinkDays_->setValue(s["linkValidityDays"].toInt(b2::maximumLinkDays));allowControl(gcsStorageClass_,gcsDest);gcsStorageClass_->setCurrentIndex(qMax(0,gcsStorageClass_->findData(s["storageClass"].toString("DEFAULT"))));s3_["region"]->setProperty("previousRegion",s["region"].toString());allowControl(regionChoices_,s3);allowControl(r2AccountId_,r2);allowControl(r2Jurisdiction_,r2);r2AccountId_->setText(r2?s["accountId"].toString():QString());if(r2&&!r2BucketFrom_.contains(p["id"].toString()))r2BucketFrom_[p["id"].toString()]=s["accountId"].toString()+"|"+s["jurisdiction"].toString("default");r2Jurisdiction_->setCurrentIndex(qMax(0,r2Jurisdiction_->findData(s["jurisdiction"].toString("default"))));allowControl(acl_,s3);allowControl(addressing_,s3);acl_->setCurrentIndex(acl_->findData(s["aclMode"].toString()));addressing_->setCurrentIndex(addressing_->findData(s["addressing"].toString()));allowControl(providerJson_,!storage);providerJson_->setPlainText(proton||b2||r2||gcsDest||gdriveDest||dropboxDest||uguuDest||catboxDest||imgurDest||http||dav||sftpDest?QString{}:QString::fromUtf8(QJsonDocument(s).toJson(QJsonDocument::Indented)));auto ref=p["credentials"].toObject();credentialMode_->setCurrentIndex(credentialMode_->findData(ref["mode"].toString()));reference_->setText(ref["reference"].toString());if(profileIndex_>=0&&profileIndex_<profileEditors_.size()&&profileEditors_[profileIndex_].toObject().contains("id"))applyProfileEditor(profileEditors_[profileIndex_].toObject());restoreCredentialInputs();if(updateProviderVisibility_)updateProviderVisibility_();loadEncryptPanel(false);showS3SettingsProblems();loading_=previous;updateProtonAccountDisplay();updateSetupButton();refreshDestinationList();refreshCredentialHint();if(sftpDest)QTimer::singleShot(0,this,[this]{inspectSftp();});}
QJsonObject SettingsWindow::editedProfile()const{auto profiles=draft_["profiles"].toArray();if(profileIndex_<0||profileIndex_>=profiles.size())return {};auto p=profiles[profileIndex_].toObject();p["id"]=profileId_->text();p["label"]=profileLabel_->text();auto s=p["settings"].toObject();if(p["provider"]=="s3"){for(auto it=s3_.begin();it!=s3_.end();++it){if(it.key().endsWith("Ms")||it.key().startsWith("lowSpeed")){auto value=connectionValue(it.key(),inputText(it.value()));s[it.key()]=value;}else if(it.key()=="publicUrlBase"&&it.value()->text().isEmpty())s[it.key()]=QJsonValue::Null;else s[it.key()]=it.value()->text();}const auto linkMode=b2LinkMode_->currentData().toString();if(s.contains("linkMode")||linkMode!="public")s["linkMode"]=linkMode;if(s.contains("linkValidityDays")||linkMode!="public"||b2LinkDays_->value()!=7)s["linkValidityDays"]=b2LinkDays_->value();s["aclMode"]=acl_->currentData().toString();s["addressing"]=addressing_->currentData().toString();}else if(p["provider"]=="proton-drive"){s["accountRootUid"]=protonAccountUid_;s["folderUid"]=protonFolder_->currentData().toString();const auto folderName=protonFolder_->currentData(protonFolderNameRole).toString();if(folderName.isEmpty())s.remove("folderName");else s["folderName"]=folderName;s["shareByDefault"]=protonShare_->isChecked();s["linkExpirationDays"]=protonExpiration_->hasAcceptableInput()?QJsonValue(protonExpiration_->value()):QJsonValue(protonExpiration_->text());s["requestTimeoutMs"]=protonTimeout_->hasAcceptableInput()?QJsonValue(qRound64(protonTimeout_->value()*1000)):QJsonValue(protonTimeout_->text());}else if(p["provider"]==r2::providerId){
  // #1678: what the R2 form shows; the endpoint, region and addressing come from r2::s3Settings().
  QJsonObject r2;for(const auto& key:r2::settingKeys())if(s3_.contains(key)){auto* field=s3_.value(key);if(key.endsWith("Ms")||key.startsWith("lowSpeed"))r2[key]=connectionValue(key,inputText(field));else if(key=="publicUrlBase"&&field->text().isEmpty())r2[key]=QJsonValue::Null;else r2[key]=field->text();}
  r2["accountId"]=r2AccountId_->text();r2["jurisdiction"]=r2Jurisdiction_->currentData().toString();r2["linkMode"]=b2LinkMode_->currentData().toString();r2["linkValidityDays"]=b2LinkDays_->value();s=r2;
 }else if(p["provider"]=="backblaze-b2"){for(const auto& key:b2SharedKeys()){auto* field=s3_.value(key);if(key.endsWith("Ms"))s[key]=ByteSize::fromDecimal(inputText(field),1000);else if(key=="publicUrlBase"&&field->text().isEmpty())s[key]=QJsonValue::Null;else s[key]=field->text();}s["linkMode"]=b2LinkMode_->currentData().toString();s["linkValidityDays"]=b2LinkDays_->value();if(s["linkMode"]=="authorized")s["publicUrlBase"]=QJsonValue::Null;}else if(p["provider"]==gcs::providerId){for(const auto& key:gcs::sharedSettingKeys()){auto* field=s3_.value(key);if(key.endsWith("Ms"))s[key]=ByteSize::fromDecimal(inputText(field),1000);else if(key=="publicUrlBase"&&field->text().isEmpty())s[key]=QJsonValue::Null;else s[key]=field->text();}if(!s["apiUrl"].isString()||s["apiUrl"].toString().isEmpty())s["apiUrl"]=gcs::defaults()["apiUrl"];s["linkMode"]=b2LinkMode_->currentData().toString();s["linkValidityDays"]=b2LinkDays_->value();s["storageClass"]=gcsStorageClass_->currentData().toString();}else if(p["provider"]==CustomUploaderPanel::provider()){s=uploader_->settings();}else if(dav::isDav(p["provider"].toString())){s=dav_->settings();}else if(p["provider"]==SftpPanel::provider()){s=sftpPanel_->settings();}else if(p["provider"]==gdrive::providerId){s=gdrivePanel_->settings();}else if(p["provider"]==dropbox::providerId){s=dropboxPanel_->settings();}else if(UguuPanel::handles(p["provider"].toString())){s=uguuPanel_->settings();}else if(ImgurPanel::handles(p["provider"].toString())){s=imgurPanel_->settings();}else if(CatboxPanel::handles(p["provider"].toString())){s=catboxPanel_->settings();}else {auto parsed=QJsonDocument::fromJson(providerJson_->toPlainText().toUtf8());if(parsed.isObject())s=parsed.object();else s={{"invalidJson",true}};}p["settings"]=s;p["credentials"]=QJsonObject{{"mode",credentialMode_->currentData().toString()},{"reference",credentialMode_->currentData().toString()=="session"?QJsonValue(QJsonValue::Null):QJsonValue(reference_->text().isEmpty()&&p["provider"]==SftpPanel::provider()?"putgd/sftp/"+p["id"].toString():reference_->text())}};if(encryptPanel_)p=encryptPanel_->apply(p);if(!shorteners::eligible(p))p.remove("shortener");return p;}
void SettingsWindow::storeProfile(){
 auto profiles=draft_["profiles"].toArray();if(profileIndex_<0||profileIndex_>=profiles.size())return;
 while(profileEditors_.size()<profiles.size())profileEditors_.append(QJsonValue::Null);
 rememberCredentialInputs();profileEditors_[profileIndex_]=retainedProfileEditor();
 const auto p=editedProfile();
 for(auto* combo:std::as_const(actionProfiles_)){const int index=profileIndex_+1;if(index<combo->count()){combo->setItemData(index,p["id"].toString());combo->setItemText(index,p["label"].toString());}}
 profile_->setItemText(profileIndex_,p["label"].toString());profile_->setItemData(profileIndex_,p["id"].toString());
 profiles[profileIndex_]=p;draft_["profiles"]=profiles;
}
QJsonObject SettingsWindow::candidate() const {
 auto doc=draft_;const auto effective=Settings::fromValidated(doc);auto profiles=doc["profiles"].toArray();
 if(profileIndex_>=0&&profileIndex_<profiles.size())profiles[profileIndex_]=editedProfile();
 doc["profiles"]=profiles;
 auto actions=shortcuts_->actions(doc["actions"].toObject());
 for(const auto& name:Settings::presentationOrder()){
  auto action=actions[name].toObject();
  if(captureRoutingEdited_&&(name!="record"||recordingRoutingEdited_)){
   if(publicationModes_[name]->currentData()!="default"||action.contains("publicationMode"))action["publicationMode"]=publicationModes_[name]->currentData().toString();
   auto id=actionProfiles_[name]->currentData().toString();if(profileIndex_>=0&&profileIndex_<draft_["profiles"].toArray().size()&&id==draft_["profiles"].toArray()[profileIndex_].toObject()["id"].toString())id=profileId_->text();
   action["destination"]=id.isEmpty()?"local":"upload";action["profileId"]=id.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(id);
   if(useCaptureDefault_[name]->isChecked()){if(name=="record"){for(const auto& key:QStringList{"destination","profileId","publicationMode"})action.remove(key);}else if(captureDefaultsEnabled_){action["destination"]="default";action["profileId"]=QJsonValue::Null;if(action.contains("publicationMode"))action["publicationMode"]="default";}}
  }
  actions[name]=action;
 }
 if(captureRoutingEdited_)doc["captureDefaults"]=QJsonObject{{"destination",captureProfile_->currentData().toString().isEmpty()?"local":"upload"},{"profileId",captureProfile_->currentData().toString().isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(captureProfile_->currentData().toString())},{"publicationMode",captureSharing_->currentData().toString()}};
 doc["actions"]=actions;auto archive=doc["archive"].toObject();archive["root"]=root_->text();archive["keepUploads"]=keep_->isChecked();QJsonObject folders;
 for(auto it=folders_.begin();it!=folders_.end();++it)folders[it.key()]=it.value()->text().isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(it.value()->text());
 archive["folders"]=folders;doc["archive"]=archive;auto naming=doc["naming"].toObject();naming["mode"]=naming_->currentData().toString();naming["collisionPolicy"]=collision_->currentData().toString();
 {const RandomNameSettings standard;if(naming.contains("randomStyle")||randomStyle_->currentData()!=standard.style)naming["randomStyle"]=randomStyle_->currentData().toString();if(naming.contains("randomLength")||randomLength_->value()!=standard.length)naming["randomLength"]=randomLength_->value();if(naming.contains("randomUppercase")||randomUppercase_->isChecked()!=standard.uppercase)naming["randomUppercase"]=randomUppercase_->isChecked();if(naming.contains("randomDigits")||randomDigits_->isChecked()!=standard.digits)naming["randomDigits"]=randomDigits_->isChecked();}
 const QHash<QString,QString> defaultTemplates{{"fileTemplate",effective.fileTemplate},{"captureTemplate",effective.captureTemplate},{"imageTemplate",effective.imageTemplate},{"textTemplate",effective.textTemplate}};
 for(auto it=templates_.begin();it!=templates_.end();++it)if(naming.contains(it.key())||it.value()->text()!=defaultTemplates.value(it.key()))naming[it.key()]=it.value()->text();
 doc["naming"]=naming;auto preferences=doc["preferences"].toObject();preferences["notifications"]=notifications_->isChecked();preferences["launchAtLogin"]=login_->isChecked();if(preferences.contains("unlockCredentialsAtStartup")||!unlockAtStartup_->isChecked())preferences["unlockCredentialsAtStartup"]=unlockAtStartup_->isChecked();
 if(preferences.contains("uploadClipboardBehavior")||uploadClipboard_->currentData()!="each_link")preferences["uploadClipboardBehavior"]=uploadClipboard_->currentData().toString();
 if(preferences.contains("linkFormat")||linkFormat_->currentData()!="link")preferences["linkFormat"]=linkFormat_->currentData().toString();
 if(mainCapture_&&(preferences.contains("mainCaptureAction")||mainCapture_->currentData()!="region"))
  preferences["mainCaptureAction"]=mainCapture_->currentData().toString();
 // An untouched config keeps no regionSelectionMode; it reads as "live".
 if(preferences.contains("regionSelectionMode")||regionSelection_->currentData()!="live")preferences["regionSelectionMode"]=regionSelection_->currentData().toString();
 // Both are absent from an untouched config; the menu switch is the AppImage's alone.
 if(preferences.contains("fileManagerFolders")||fileManagerFolders_->currentData()!="zip")preferences["fileManagerFolders"]=fileManagerFolders_->currentData().toString();
 if(fileManagerMenu_->isEnabled()&&(preferences.contains("fileManagerMenu")||!fileManagerMenu_->isChecked()))preferences["fileManagerMenu"]=fileManagerMenu_->isChecked();
 if(commandLineTools_->isEnabled()&&(preferences.contains("commandLineTools")||!commandLineTools_->isChecked()))preferences["commandLineTools"]=commandLineTools_->isChecked();
 if(preferences.contains("historyPreviewQuality")||historyPreviewQuality_->currentData()!="high")
  preferences["historyPreviewQuality"]=historyPreviewQuality_->currentData().toString();
 // An untouched config keeps neither capture delay key: no delay, shortcuts immediate.
 if(preferences.contains("captureDelaySeconds")||captureDelay_->currentData().toInt()!=0)preferences["captureDelaySeconds"]=captureDelay_->currentData().toInt();
 if(preferences.contains("captureDelayShortcuts")||captureDelayShortcuts_->isChecked())preferences["captureDelayShortcuts"]=captureDelayShortcuts_->isChecked();
 // A configuration from before scroll capture keeps neither key; each reads as its default. Writing
 // one regardless would leave the draft different from the saved file after every save, which then
 // reads as unsaved and refuses every action.
 if(preferences.contains("scrollCaptureMaxHeight")||scrollHeight_->value()!=effective.scrollCaptureMaxHeight)preferences["scrollCaptureMaxHeight"]=scrollHeight_->value();
 if(preferences.contains("scrollCaptureFromTop")||scrollFromTop_->isChecked()!=effective.scrollCaptureFromTop)preferences["scrollCaptureFromTop"]=scrollFromTop_->isChecked();
 if(preferences.contains("scrollCaptureAutoScroll")||scrollAutoScroll_->isChecked())preferences["scrollCaptureAutoScroll"]=scrollAutoScroll_->isChecked();
 // An untouched config keeps no recordingFrameRate; it reads as 30.
 if(preferences.contains("recordingFrameRate")||recordingFrameRate_->currentData().toInt()!=30)preferences["recordingFrameRate"]=recordingFrameRate_->currentData().toInt();
 if(textEngine_){const auto engine=textEngine_->currentData().toString();if(engine.isEmpty())preferences.remove("textRecognitionEngine");else preferences["textRecognitionEngine"]=engine;}
 // #1428: Automatic keeps no key; otherwise the chosen languages in order, each once.
 {QJsonArray languages;for(auto* combo:textLanguages_){const auto id=combo->currentData().toString();if(id.isEmpty()){if(combo==textLanguages_.first())break;continue;}if(!languages.contains(id))languages.append(id);}
  if(languages.isEmpty())preferences.remove("textRecognitionLanguages");else preferences["textRecognitionLanguages"]=languages;}
 // #1618: one entry per line; blank lines are dropped, words are trimmed, and each entry is kept once. An empty box keeps no key.
 {// Each line's own text: toPlainText() would turn a no-break space into an ordinary one, changing what a word matches.
  const auto entries=[](QPlainTextEdit* edit,bool words){QJsonArray out;QStringList seen;for(auto block=edit->document()->begin();block.isValid();block=block.next()){auto line=block.text();if(line.endsWith('\r'))line.chop(1);if(words)line=line.trimmed();if(line.trimmed().isEmpty())continue;if(seen.contains(line))continue;seen<<line;out.append(line);}return out;};
  const auto terms=entries(quickRedactTerms_,true),patterns=entries(quickRedactPatterns_,false);
  if(terms.isEmpty())preferences.remove("quickRedactTerms");else preferences["quickRedactTerms"]=terms;
  if(patterns.isEmpty())preferences.remove("quickRedactPatterns");else preferences["quickRedactPatterns"]=patterns;}
 // #1804: an untouched config keeps no key (off, with card, key and list on Warn).
 // #1820: the window writes every kind's choice; #1804's categories list goes, its kinds carried forward as Warn.
 {QJsonObject kinds;bool standard=true;
  for(const auto& category:Settings::sensitiveTextCategoryNames()){const auto value=sensitiveKinds_.value(category)->currentData().toString();kinds[category]=value;standard=standard&&value==(Settings::defaultSensitiveTextCategories().contains(category)?QStringLiteral("warn"):QStringLiteral("off"));}
  // A stored object the controls still show (#1804's categories form, or a partial kinds) stays exactly as it is:
  // rewriting it would make every draft differ from the saved file.
  const auto stored=preferences.value("sensitiveTextCheck").toObject();bool same=preferences.contains("sensitiveTextCheck")&&stored["enabled"].toBool(false)==sensitiveCheck_->isChecked();
  for(const auto& category:Settings::sensitiveTextCategoryNames())same=same&&Settings::sensitiveTextKind(stored,category)==kinds[category].toString();
  if(!same&&(preferences.contains("sensitiveTextCheck")||sensitiveCheck_->isChecked()||!standard))preferences["sensitiveTextCheck"]=QJsonObject{{"enabled",sensitiveCheck_->isChecked()},{"kinds",kinds}};}
 // #1893: an untouched config keeps no captureStyle (off). A stored object the controls still show stays
 // exactly as it is (a partial one an agent wrote), so the draft never reads as unsaved.
 {const auto stored=preferences.value("captureStyle");
  const bool same=stored.isObject()&&!CaptureStyle::validate(stored)&&CaptureStyle::fromJson(stored.toObject())==styleDraft_;
  if(!same&&(stored.isObject()||!(styleDraft_==CaptureStyle{})))preferences["captureStyle"]=styleDraft_.toJson();}
 // #1364: both are absent from an untouched config (the system default input, no rings).
 if(preferences.contains("recordingMicrophoneDevice")||!recordingMicrophone_->currentData().toString().isEmpty())preferences["recordingMicrophoneDevice"]=recordingMicrophone_->currentData().toString();
 if(preferences.contains("recordingClickHighlights")||recordingClicks_->isChecked())preferences["recordingClickHighlights"]=recordingClicks_->isChecked();
 if(preferences.contains("annotationDefaults")||!annotations_->profiles().isEmpty())preferences["annotationDefaults"]=annotations_->profiles();
 if(preferences.contains("unhingedMode")||unhinged_->isChecked())preferences["unhingedMode"]=unhinged_->isChecked();
 // An untouched config keeps no appearance or diagnostics object; they read as "system" and off. The file
 // refuses either object without its key, so once the file has one, or a save is adding it, the key is
 // always written: going back to the default never sends an object without it (#2816).
 const auto savedPreferences=(restoredDraft_?restoredBase_:baseDocument_)["preferences"].toObject();
 const auto keepKey=[&](const QString& group,const QString& key,const QJsonValue& value,const QJsonValue& standard){
  if(value==standard&&!preferences.contains(group)&&!savedPreferences.contains(group)&&!queued("/preferences/"+group+"/"+key))return;
  auto object=(preferences.contains(group)?preferences:savedPreferences).value(group).toObject();object[key]=value;preferences[group]=object;
 };
 keepKey("appearance","theme",appearance_->currentData().toString(),"system");
 // An untouched config keeps no updates object; it reads as a daily check on this build's channel.
 // The stored value stays until the choice shown is changed; then the build's
 // own channel is stored as "build", so a DEB and an AppImage that share this
 // file each keep following their own (#344), and the other one by name.
 const auto chosen=updateChannel_->currentData().toString();const bool changed=!updateChannelShown_.isEmpty()&&chosen!=updateChannelShown_;
 const auto channel=!changed?updateChannelSetting_:chosen==buildUpdateChannel()?QString("build"):chosen;
 // Both keys are optional in a stored object; one it leaves out stays out until it differs from
 // its default, or the draft never matches the file and every action reports unsaved settings.
 // Each is written on its own: a saved edit sends only the field changed, so writing the other
 // too would leave the draft different from the file. Which keys are stored comes from the file
 // this draft is based on too (a saved edit can add or empty the object): the restored checkpoint's
 // base, or the file as of this window's last accepted save, never a newer one saved elsewhere,
 // whose keys a replay would fill with this draft's older values. A stored object stays, even empty.
 {const bool stored=preferences.contains("updates")||savedPreferences.contains("updates");
  auto updates=preferences.contains("updates")?preferences.value("updates").toObject():savedPreferences.value("updates").toObject();
  if(updates.contains("check")||!checkUpdates_->isChecked())updates["check"]=checkUpdates_->isChecked();
  if(updates.contains("channel")||channel!="build")updates["channel"]=channel;
  if(updates.contains("versionCount")||!sendVersionCount_->isChecked())updates["versionCount"]=sendVersionCount_->isChecked();
  if(stored||!updates.isEmpty())preferences["updates"]=updates;}
 // debugLogging is always written with the object; packageFolder stays as the draft holds it.
 keepKey("diagnostics","debugLogging",debugLogging_->isChecked(),false);
 doc["preferences"]=preferences;auto limits=doc["limits"].toObject(),retention=doc["retention"].toObject();
 for(auto it=numbers_.begin();it!=numbers_.end();++it){
  const auto entered=numberText(it.value());bool ok=false;const auto n=entered.toLongLong(&ok);QJsonValue value=displayUnit(it.key())!=1?ByteSize::fromDecimal(entered,displayUnit(it.key())):(ok?QJsonValue(n):QJsonValue(entered));
  if(it.key()=="historyRetentionDays"&&(entered.isEmpty()||showsForever(it.value())))value=QJsonValue::Null;
  if(it.key()=="failedArtifactDays"&&showsForever(it.value()))value=0;
  if(Settings::artifactByteLimitKeys().contains(it.key())){const auto text=entered.trimmed();if(text.isEmpty())value=QJsonValue::Null;else if(text.compare("auto",Qt::CaseInsensitive)==0)value=QStringLiteral("auto");}
  if(it.key()=="pendingImageBytes"&&!limits.contains(it.key())&&value==QJsonValue(effective.limits.pendingImageBytes))continue;
  if(limits.contains(it.key())||it.key()=="pendingImageBytes")limits[it.key()]=value;else retention[it.key()]=value;
 }
 if(retention.contains("keepHistoryThumbnails")||!keepThumbnails_->isChecked())retention["keepHistoryThumbnails"]=keepThumbnails_->isChecked();
 if(retention.contains("unlimitedPreviews")||unlimitedPreviews_->isChecked())retention["unlimitedPreviews"]=unlimitedPreviews_->isChecked();
 doc["limits"]=limits;doc["retention"]=retention;return doc;
}
bool SettingsWindow::selectedDestinationChanged()const{
 const auto selected=editedProfile();for(const auto& value:settings_.document()["profiles"].toArray()){const auto accepted=value.toObject();if(accepted["id"]==selected["id"])return accepted!=selected;}return true;
}

namespace {
// #1704: a save operation names values by path, inside a destination ("settings/region") or in the
// document ("/preferences/notifications"); "" is the whole destination.
QStringList pathParts(const QString& path){return path.split('/',Qt::SkipEmptyParts);}
QJsonValue valueAt(QJsonValue value,const QStringList& parts){for(const auto& part:parts){const auto object=value.toObject();if(!value.isObject()||!object.contains(part))return QJsonValue(QJsonValue::Undefined);value=object.value(part);}return value;}
// An undefined value removes the key, and never adds the objects around it.
QJsonValue withValue(const QJsonValue& value,const QStringList& parts,int index,const QJsonValue& replacement){
 if(index==parts.size())return replacement;
 auto object=value.toObject();const auto& key=parts[index];
 if(replacement.isUndefined()&&!object.contains(key))return value;
 if(index+1==parts.size()&&replacement.isUndefined()){object.remove(key);return object;}
 object[key]=withValue(object.value(key),parts,index+1,replacement);return object;
}
// A new destination's settings and credentials for a service.
QJsonObject destinationDefaults(const QString& provider,const QString& id){
 if(provider==r2::providerId)return {{"settings",r2::defaults()},{"credentials",QJsonObject{{"mode","keychain"},{"reference","putgd/r2/"+id}}}};
 if(provider=="proton-drive")return {{"settings",ProtonProvider::defaults()},{"credentials",QJsonObject{{"mode","keychain"},{"reference","putgd/proton/"+QUuid::createUuid().toString(QUuid::Id128)}}}};
 if(provider=="backblaze-b2")return {{"settings",b2::defaults()},{"credentials",QJsonObject{{"mode","keychain"},{"reference","putgd/b2/"+id}}}};
 if(provider==gcs::providerId)return {{"settings",gcs::defaults()},{"credentials",QJsonObject{{"mode","keychain"},{"reference","putgd/gcs/"+id}}}};
 if(provider==gdrive::providerId)return {{"settings",gdrive::defaults()},{"credentials",QJsonObject{{"mode","keychain"},{"reference","putgd/gdrive/"+id}}}};
 if(provider==dropbox::providerId)return {{"settings",dropbox::defaults()},{"credentials",QJsonObject{{"mode","keychain"},{"reference","putgd/dropbox/"+id}}}};
 // Uguu takes no credentials: nothing is kept for it.
 if(provider==uguu::providerId)return {{"settings",uguu::defaults()},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}};
 // Imgur keeps no credentials: a signed-in account lives in the browser profile put.gd keeps for it.
 if(provider==imgur::providerId)return {{"settings",imgur::defaults()},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}};
 // Catbox keeps an optional userhash under its own reference; Litterbox keeps nothing.
 if(provider==catbox::catboxId)return {{"settings",catbox::defaults(provider)},{"credentials",QJsonObject{{"mode","keychain"},{"reference","putgd/catbox/"+id}}}};
 if(provider==catbox::litterboxId)return {{"settings",catbox::defaults(provider)},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}};
 if(dav::isDav(provider))return {{"settings",dav::defaults(provider)},{"credentials",QJsonObject{{"mode","keychain"},{"reference","putgd/"+provider+"/"+id}}}};
 // An SFTP destination signs in with the agent and key files until a password or passphrase is stored (#1871).
 if(provider==SftpPanel::provider())return {{"settings",SftpPanel::defaultSettings()},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}};
 if(provider==CustomUploaderPanel::provider())return {{"settings",CustomUploaderPanel::defaultSettings()},{"credentials",QJsonObject{{"mode","keychain"},{"reference","putgd/http/"+id}}}};
 return s3Profile(id);
}
bool within(const QString& path,const QString& ancestor){return ancestor.isEmpty()||path==ancestor||path.startsWith(ancestor+"/");}
// Fields that save only together. #1676: Region and Endpoint, so a fix to one is never refused
// because of the other's saved value and then left looking saved.
// Cloudflare R2's group belongs to R2 destinations alone (#1699): an S3 or B2 Bucket stays a field of its own.
QList<QStringList> fieldGroups(const QString& provider){QList<QStringList> groups{{"settings/endpoint","settings/region"}};if(provider==r2::providerId)groups.append(r2Group());
 // #1872: an address saves together with Allow plain HTTP, in one operation.
 if(provider==dav::nextcloudId)groups.append(QStringList{"settings/server","settings/allowInsecureHttp"});
 if(provider==dav::webdavId)groups.append(QStringList{"settings/address","settings/linkBase","settings/allowInsecureHttp"});
 return groups;}
QStringList fieldGroup(const QString& path,const QString& provider){for(const auto& group:fieldGroups(provider))if(group.contains(path))return group;return {path};}
// A destination's settings were refused, whatever its service: b2_settings_invalid, sftp_settings_invalid and so on (#3105).
bool settingsInvalid(const QString& code){return code.endsWith(QLatin1String("settings_invalid"));}
}
QStringList SettingsWindow::profileOrder()const{QStringList ids;for(const auto& p:draft_["profiles"].toArray())ids.append(p.toObject()["id"].toString());return ids;}
void SettingsWindow::applyProfileOrder(const QStringList& order){
 // Unsaved edits, retained provider editors and credential inputs follow their
 // destination; the selection follows it by ID.
 storeProfile();auto profiles=draft_["profiles"].toArray();const auto selected=profileId_->text();
 while(profileEditors_.size()<profiles.size())profileEditors_.append(QJsonValue::Null);
 if(credentialDrafts_.size()<profiles.size())credentialDrafts_.resize(profiles.size());
 QVector<int> sources;for(const auto& id:order)for(int i=0;i<profiles.size();++i)if(!sources.contains(i)&&profiles[i].toObject()["id"]==id){sources.append(i);break;}
 for(int i=0;i<profiles.size();++i)if(!sources.contains(i))sources.append(i);
 QJsonArray ordered,editors;QVector<QHash<QString,CredentialInputs>> credentials;int selectedIndex=-1;
 for(const int i:sources){if(profiles[i].toObject()["id"]==selected)selectedIndex=ordered.size();ordered.append(profiles[i]);editors.append(profileEditors_[i]);credentials.append(std::move(credentialDrafts_[i]));}
 for(qsizetype i=profiles.size();i<profileEditors_.size();++i)editors.append(profileEditors_[i]);
 for(qsizetype i=profiles.size();i<credentialDrafts_.size();++i)credentials.append(std::move(credentialDrafts_[i]));
 draft_["profiles"]=ordered;profileEditors_=editors;credentialDrafts_=std::move(credentials);
 // Only the rows move: the shown destination's editor stays live (#1713).
 rebuildProfiles(selectedIndex,{},true);refreshDestinationList();
}
Error SettingsWindow::moveDestination(int from,int to){
 auto order=profileOrder();
 if(from<0||to<0||from>=order.size()||to>=order.size()||from==to)return {"destination_move_invalid",putgd::strings::settings::settings_window::move_invalid(),{{"from",from},{"to",to}}};
 if(resetting_||!typingPause_)return {"ui_busy",putgd::strings::settings::settings_window::settings_are_reloading_again_when(),{}};
 if(conflict_)return {"config_conflict",putgd::strings::settings::settings_window::settings_changed_elsewhere(),{}};
 if(setupAccepting_||!setupJobs_.isEmpty())return {"setup_pending",putgd::strings::settings::settings_window::wait_for_setup(),{}};
 reorderPending_=true;
 order.move(from,to);applyProfileOrder(order);
 // #1704: the order goes as a list of IDs, applied to the accepted list when it is sent, so an
 // edit that was refused earlier cannot block it and it never carries another edit's copy.
 dirty();queueOrder();
 emit viewStateChanged();return {};
}
QString SettingsWindow::buildUpdateChannel() const {
 const auto update=settings_.diagnostics()["update"].toObject();
 return update["supported"].toBool()?update["build"].toObject()["channel"].toString():QString();
}
void SettingsWindow::showUpdateChannel(){
 // A repository install follows its repository's channel (#386): shown, not
 // chosen, and the stored choice stays as it is for an AppImage sharing it.
 const auto update=settings_.diagnostics()["update"].toObject();
 const bool repository=update["supported"].toBool()&&update["channelSource"]=="repository";
 updateChannel_->setEnabled(!repository);Ui::setLocked(updateChannel_,repository);updateChannelSource_->setVisible(repository);
 if(repository){
  const auto channel=update["channel"].toString();
  {const auto file=update["action"].toObject()["file"].toString();updateChannelSource_->setText(file.isEmpty()?putgd::strings::settings::settings_window::set_by_repository():putgd::strings::settings::settings_window::set_by_repository_file(file));}
  const QSignalBlocker block(updateChannel_);updateChannel_->setCurrentIndex(qMax(0,updateChannel_->findData(channel)));updateChannelShown_=channel;
  return;
 }
 // Once the choice has been changed here, it stays as chosen.
 if(!updateChannelShown_.isEmpty()&&updateChannel_->currentData()!=updateChannelShown_)return;
 const auto channel=updateChannelSetting_=="stable"||updateChannelSetting_=="nightly"?updateChannelSetting_:buildUpdateChannel();
 if(channel.isEmpty())return;
 const QSignalBlocker block(updateChannel_);updateChannel_->setCurrentIndex(qMax(0,updateChannel_->findData(channel)));updateChannelShown_=channel;
}
void SettingsWindow::refreshUpdateStatus(){
 const auto update=settings_.diagnostics()["update"].toObject();const auto build=update["build"].toObject();const auto result=update["result"].toObject();
 const bool supported=update["supported"].toBool();
 updatesIntro_->setVisible(supported);updatesIntro_->setText(checkUpdates_->isChecked()?putgd::strings::settings::settings_window::daily_update_check():putgd::strings::settings::settings_window::checks_app_put_gd_when());
 // The choice shows this build's channel until it is changed (#344).
 showUpdateChannel();
 // A build that never checks has nothing to choose: only the reason shows.
 const bool development=settings_.build()["version"].toString().contains("-dev");for(auto* row:std::as_const(updateRows_))updatesForm_->setRowVisible(row,supported||(update.isEmpty()&&!development));
 // The status keeps the row's width beside Check now, so it never folds into a narrow column.
 if(auto* row=qobject_cast<QHBoxLayout*>(updateStatus_->parentWidget()->layout())){row->setStretch(0,1);row->setStretch(2,0);}
 // Check now stays on during a check: a disabled button gives the keyboard focus away (#2956).
 checkNow_->setVisible(supported);checkNow_->setEnabled(supported);
 const bool available=supported&&result["updateAvailable"].toBool();
 const auto action=update["action"].toObject();const bool managed=action["kind"]=="software-updates";
 // An AppImage watching the other channel switches to its release (#344).
 const auto install=update["install"].toObject();const auto offer=install["switch"].toObject();
 const bool switching=supported&&build["packageTarget"]=="appimage"&&install["kind"]=="switch";
 updateActionsRow_->setVisible(available||!offer.isEmpty()||install["restartRequired"].toBool());
 downloadUpdate_->setVisible(!managed);openUpdates_->setVisible(managed&&action["updater"].isObject());
 if(managed){openUpdates_->setToolTip(putgd::strings::settings::settings_window::opens_updater(action["updater"].toObject()["name"].toString()));updateCommand_->setText(action["command"].toString());}
 // Moved to the other channel's repository, whose release is older: the
 // command that installs it anyway (#386).
 const auto older=managed?action["older"].toObject():QJsonObject{};
 if(!older.isEmpty())updateCommand_->setText(older["command"].toString());
 updatesForm_->setRowVisible(updateCommandRow_,(available&&managed)||!older.isEmpty());
 const auto other=managed&&supported&&update["channelSource"]=="repository"?action["otherChannel"].toObject():QJsonObject{};
 updatesForm_->setRowVisible(otherChannelRow_,!other.isEmpty());
 if(!other.isEmpty()){
  const auto to=other["channel"].toString();
  otherChannelText_->setText(to=="stable"?putgd::strings::settings::settings_window::switch_to_stable_commands():putgd::strings::settings::settings_window::switch_to_nightly_commands());
  QStringList commands;for(const auto& command:other["commands"].toArray())commands.append(command.toString());
  otherChannelCommands_->setText(commands.join(" &&\n"));
 }
 if(update.isEmpty()){Ui::feedback(updateStatus_,settings_.build()["version"].toString().contains("-dev")?putgd::strings::settings::settings_window::update_checks_arent_available_development():putgd::strings::settings::settings_window::update_status_isnt_available_yet());return;}
 if(!supported){
  static const QHash<QString,QString> reasons{
   {"development_build",putgd::strings::settings::settings_window::update_checks_arent_available_development()},
   {"no_package",putgd::strings::settings::settings_window::build_wasnt_made_by_a()},
   {"nix_managed",putgd::strings::settings::settings_window::nix_managed()},
   {"disabled_at_build",putgd::strings::settings::settings_window::checks_disabled_at_build()}};
  Ui::feedback(updateStatus_,reasons.value(update["reason"].toString(),putgd::strings::settings::settings_window::build_doesnt_check_updates()));return;
 }
 const auto channel=update["channel"].toString();// A non-breaking hyphen keeps "26.1026.1-nightly" on one line.
 const auto current=build["version"].toString().replace('-',QChar(0x2011));
 QString text;
 if(update["checking"].toBool())text=putgd::strings::settings::settings_window::checking();
 else if(switching&&!offer.isEmpty()){
  const auto target=putgd::strings::settings::settings_window::channel_version(channelTitle(offer["to"].toString()),offer["version"].toString());
  text=offer["older"].toBool()?putgd::strings::settings::settings_window::switch_offer_older(target,channelWord(build["channel"].toString()),current):
   putgd::strings::settings::settings_window::switch_offer_available(target,channelWord(build["channel"].toString()),current,channelWord(offer["to"].toString()));
 }
 else if(switching&&!result.isEmpty()&&result["latest"].isNull())
  text=putgd::strings::settings::settings_window::no_release_while_selected(channelWord(channel),channelWord(build["channel"].toString()),current,channelTitle(channel));
 else if(!older.isEmpty())
  text=putgd::strings::settings::settings_window::repository_older(channelWord(channel),channelTitle(channel),older["version"].toString(),channelWord(build["channel"].toString()),current);
 else if(managed&&channel!=build["channel"].toString()&&!result.isEmpty()&&result["latest"].isNull())
  text=putgd::strings::settings::settings_window::no_release_repository(channelWord(channel),channelWord(build["channel"].toString()),current);
 else if(available&&managed)text=putgd::strings::settings::settings_window::available_from_repository(result["latest"].toString(),channelWord(action["channel"].toString()),current);
 else if(available)text=putgd::strings::settings::settings_window::update_available(result["latest"].toString(),current);
 else if(!result.isEmpty()&&result["latest"].isNull())text=putgd::strings::settings::settings_window::no_release_published(channelWord(channel),current);
 else if(!result.isEmpty())text=putgd::strings::settings::settings_window::up_to_date(current,channelWord(channel));
 else text=putgd::strings::settings::settings_window::not_checked_yet(current);
 if(!update["checking"].toBool()){
  if(!update["checkedAt"].isNull())text=strings::settings::notice::followed_by(text,putgd::strings::settings::settings_window::checked_at(localTime(update["checkedAt"].toString())));
  const auto error=update["error"].toObject();
  if(!error.isEmpty())text=strings::settings::notice::followed_by(text,putgd::strings::settings::settings_window::last_check_failed(error["message"].toString()));
  if(!update["nextCheckAt"].isNull())text=strings::settings::notice::followed_by(text,putgd::strings::settings::settings_window::next_check_at(localTime(update["nextCheckAt"].toString())));
  else if(!update["check"].toBool())text=strings::settings::notice::followed_by(text,putgd::strings::settings::settings_window::daily_checks_off());
 }
 if(available||!offer.isEmpty())Ui::success(updateStatus_,text);else Ui::feedback(updateStatus_,text);
 downloadUpdate_->setText(putgd::strings::settings::settings_window::download_version(result["latest"].toString()));
 refreshInstallStatus(update,available||!offer.isEmpty(),managed);
}
void SettingsWindow::refreshInstallStatus(const QJsonObject& update,bool available,bool managed){
 const auto install=update["install"].toObject();const auto state=install["state"].toString();
 const bool running=install["running"].toBool(),restart=install["restartRequired"].toBool();
 // The version put.gd installed is the one running now: the update is done.
 const auto installed=install["installed"].toObject();const auto installedVersion=installed["version"].toString();
 const bool updated=!running&&!restart&&!installedVersion.isEmpty()&&installedVersion==update["build"].toObject()["version"].toString();
 const bool installable=available&&!managed&&install["available"].toBool();
 installUpdate_->setVisible(installable&&!restart);installUpdate_->setEnabled(!running);
 const auto offer=install["switch"].toObject();
 installUpdate_->setText(running?QString(offer.isEmpty()?putgd::strings::settings::settings_window::installing():putgd::strings::settings::settings_window::switching()):offer.isEmpty()?putgd::strings::settings::settings_window::download_install():
  (offer["older"].toBool()?putgd::strings::settings::settings_window::switch_to_older(putgd::strings::settings::settings_window::channel_version(channelWord(offer["to"].toString()),offer["version"].toString())):putgd::strings::settings::settings_window::switch_to(putgd::strings::settings::settings_window::channel_version(channelWord(offer["to"].toString()),offer["version"].toString()))));
 // Download stays for anyone who would rather replace the file by hand.
 Ui::role(downloadUpdate_,installable?"secondary":"primary");
 downloadUpdate_->setVisible(!managed&&!restart);releaseNotes_->setVisible(!restart||available);
 restartUpdate_->setVisible(restart&&!running);
 installProgress_->setVisible(running);
 const bool shown=running||restart||state=="failed"||updated;
 updatesForm_->setRowVisible(installRow_,shown);
 if(!shown)return;
 const auto bytes=install["bytes"].toInteger(),total=install["total"].toInteger();
 if(running){
  if(total>0&&(install["phase"]=="zsync"||install["phase"]=="download")){installProgress_->setRange(0,1000);installProgress_->setValue(int(qBound(qint64(0),bytes*1000/total,qint64(1000))));}
  else installProgress_->setRange(0,0);
  const auto phase=install["phase"].toString();const auto method=install["method"].toString();
  const bool sized=total>0;const auto done=ByteSize::fileSummary(bytes),all=ByteSize::fileSummary(total);
  // zsync first reads this version for the parts it can reuse, then fetches the rest (#1766).
  const auto reused=install["reused"].toInteger();const auto kept=ByteSize::fileSummary(reused);
  QString text=phase=="zsync"?(install["step"]=="fetching"?(reused>0?(sized?putgd::strings::settings::settings_window::fetching_amount_reused(done,all,kept):putgd::strings::settings::settings_window::fetching_reused(kept)):(sized?putgd::strings::settings::settings_window::fetching_amount(done,all):putgd::strings::settings::settings_window::fetching())):
   (sized?putgd::strings::settings::settings_window::finding_parts_amount(done,all):putgd::strings::settings::settings_window::finding_parts())):
   phase=="download"?(method=="mirror"?(sized?putgd::strings::settings::settings_window::downloading_mirror_amount(done,all):putgd::strings::settings::settings_window::downloading_from_pkg_put_gd()):(sized?putgd::strings::settings::settings_window::downloading_github_amount(done,all):putgd::strings::settings::settings_window::downloading_github())):
   phase=="verifying"?putgd::strings::settings::settings_window::verifying_sums():phase=="installing"?putgd::strings::settings::settings_window::putting_in_place():putgd::strings::settings::settings_window::checking_release();
  Ui::feedback(installStatus_,text);return;
 }
 // A switch says so (#344): the record names both channels.
 const auto from=installed["previousChannel"].toString(),to=installed["channel"].toString();
 const auto how=installed["method"].toString();
 const auto downloaded=installed["downloadedBytes"];
 const QString howText=how=="zsync"?(downloaded.isDouble()?putgd::strings::settings::settings_window::how_zsync_downloaded(ByteSize::fileSummary(downloaded.toInteger())):putgd::strings::settings::settings_window::how_zsync()):how=="download"?putgd::strings::settings::settings_window::how_download():QString();
 const bool switched=!from.isEmpty()&&!to.isEmpty()&&from!=to;
 if(restart){
  const auto version=installed["version"].toString();
  QString text=switched?(howText.isEmpty()?putgd::strings::settings::settings_window::switched_restart(channelWord(to),version):putgd::strings::settings::settings_window::switched_how_restart(channelWord(to),version,howText)):(howText.isEmpty()?putgd::strings::settings::settings_window::installed_restart(version):putgd::strings::settings::settings_window::installed_how_restart(version,howText));
  if(install["backup"].isString())text=strings::settings::notice::followed_by(text,putgd::strings::settings::settings_window::previous_kept(QFileInfo(install["backup"].toString()).fileName()));
  Ui::success(installStatus_,text);return;
 }
 const auto error=install["error"].toObject();
 if(state!="failed"&&updated){
  const auto previous=installed["previousVersion"].toString(),version=installed["version"].toString(),time=localTime(installed["installedAt"].toString());
  Ui::success(installStatus_,switched?(howText.isEmpty()?putgd::strings::settings::settings_window::switched_from(channelWord(from),previous,channelWord(to),version,time):putgd::strings::settings::settings_window::switched_from_how(channelWord(from),previous,channelWord(to),version,howText,time))
   :(howText.isEmpty()?putgd::strings::settings::settings_window::updated_from(previous,version,time):putgd::strings::settings::settings_window::updated_from_how(previous,version,howText,time)));
  return;
 }
 Ui::feedback(installStatus_,putgd::strings::settings::settings_window::update_not_installed(error["message"].toString()),true);
}
void SettingsWindow::checkForUpdates(std::function<void(Error,QJsonObject)> done){
 Ui::feedback(updateStatus_,putgd::strings::settings::settings_window::checking());
 settings_.request("update.check",{},this,[g=QPointer<SettingsWindow>(this),done,check=++updateCheck_](Error error,QJsonObject result){
  if(!g)return;
  // A snapshot already on its way can still say "Checking…".
  g->settings_.refreshSnapshotAfter([g,done,check,error,result](Error snapshotError){
   if(!g)return;
   g->refreshUpdateStatus();
   // Every click gets an answer, but only the last one is read out.
   if(!snapshotError&&check==g->updateCheck_&&g->updateStatus_->isVisible())Ui::announce(g->updateStatus_,g->updateStatus_->text());
   if(done)done(error,result);
  });
 });
}
void SettingsWindow::refreshLoggingStatus(){
 const auto data=settings_.diagnostics();const auto logging=data["logging"].toObject();
 const auto expires=logging["debugLoggingExpiresAt"].toString();
 debugLoggingStatus_->setText(strings::settings::notice::followed_by(logging["debugLogging"].toBool()&&!expires.isEmpty()?putgd::strings::settings::settings_window::debug_on_until(localTime(expires)):debugLogging_->isChecked()?putgd::strings::settings::settings_window::debug_on():putgd::strings::settings::settings_window::debug_off(),strings::settings::settings_window::debug_never_logs()));static_cast<PreferenceCaption*>(debugLoggingStatus_)->refreshHeight();
 if(!logging["available"].toBool(true)||logging.isEmpty())logSummary_->setText(logging.isEmpty()?putgd::strings::settings::settings_window::log_status_isnt_available_yet():putgd::strings::settings::settings_window::log_folder_unavailable(logging["directory"].toString()));
 else{
  const int files=logging["files"].toInt();const auto oldest=logging["oldestRecord"].toString();const auto retention=logging["retention"].toObject();
  QStringList parts{putgd::strings::settings::settings_window::log_files(files),ByteSize::summary(logging["bytes"].toInteger())};
  if(!oldest.isEmpty())parts<<putgd::strings::settings::settings_window::oldest_record(localTime(oldest));
  if(!retention.isEmpty())parts<<putgd::strings::settings::settings_window::kept_days_up_to(retention["days"].toInt(),ByteSize::summary(retention["bytes"].toInteger()));
  logSummary_->setText(parts.join(QStringLiteral(" · ")));
 }
 logSummary_->setToolTip(logSummary_->text()+(logging["directory"].toString().isEmpty()?QString{}:"\n"+logging["directory"].toString()));
 const bool degraded=data["loggingDegraded"].toBool()||logging["degraded"].toBool();
 static const QHash<QString,QString> reasons{{"unavailable",putgd::strings::settings::settings_window::log_folder_unusable()},{"write_failed",putgd::strings::settings::settings_window::log_write_failed()},{"disk_full",putgd::strings::settings::settings_window::the_disk_is_full()},{"queue_full",putgd::strings::settings::settings_window::records_arrived_faster_than_they()}};
 const auto dropped=logging["droppedRecords"].toInteger();
 {const auto reason=reasons.value(logging["degradedReason"].toString(),logging["degradedReason"].isString()?logging["degradedReason"].toString():putgd::strings::settings::settings_window::unknown_reason());
  loggingWarning_->setText(!degraded?QString{}:dropped?putgd::strings::settings::settings_window::logging_degraded_dropped(reason,dropped):putgd::strings::settings::settings_window::logging_degraded(reason));}
 loggingWarning_->setVisible(degraded);
 const auto unclean=data["uncleanExit"].toObject();const auto last=unclean["last"].toObject();
 if(last.isEmpty())uncleanExit_->setText(unclean.isEmpty()?putgd::strings::settings::settings_window::not_available_yet():putgd::strings::settings::settings_window::none_recorded());
 else{
  const auto version=last["previousVersion"].toString();const auto when=localTime(last["previousStart"].toString());
  const auto cause=last["cause"]=="signal"?putgd::strings::settings::settings_window::ended_by_signal(last["signal"].toInt()):putgd::strings::settings::settings_window::stopped_unexpectedly();
  const auto app=version.isEmpty()?QStringLiteral("put.gd"):QStringLiteral("put.gd ")+version;
  uncleanExit_->setText(unclean["detected"].toBool()?putgd::strings::settings::settings_window::unclean_exit_this_start(app,when,cause,localTime(last["detectedAt"].toString())):putgd::strings::settings::settings_window::unclean_exit(app,when,cause,localTime(last["detectedAt"].toString())));
  Ui::role(uncleanExit_,last["cause"]=="signal"?"muted":"warning");
 }
}
void SettingsWindow::clearLogs(std::function<void(Error,QJsonObject)> done){
 clearLogs_->setEnabled(false);
 settings_.request("logs.clear",{},this,[g=QPointer<SettingsWindow>(this),done](Error error,QJsonObject result){
  if(g){
   g->clearLogs_->setEnabled(true);
   if(error)g->status(error);else{
    const int reports=result["removedReports"].toInt();
    const auto cleared=putgd::strings::settings::settings_window::logs_cleared(result["removedFiles"].toInt(),ByteSize::summary(result["removedBytes"].toInteger()));
    Ui::feedback(g->settingsReceipt_?g->settingsReceipt_:plain(g->status_),reports>0?strings::settings::notice::followed_by(cleared,strings::settings::settings_window::reports_removed(reports)):cleared);
   }
   // The log's new figures come with the next snapshot.
   g->settings_.refreshSnapshot([g,done,error,result](Error){if(g)g->refreshLoggingStatus();if(done)done(error,result);});return;
  }
  if(done)done(error,result);
 });
}
// The dialog remembers a chosen folder in preferences.diagnostics.packageFolder; an
// empty folder clears it, so packages go to <archive root>/diagnostics again.
void SettingsWindow::refreshCommandLineToolsStatus(){
 if(!commandLineToolsStatus_||!commandLineSection_)return;
 const auto cli=settings_.diagnostics()["commandLineTools"].toObject();
 const auto state=cli["state"].toString();
 if(!commandLineSection_->isVisible()){
  // Stay hidden on non-AppImage installs; reveal if diagnostics reports an AppImage state (e.g. in tests).
  if(state.isEmpty()||state=="not_appimage")return;
  commandLineSection_->setVisible(true);
  commandLineTools_->setEnabled(true);
  const QSignalBlocker block(commandLineTools_);
  commandLineTools_->setChecked(Settings::fromValidated(draft_).commandLineTools);
 }
 if(state.isEmpty()||state=="not_appimage"){commandLineToolsStatus_->hide();return;}
 const auto joinNames=[](const QJsonArray& arr){
  QStringList names;for(const auto& item:arr)if(item.isString()&&!item.toString().isEmpty())names.append(item.toString());
  return putgd::strings::list(names,putgd::strings::Conjunction::And);
 };
 QString text;
 const char* role="muted";
 if(state=="active"){
  if(cli["inPath"].toBool(true)){
   text=putgd::strings::settings::settings_window::command_line_ready();
  }else{
   text=putgd::strings::settings::settings_window::command_line_not_in_path();
   role="warning";
  }
 }else if(state=="native_installed"){
  const auto nativePaths=cli["nativePaths"].toArray();
  const auto firstPath=nativePaths.isEmpty()?QStringLiteral("/usr/bin/putgd"):nativePaths.first().toString();
  text=putgd::strings::settings::settings_window::command_line_native_installed(firstPath);
  role="warning";
 }else if(state=="conflict"){
  const auto names=joinNames(cli["conflictNames"].toArray());
  text=putgd::strings::settings::settings_window::command_line_conflict(names.isEmpty()?QStringLiteral("putgd"):names);
  role="warning";
 }else if(state=="disabled"){
  const auto preserved=joinNames(cli["preservedNames"].toArray());
  if(!preserved.isEmpty()){
   text=putgd::strings::settings::settings_window::command_line_disabled_preserved(preserved);
   role="warning";
  }else{
   text=putgd::strings::settings::settings_window::command_line_disabled();
  }
 }else if(state=="skipped_isolated"){
  text=putgd::strings::settings::settings_window::command_line_isolated();
 }else if(state=="error"){
  const auto message=cli["error"].toObject()["message"].toString();
  text=message.isEmpty()?putgd::strings::settings::settings_window::command_line_error():message;
  role="error";
 }
 Ui::role(commandLineToolsStatus_,role);
 commandLineToolsStatus_->setText(text);
 commandLineToolsStatus_->setVisible(!text.isEmpty());
 static_cast<PreferenceCaption*>(commandLineToolsStatus_)->refreshHeight();
}
void SettingsWindow::choosePackageFolder(const QString& folder){
 auto preferences=draft_["preferences"].toObject();auto diagnostics=preferences["diagnostics"].toObject();
 diagnostics["debugLogging"]=debugLogging_->isChecked();diagnostics["packageFolder"]=folder.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(folder);
 preferences["diagnostics"]=diagnostics;draft_["preferences"]=preferences;queueEdit(debugLogging_,"/preferences/diagnostics");
}
void SettingsWindow::openDiagnosticsPackage(const QString& operationId){
 auto* dialog=static_cast<DiagnosticsPackageDialog*>(packageDialog_.data());
 if(!dialog){dialog=new DiagnosticsPackageDialog(settings_,this);dialog->folderChosen=[this](const QString& folder){choosePackageFolder(folder);};packageDialog_=dialog;}
 dialog->setScope(operationId,candidate()["preferences"].toObject()["diagnostics"].toObject()["packageFolder"].toString());
 dialog->open();dialog->raise();dialog->activateWindow();
 dialog->openToFit();
}
QJsonObject SettingsWindow::diagnosticsState()const{
 const auto logging=settings_.diagnostics()["logging"].toObject();
 QJsonObject state{{"debugLogging",QJsonObject{{"enabled",debugLogging_->isChecked()},{"expiresAt",logging["debugLoggingExpiresAt"]},{"text",debugLoggingStatus_->text()}}},
  {"logs",QJsonObject{{"files",logging["files"]},{"bytes",logging["bytes"]},{"oldestRecord",logging["oldestRecord"]},{"text",logSummary_->text()}}},
  {"loggingDegraded",QJsonObject{{"degraded",loggingWarning_->isVisible()||settings_.diagnostics()["loggingDegraded"].toBool()},{"text",loggingWarning_->text()}}},
  {"uncleanExit",QJsonObject{{"last",settings_.diagnostics()["uncleanExit"].toObject()["last"]},{"text",uncleanExit_->text()}}},
  {"autosave",autosaveText()},{"desktopSupport",QJsonObject{{"expanded",findChild<QToolButton*>("desktopSupportDetailsToggle")->isChecked()},{"details",settings_.diagnostics()}}}};
 auto* dialog=static_cast<DiagnosticsPackageDialog*>(packageDialog_.data());
 state["package"]=dialog&&dialog->isVisible()?dialog->state():QJsonObject{{"open",false}};
 return state;
}
bool SettingsWindow::chooseOutputFolder(QLineEdit* field){
 return folderChooser_->open({FileDialog::Mode::Folder,putgd::strings::core::window::title(putgd::strings::settings::settings_window::choose_output_folder_title()),field->text(),{},{}},[this,field=QPointer<QLineEdit>(field)](const FileDialog::Result& result){if(field)outputFolderChosen(field,result);});
}
// A cancel says nothing; a failure is not a cancel: it is shown under the row
// whose Browse… opened it, the folder unchanged, with Try again.
void SettingsWindow::outputFolderChosen(QLineEdit* field,const FileDialog::Result& result){
 if(auto* failure=chooserFailures_.value(field)){failure->setVisible(result.failed());if(result.failed())failure->findChild<QLabel*>()->setText(chooserFailureText(result));}
 if(result.chosen()){field->setText(result.path);queueEdit(field);}
}
void SettingsWindow::folderChooserFinished(const QString& dialog,const QString& field,const FileDialog::Result& result){
 if(dialog=="diagnosticsFolder"){if(auto* package=static_cast<DiagnosticsPackageDialog*>(packageDialog_.data()))package->chooserFinished(result);return;}
 if(auto* target=field.isEmpty()||field=="root"?root_:folders_.value(field))outputFolderChosen(target,result);
}
void SettingsWindow::fileDialogCommand(const QString& dialog,const QString& action,const QString& field,std::function<void(Error,QJsonObject)> reply){
 // #259: the folder choosers as their buttons open them; the reply is the chooser's state.
 FileDialog* chooser=folderChooser_;
 if(dialog=="sftpKey"){
  // #1892: Choose… beside SSH key, for the SFTP destination shown in Destinations.
  auto* choose=findControl<QPushButton*>("sftpChooseKey");
  if(action=="open"&&(!destinationPage_||!destinationPage_->isVisible()||providerType_->currentData()!=SftpPanel::provider()||!choose||!choose->isVisibleTo(destinationPage_))){reply({"sftp_not_selected",putgd::strings::settings::settings_window::show_sftp_first(),{}},{});return;}
  chooser=&sftpPanel_->keyChooser();
  if(action=="open"&&chooser->isOpen()){reply({"file_dialog_open",putgd::strings::settings::settings_window::choose_the_ssh_key_file(),{}},chooser->state());return;}
  if(action=="open")sftpPanel_->chooseKey();
 }else if(dialog=="gcsKey"){
  // #2339: Import key file… beside Service account key, for the GCS destination shown in Destinations.
  auto* choose=findControl<QPushButton*>("gcsImportKey");
  if(action=="open"&&(!destinationPage_||!destinationPage_->isVisible()||providerType_->currentData()!=gcs::providerId||!choose||!choose->isVisibleTo(destinationPage_))){reply({"gcs_not_selected",putgd::strings::settings::settings_window::show_gcs_first(),{}},{});return;}
  chooser=&gcsPanel_->keyChooser();
  if(action=="open"&&chooser->isOpen()){reply({"file_dialog_open",putgd::strings::settings::settings_window::import_service_account_json_is(),{}},chooser->state());return;}
  if(action=="open")gcsPanel_->chooseKeyFile();
 }else if(dialog=="gdriveClient"){
  // #2346: Import JSON file… beside OAuth client JSON, for the Google Drive destination shown in Destinations.
  auto* choose=findControl<QPushButton*>("gdriveImportClient");
  if(action=="open"&&(!destinationPage_||!destinationPage_->isVisible()||providerType_->currentData()!=gdrive::providerId||!choose||!choose->isVisibleTo(destinationPage_))){reply({"gdrive_not_selected",putgd::strings::settings::settings_window::show_gdrive_first(),{}},{});return;}
  chooser=&gdrivePanel_->clientChooser();
  if(action=="open"&&chooser->isOpen()){reply({"file_dialog_open",putgd::strings::settings::settings_window::import_google_oauth_client_json(),{}},chooser->state());return;}
  if(action=="open")gdrivePanel_->chooseClientFile();
 }else if(dialog=="diagnosticsFolder"){
  auto* package=static_cast<DiagnosticsPackageDialog*>(packageDialog_.data());
  if(!package||!package->isVisible()){reply({"diagnostics_dialog_closed",putgd::strings::settings::settings_window::open_create_diagnostics_package_first(),{}},{});return;}
  chooser=&package->folderDialog();
  if(action=="open"&&!chooser->isOpen())package->chooseFolder();
 }else if(action=="open"&&!chooser->isOpen()){
  QLineEdit* target=field.isEmpty()||field=="root"?root_:folders_.value(field);
  if(!target){reply({"invalid_request",putgd::strings::settings::settings_window::field_is_root_images_videos(),{}},{});return;}
  showPage("Output");chooseOutputFolder(target);
 }else if(action=="open"){reply({"file_dialog_open",putgd::strings::settings::settings_window::chooser_already_open(),{}},chooser->state());return;}
 if(action=="cancel")chooser->cancel();
 reply({},chooser->state());
}
void SettingsWindow::diagnosticsCommand(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply){
 const auto action=params["action"].toString();
 auto* dialog=static_cast<DiagnosticsPackageDialog*>(packageDialog_.data());const bool open=dialog&&dialog->isVisible();
 auto withState=[g=QPointer<SettingsWindow>(this),reply](Error error,QJsonObject result){if(!g){reply(error,result);return;}auto state=g->diagnosticsState();if(!result.isEmpty())state["result"]=result;reply(error,state);};
 if(action=="inspect"){reply({},diagnosticsState());return;}
 if(action=="setDesktopDetails"){if(!params["enabled"].isBool()){reply({"invalid_request",putgd::strings::settings::settings_window::set_desktop_details_takes(),{}},{});return;}showPage("Advanced");findChild<QToolButton*>("desktopSupportDetailsToggle")->setChecked(params["enabled"].toBool());reply({},diagnosticsState());return;}
 if(action=="copyDetails"){findChild<QPushButton*>("copyDesktopDetails")->click();reply({},diagnosticsState());return;}
 if(action=="showConfigFolder"){host::showInFolder(settings_.path(),[withState](const QJsonObject& result){withState(result["opened"].toBool()?Error{}:Error{"folder_open_failed",putgd::strings::settings::settings_window::config_reveal_failed(),{}},result);});return;}
 if(action=="refreshDesktopSupport"){settings_.refreshSnapshot([g=QPointer<SettingsWindow>(this),withState](Error error){if(g)g->refreshDiagnostics();withState(error,{});});return;}
 if(action=="setDebugLogging"){
  if(!params["enabled"].isBool()){reply({"invalid_request",putgd::strings::settings::settings_window::setdebuglogging_takes_enabled(),{}},{});return;}
  // The checkbox autosaves like any setting; inspect shows when the resident accepted it.
  showPage("Advanced");debugLogging_->setChecked(params["enabled"].toBool());flushAutosave();refreshLoggingStatus();reply({},diagnosticsState());return;
 }
 if(action=="clearLogs"){showPage("Advanced");clearLogs(withState);return;}
 if(action=="openPackage"){showPage("Advanced");openDiagnosticsPackage(params["operation"].toString());dialog=static_cast<DiagnosticsPackageDialog*>(packageDialog_.data());if(params.contains("includeNames"))dialog->setIncludeNames(params["includeNames"].toBool());dialog->whenPreviewed([withState](Error error,QJsonObject){withState(error,{});});return;}
 if(!open){reply({"diagnostics_dialog_closed",putgd::strings::settings::settings_window::open_package_first(),{}},{});return;}
 if(action=="setPackage"){
  if(params.contains("folder"))if(auto error=dialog->setFolder(params["folder"].toString(),true)){reply(error,{});return;}
  if(params.contains("includeNames"))dialog->setIncludeNames(params["includeNames"].toBool());
  if(params.contains("upload"))if(auto error=dialog->setUpload(params["upload"].toBool())){reply(error,diagnosticsState());return;}
  dialog->whenPreviewed([withState](Error error,QJsonObject){withState(error,{});});return;
 }
 if(action=="savePackage"){
  // An upload can take minutes: answer once it starts; inspect shows saving until it ends.
  if(dialog->uploading()){
   auto answered=std::make_shared<bool>(false);
   dialog->save([answered,withState](Error error,QJsonObject){if(std::exchange(*answered,true))return;withState(error,{});});
   if(!std::exchange(*answered,true))reply({},diagnosticsState());return;
  }
  dialog->save([withState](Error error,QJsonObject){withState(error,{});});return;
 }
 if(action=="showInFolder"){dialog->reveal(withState);return;}
 if(action=="closePackage"){dialog->reject();reply({},diagnosticsState());return;}
 reply({"invalid_request",putgd::strings::settings::settings_window::unknown_diagnostics_action(),{}},{});
}
Error SettingsWindow::moveSelectedDestination(int delta,const QString& profileId,QJsonObject& result){
 if(!profileId.isEmpty()){const int index=profileOrder().indexOf(profileId);if(index<0)return {"profile_not_found",putgd::strings::settings::settings_window::no_destination_with_id(),{{"profileId",profileId}}};if(index!=profile_->currentIndex())profile_->setCurrentIndex(index);}
 const int from=profile_->currentIndex();if(from<0)return {"destination_not_selected",putgd::strings::settings::settings_window::select_destination_first(),{}};
 if(auto error=moveDestination(from,from+delta))return error;
 result={{"selected",profileId_->text()},{"order",QJsonArray::fromStringList(profileOrder())},{"saving",queued("order")}};return {};
}
void SettingsWindow::restoreReorderBaseline(){
 if(!std::exchange(reorderPending_,false))return;
 saveQueue_.erase(std::remove_if(saveQueue_.begin(),saveQueue_.end(),[](const SaveOperation& op){return op.key=="order";}),saveQueue_.end());
 showFileOrder();
}
// The order the file has now, with each destination only this window has (an add not saved yet)
// kept after the one it follows here (#1713).
void SettingsWindow::showFileOrder(){
 // Only destinations this window knows as saved take the file's places: a row added here keeps
 // its place even when another client has since saved a destination under the same ID.
 QSet<QString> known;for(const auto& value:baseDocument_["profiles"].toArray())known.insert(value.toObject()["id"].toString());
 QStringList order;for(const auto& value:acceptedDocument()["profiles"].toArray())if(const auto id=value.toObject()["id"].toString();known.contains(id))order.append(id);
 const auto shown=profileOrder();
 for(int i=0;i<shown.size();++i)if(!order.contains(shown[i])){int at=0;for(int j=i-1;j>=0;--j)if(const int k=order.indexOf(shown[j]);k>=0){at=k+1;break;}order.insert(at,shown[i]);}
 QStringList wanted;for(const auto& id:std::as_const(order))if(shown.contains(id))wanted.append(id);
 if(wanted!=shown)applyProfileOrder(order);
}
qint64 SettingsWindow::displayUnit(const QString& key){return key=="imagePixels"?1000000:key=="maxFileBytes"||key=="maxBatchBytes"||key=="pendingArtifactBytes"?ByteSize::GiB:key.endsWith("Bytes")?ByteSize::MiB:1;}
// #1675, #1676: a Region or Endpoint saved before today's rules shows its problem when the
// destination opens, with the Endpoint row in view. Region feedback is updateRegionFeedback's;
// an Endpoint path is refused on every host.
void SettingsWindow::showS3SettingsProblems(){
 // Another destination: forget the scroll and close the sections this opened by itself, so
 // they don't stay open for B2, Proton Drive or another S3 destination.
 auto* field=s3_["endpoint"];
 if(field->property("shownFor")!=profileId_->text()){
  field->setProperty("shownFor",profileId_->text());field->setProperty("revealedFor",{});
  for(const auto* name:{"customEndpoint","advancedSettings"})if(auto* toggle=findControl<QAbstractButton*>(name);toggle&&toggle->property("openedForProblem").toBool()){toggle->setProperty("openedForProblem",false);toggle->setChecked(false);}
 }
 updateRegionFeedback();
 const auto endpoint=providerType_->currentData()=="s3"?s3EndpointProblem(s3_["endpoint"]->text()):QString();
 if(endpoint.isEmpty())return;
 // findControl: the destination page may live in the main window, outside this one.
 for(const auto* name:{"advancedSettings","customEndpoint"})if(auto* toggle=findControl<QAbstractButton*>(name);toggle&&!toggle->isChecked()){toggle->setChecked(true);toggle->setProperty("openedForProblem",true);}
 // Scrolled into view once per destination shown, after the opened section is laid out; a later
 // reload, such as after saving another field, leaves the page where the user put it.
 if(s3_["endpoint"]->property("revealedFor")==profileId_->text())return;
 QTimer::singleShot(0,this,[this,id=profileId_->text()]{auto* field=s3_["endpoint"];if(profileId_->text()!=id||!field->isVisible())return;
  for(auto* parent=field->parentWidget();parent;parent=parent->parentWidget())if(auto* area=qobject_cast<QScrollArea*>(parent)){if(area->widget()&&area->widget()->layout())area->widget()->layout()->activate();if(auto* label=errors_.value(field))area->ensureWidgetVisible(label,0,Ui::scaled(24));area->ensureWidgetVisible(field,0,Ui::scaled(24));field->setProperty("revealedFor",id);break;}});
}
void SettingsWindow::inlineError(QWidget* control,const QString& message){if(!control)return;if(control==root_)if(auto* hint=findChild<QLabel*>("archiveRootHint"))hint->setVisible(message.isEmpty()&&(root_->text().isEmpty()||!QDir::isAbsolutePath(root_->text())));control->setProperty("invalid",!message.isEmpty());if(!message.isEmpty())updateResourceLimits();control->style()->unpolish(control);control->style()->polish(control);if(auto* label=errors_.value(control)){Ui::role(label,"error");label->setText(message);label->setVisible(!message.isEmpty());}const auto description=control->property("settingDescription").isValid()?control->property("settingDescription").toString():control->toolTip();control->setAccessibleDescription(message.isEmpty()?description:description+"\n"+message);}
// #1704: every edit becomes one operation in a single queue. A destination's edits merge into one
// operation keyed by its ID; the order, a removal and each setting are operations of their own.
// One request is in flight at a time, and each operation is applied to the latest accepted
// document when it is sent.
// The style row shows with Random names; length and characters only for Random characters.
void SettingsWindow::showRandomNameRows(){
 if(!namingForm_)return;
 const auto rowOf=[this](QWidget* widget){while(widget&&namingForm_->indexOf(widget)<0)widget=widget->parentWidget();return widget;};
 const bool random=naming_->currentData()=="generated";const bool string=random&&randomStyle_->currentData()=="string";
 if(auto* row=rowOf(randomStyle_))namingForm_->setRowVisible(row,random);
 for(QWidget* control:{static_cast<QWidget*>(randomLength_),static_cast<QWidget*>(randomUppercase_),static_cast<QWidget*>(randomDigits_)})if(auto* row=rowOf(control))namingForm_->setRowVisible(row,string);
 // #2151: Random names reads none of the templates, so their disclosure hides; they stay saved.
 if(auto* row=rowOf(patternRow_))namingForm_->setRowVisible(row,!random);
 if(auto* row=rowOf(patternPanel_))namingForm_->setRowVisible(row,!random&&patternToggle_&&patternToggle_->isChecked());
 emit viewStateChanged();
}
void SettingsWindow::queueEdit(QWidget* control,QString path){
 if(loading_||resetting_||!typingPause_)return;
 if(path.isEmpty())path=control->property("configPath").toString();
 if(path.isEmpty())return;
 if(control&&control==typingControl_){typingPause_->stop();typingControl_=nullptr;}
 if(path.startsWith("/actions/")&&!path.endsWith("/shortcut")){
  const auto action=path.split('/')[2];if(useCaptureDefault_.contains(action)){const QSignalBlocker block(useCaptureDefault_[action]);useCaptureDefault_[action]->setChecked(false);queueCaptureEdit(control);return;}
 }
 static const QString destination=QStringLiteral("/profiles/{profile}");
 if(path==destination||path.startsWith(destination+"/")){queueDestinationEdit(control,path.mid(destination.size()+1));return;}
 if(path=="/profiles"){queueOrder();return;}
 queueGlobal(path,{path},control);
}
bool SettingsWindow::queued(const QString& key)const{
 const auto touches=[&key](const SaveOperation& op){if(op.key==key)return true;for(auto it=op.values.cbegin();it!=op.values.cend();++it)if(it.key().startsWith('/')&&within(key,it.key()))return true;return false;};
 return (saving_&&touches(sending_))||std::any_of(saveQueue_.cbegin(),saveQueue_.cend(),touches);
}
void SettingsWindow::enqueue(SaveOperation op){
 for(auto& queuedOp:saveQueue_)if(queuedOp.key==op.key){queuedOp=std::move(op);checkQueue();return;}
 saveQueue_.append(std::move(op));checkQueue();
}
// An operation that goes back after a refusal or a failure goes first, merged under any newer
// one for the same key: the newer values win and the older one's other values are kept, so there
// is never more than one operation per key.
void SettingsWindow::requeue(SaveOperation op){
 for(int i=0;i<saveQueue_.size();++i)if(saveQueue_[i].key==op.key){op=merged(std::move(op),saveQueue_.takeAt(i));break;}
 saveQueue_.prepend(std::move(op));checkQueue();
}
SettingsWindow::SaveOperation SettingsWindow::merged(SaveOperation older,const SaveOperation& newer)const{
 using Kind=SaveOperation::Kind;
 if(older.kind!=newer.kind||older.kind==Kind::Order)return newer;
 for(auto it=newer.values.cbegin();it!=newer.values.cend();++it){
  const auto& path=it.key();
  for(auto o=older.values.begin();o!=older.values.end();)if(within(o.key(),path)){older.controls.remove(o.key());o=older.values.erase(o);}else ++o;
  QString around;bool nested=false;for(auto o=older.values.cbegin();o!=older.values.cend();++o)if(within(path,o.key())){around=o.key();nested=true;}
  if(nested)older.values[around]=withValue(older.values.value(around),pathParts(path.mid(around.size())),0,it.value());else older.values[path]=it.value();
  if(newer.controls.contains(path))older.controls[path]=newer.controls.value(path);
 }
 if(older.kind==Kind::Fields){
  const auto touched=[&newer](const QString& group){for(const auto& field:group.split('+'))for(auto it=newer.values.cbegin();it!=newer.values.cend();++it)if(within(field,it.key())||within(it.key(),field))return true;return false;};
  older.profile=newer.profile;
  older.stripped.erase(std::remove_if(older.stripped.begin(),older.stripped.end(),touched),older.stripped.end());
  for(const auto& group:newer.stripped)if(!older.stripped.contains(group))older.stripped.append(group);
  older.probing.erase(std::remove_if(older.probing.begin(),older.probing.end(),touched),older.probing.end());
 }
 return older;
}
void SettingsWindow::checkQueue(){
 for(int i=0;i<saveQueue_.size();++i)for(int j=i+1;j<saveQueue_.size();){
  if(saveQueue_[j].key!=saveQueue_[i].key){++j;continue;}
  Q_ASSERT_X(false,"SettingsWindow","two save operations for one key");
  // A release build merges them, the later one's values winning, rather than send both.
  saveQueue_[i]=merged(std::move(saveQueue_[i]),saveQueue_.takeAt(j));
 }
}
bool SettingsWindow::acceptedHas(const QString& id)const{for(const auto& value:acceptedDocument()["profiles"].toArray())if(value.toObject()["id"]==id)return true;return false;}
// A route that names a destination the resident doesn't have yet waits until it does.
// An operation that sets an action to inherit the default output.
bool SettingsWindow::setsInheritance(const SaveOperation& op){
 for(auto it=op.values.cbegin();it!=op.values.cend();++it)if(it.key().startsWith("/actions/")&&((it.key().endsWith("/destination")&&it.value()==QJsonValue("default"))||it.value().toObject().value("destination")==QJsonValue("default")))return true;
 return false;
}
bool SettingsWindow::waitsForDestination(const SaveOperation& op,const QJsonObject& accepted)const{
 // A removal whose add's answer was lost waits until the file has been read again.
 if(op.kind==SaveOperation::Kind::Remove)return op.reconciling;
 // A Cloudflare R2 destination is added, or switched to, only once Account ID, Jurisdiction and
 // Bucket are valid (#1699): nothing the resident must refuse is sent, and its routes wait with it.
 const auto held=[this](const SaveOperation& fields){return fields.kind==SaveOperation::Kind::Fields&&fields.profile["provider"]==r2::providerId&&(fields.adding||fields.values.contains(QString()))&&!localProblem(fields.profile,r2Group()).isEmpty();};
 if(op.kind==SaveOperation::Kind::Fields)return held(op);
 if(op.kind!=SaveOperation::Kind::Global)return false;
 // An action set to inherit the default output waits while that default output is still queued.
 if(!accepted.value("captureDefaults").isObject()&&setsInheritance(op)&&std::any_of(saveQueue_.cbegin(),saveQueue_.cend(),[](const SaveOperation& other){return other.key=="routing:/captureDefaults";}))return true;
 QSet<QString> ids;for(const auto& value:accepted["profiles"].toArray())ids.insert(value.toObject()["id"].toString());
 // A route to a destination whose switch to Cloudflare R2 waits, waits too: captures never follow
 // it to the service it is leaving.
 for(const auto& queuedOp:std::as_const(saveQueue_))if(held(queuedOp))ids.remove(queuedOp.id);
 for(auto it=op.values.cbegin();it!=op.values.cend();++it){
  QString id;if(it.key()=="/captureDefaults")id=it.value().toObject()["profileId"].toString();else if(it.key().startsWith("/actions/")||it.key().startsWith("/captureDefaults/")){if(it.key().endsWith("/profileId"))id=it.value().toString();else if(it.value().isObject())id=it.value().toObject()["profileId"].toString();}
  if(!id.isEmpty()&&!ids.contains(id))return true;
 }
 return false;
}
// #1704: an edit applies to a destination the resident has, an add to one it doesn't. An edit of a
// destination removed elsewhere is dropped and said so; an add whose ID was taken elsewhere is
// renamed first.
bool SettingsWindow::meetsPreconditions(SaveOperation& op){
 // A removal of an add that was in flight goes only if that add was saved.
 if(op.kind==SaveOperation::Kind::Remove){
  if(!op.adding)return true;
  // An add whose outcome was unknown: removed only if the file holds exactly what was sent.
  if(op.profile.isEmpty())return false;
  for(const auto& value:acceptedDocument()["profiles"].toArray())if(value.toObject()["id"]==op.id&&value.toObject()==op.profile){op.adding=false;return true;}
  return false;
 }
 if(op.kind!=SaveOperation::Kind::Fields)return true;
 const bool has=acceptedHas(op.id);
 if(!op.adding&&!has){
  QString label=op.profile["label"].toString();if(label.isEmpty())label=op.id;
  const auto message=putgd::strings::settings::settings_window::removed_elsewhere(label);
  if(!removedElsewhere_.contains(message))removedElsewhere_.append(message);
  for(auto it=notSaved_.begin();it!=notSaved_.end();)if(it.key().startsWith(op.id+"|"))it=notSaved_.erase(it);else ++it;
  dropRoutesTo(op.id);answered_=true;return false;
 }
 if(op.adding&&has){
  QStringList taken=profileOrder();for(const auto& value:acceptedDocument()["profiles"].toArray())taken.append(value.toObject()["id"].toString());
  QString fresh;for(int n=2;fresh.isEmpty()||taken.contains(fresh);++n)fresh=op.id.left(60)+"-"+QString::number(n);
  const auto from=op.id;renameAddedDestination(from,fresh);
  for(const auto& queuedOp:std::as_const(saveQueue_))if(queuedOp.key=="destination:"+fresh)op=merged(std::move(op),queuedOp);
  saveQueue_.erase(std::remove_if(saveQueue_.begin(),saveQueue_.end(),[&fresh](const SaveOperation& queuedOp){return queuedOp.key=="destination:"+fresh;}),saveQueue_.end());
  // The draft and every queued operation are renamed; this one, taken out of the queue, too.
  const auto renamed=[&](QJsonObject profile){profile["id"]=fresh;auto credentials=profile["credentials"].toObject();const auto reference=credentials["reference"].toString();if(reference.endsWith("/"+from)){credentials["reference"]=reference.chopped(from.size())+fresh;profile["credentials"]=credentials;}return profile;};
  op.id=fresh;op.key="destination:"+fresh;op.profile=renamed(op.profile);if(op.values.contains(QString()))op.values[QString()]=renamed(op.values.value(QString()).toObject());
 }
 return true;
}
// A new destination's ID, taken elsewhere before it was saved, changes everywhere this window holds it.
void SettingsWindow::renameAddedDestination(const QString& from,const QString& to){
 const auto renamed=[&](QJsonObject profile){profile["id"]=to;auto credentials=profile["credentials"].toObject();const auto reference=credentials["reference"].toString();if(reference.endsWith("/"+from)){credentials["reference"]=reference.chopped(from.size())+to;profile["credentials"]=credentials;}return profile;};
 auto profiles=draft_["profiles"].toArray();for(int i=0;i<profiles.size();++i)if(profiles[i].toObject()["id"]==from)profiles[i]=renamed(profiles[i].toObject());draft_["profiles"]=profiles;
 auto actions=draft_.value("actions").toObject();for(auto it=actions.begin();it!=actions.end();++it){auto action=it.value().toObject();if(action.value("profileId")==QJsonValue(from)){action["profileId"]=to;it.value()=action;}}draft_["actions"]=actions;
 if(auto capture=draft_.value("captureDefaults").toObject();capture.value("profileId")==QJsonValue(from)){capture["profileId"]=to;draft_["captureDefaults"]=capture;}
 // Its editor, and every service it retains to switch back to, keep references made from the new ID.
 const auto moved=[&](QString reference){return reference.endsWith("/"+from)?reference.chopped(from.size())+to:reference;};
 for(int i=0;i<profileEditors_.size();++i){auto editor=profileEditors_[i].toObject();if(editor["id"]!=from)continue;editor["id"]=to;editor["reference"]=moved(editor["reference"].toString());
  auto providers=editor["providers"].toObject();for(auto it=providers.begin();it!=providers.end();++it){auto retained=it.value().toObject();auto credentials=retained["credentials"].toObject();if(credentials.contains("reference")&&credentials["reference"].isString())credentials["reference"]=moved(credentials["reference"].toString());retained["credentials"]=credentials;auto inner=retained["editor"].toObject();if(inner.contains("reference")){inner["reference"]=moved(inner["reference"].toString());if(inner.contains("id"))inner["id"]=to;retained["editor"]=inner;}it.value()=retained;}
  editor["providers"]=providers;profileEditors_[i]=editor;}
 {const QScopedValueRollback quiet(loading_,true);
  for(auto* combo:QList<QComboBox*>{profile_,captureProfile_}+actionProfiles_.values())if(const int index=combo->findData(from);index>=0)combo->setItemData(index,to);
  if(profileId_->text()==from){profileId_->setText(to);if(reference_->text().endsWith("/"+from))reference_->setText(reference_->text().chopped(from.size())+to);}}
 for(auto& op:saveQueue_){
  if(op.id==from&&op.kind==SaveOperation::Kind::Fields){op.id=to;op.key="destination:"+to;op.profile=renamed(op.profile);if(op.values.contains(QString()))op.values[QString()]=renamed(op.values.value(QString()).toObject());}
  op.order.replaceInStrings(QRegularExpression("^"+QRegularExpression::escape(from)+"$"),to);
  for(auto it=op.values.begin();it!=op.values.end();++it){if(it.value()==QJsonValue(from)&&it.key().endsWith("/profileId"))it.value()=to;else if(it.value().isObject()&&it.value().toObject()["profileId"]==from){auto object=it.value().toObject();object["profileId"]=to;it.value()=object;}}
 }
 QMap<QString,QString> keys;for(auto it=notSaved_.cbegin();it!=notSaved_.cend();++it)keys.insert(it.key().startsWith(from+"|")?to+it.key().mid(from.size()):it.key(),it.value());notSaved_=keys;
 refreshDestinationList();
}
void SettingsWindow::queueDestinationEdit(QWidget* control,const QString& edited){
 if(profileIndex_<0)return;
 if(providerType_->currentData()=="proton-drive")updateProtonAccountDisplay();
 const auto profile=editedProfile();const auto id=profile["id"].toString();if(id.isEmpty())return;
 // #2079: an edited connection is untested for Encrypted links until its own Test passes.
 if(edited!="encrypt")loadEncryptPanel(true);
 // A destination switched to another service here isn't saved field by field: until its new service
 // is saved, each edit sends all of it, so a field never lands in the old service's settings.
 // Only a service changed in this window counts: one another writer changed is never undone from here.
 QString path=edited;for(const auto& value:acceptedDocument()["profiles"].toArray())if(value.toObject()["id"]==id){if(!serviceSwitched_.contains(id))continue;
  // The switch is done once the file has the service it was switched to. Only an edit of that service
  // sends all of it; a form rebuilt to another service drops the mark (#1699).
  if(value.toObject()["provider"]==serviceSwitched_.value(id)||profile["provider"]!=serviceSwitched_.value(id))serviceSwitched_.remove(id);else path.clear();}
 const QString key="destination:"+id;
 SaveOperation op;op.kind=SaveOperation::Kind::Fields;op.key=key;op.id=id;op.adding=!acceptedHas(id);
 for(const auto& queuedOp:std::as_const(saveQueue_))if(queuedOp.key==key)op=queuedOp;
 // Groups held back for another service don't hold back this one's fields (#1699).
 if(op.profile["provider"]!=profile["provider"]){op.stripped.clear();op.probing.clear();}
 op.profile=profile;
 const auto group=fieldGroup(path,profile["provider"].toString());
 // An edit that sends the whole destination is a new value for its own field too: an earlier refusal
 // no longer holds that field back (#3105).
 if(path!=edited){const auto own=fieldGroup(edited,profile["provider"].toString()).join('+');notSaved_.remove(id+"|"+own);op.stripped.removeAll(own);}
 // A service that saves its settings together sends a new value for each of them, also for one refused
 // by its name (#3105).
 for(const auto& refused:notSaved_.keys())if(const auto held=refused.section('|',1);!edited.isEmpty()&&refused.startsWith(id+"|")&&held.startsWith(edited+"/")){
  const auto fields=held.split('+');if(std::all_of(fields.cbegin(),fields.cend(),[&](const QString& field){return within(field,edited);})){notSaved_.remove(refused);op.stripped.removeAll(held);}}
 // A group this edit contains that can't be saved as typed keeps its accepted value: it is never
 // sent, it never blocks another destination, and it is named until it is fixed (#1701).
 bool blocked=false;
 for(const auto& checked:fieldGroups(profile["provider"].toString())){
  if(!std::any_of(checked.cbegin(),checked.cend(),[&](const QString& field){return within(field,path);}))continue;
  const auto groupKey=id+"|"+checked.join('+');
  if(const auto problem=localProblem(profile,checked);!problem.isEmpty()){notSaved_[groupKey]=problem;if(checked==group)blocked=true;}
  else notSaved_.remove(groupKey);
 }
 if(blocked){for(const auto& field:group){op.values.remove(field);op.controls.remove(field);}}
 else{
  notSaved_.remove(id+"|"+group.join('+'));notSaved_.remove(id+"|*");op.stripped.removeAll(group.join('+'));op.probing.removeAll(group.join('+'));
  SaveOperation edit;edit.kind=op.kind;edit.profile=profile;for(const auto& field:group){edit.values[field]=valueAt(profile,pathParts(field));edit.controls[field]=control;}
  op=merged(std::move(op),edit);
 }
 enqueue(std::move(op));
 if(!blocked&&!formOwnsFeedback(control))inlineError(control,{});
 dirty();drainSaves();refreshDestinationList();
 if(updateProviderVisibility_)updateProviderVisibility_();
}
// SAVED: the file had this destination when the draft was made, so one removed since stays removed.
void SettingsWindow::queueWholeDestination(const QString& id,QWidget* control,bool saved){
 QJsonObject profile;const auto profiles=draft_["profiles"].toArray();
 for(int i=0;i<profiles.size();++i)if(profiles[i].toObject()["id"]==id)profile=i==profileIndex_?editedProfile():profiles[i].toObject();
 if(profile.isEmpty())return;
 const QString key="destination:"+id;
 // A removal of the same ID not sent yet is replaced by this; one in flight lands first, so this adds.
 saveQueue_.erase(std::remove_if(saveQueue_.begin(),saveQueue_.end(),[&](const SaveOperation& op){return op.kind==SaveOperation::Kind::Remove&&op.id==id;}),saveQueue_.end());
 SaveOperation op;op.kind=SaveOperation::Kind::Fields;op.key=key;op.id=id;op.adding=!saved&&(!acceptedHas(id)||removalInFlight(id));
 for(const auto& queuedOp:std::as_const(saveQueue_))if(queuedOp.key==key)op=queuedOp;
 op.profile=profile;op.values.clear();op.controls.clear();op.probing.clear();op.values[QString()]=profile;op.controls[QString()]=control;
 notSaved_.remove(id+"|*");
 for(const auto& checked:fieldGroups(profile["provider"].toString())){const auto groupKey=id+"|"+checked.join('+');if(const auto problem=localProblem(profile,checked);!problem.isEmpty())notSaved_[groupKey]=problem;else notSaved_.remove(groupKey);}
 enqueue(std::move(op));dirty();drainSaves();
}
// The destination and its queued edits go. The routes the file still has on it fall back when the
// removal is sent; a route the user chose to it is now the form's, no destination. An add that was
// never sent is only dropped here: nothing of it is in the file, and an ID used meanwhile by
// someone else is never removed.
void SettingsWindow::queueRemoval(const QString& id){
 using Kind=SaveOperation::Kind;
 const bool addInFlight=saving_&&sending_.kind==Kind::Fields&&sending_.id==id&&sending_.adding,saved=acceptedHas(id)&&!addInFlight;
 saveQueue_.erase(std::remove_if(saveQueue_.begin(),saveQueue_.end(),[&](const SaveOperation& op){return op.kind==Kind::Fields&&op.id==id;}),saveQueue_.end());
 for(auto it=notSaved_.begin();it!=notSaved_.end();)if(it.key().startsWith(id+"|"))it=notSaved_.erase(it);else ++it;
 // A queued route to it is cancelled: the route stays what the file has, with nothing queued.
 saveQueue_.erase(std::remove_if(saveQueue_.begin(),saveQueue_.end(),[&](const SaveOperation& op){return op.key.startsWith("routing:")&&std::any_of(op.values.cbegin(),op.values.cend(),[&](const QJsonValue& value){return value==QJsonValue(id)||(value.isObject()&&value.toObject().value("profileId")==QJsonValue(id));});}),saveQueue_.end());
 if(!saved&&!addInFlight){dirty();drainSaves();return;}
 SaveOperation op;op.kind=Kind::Remove;op.key="remove:"+id;op.id=id;op.adding=addInFlight;
 enqueue(std::move(op));dirty();drainSaves();
}
// An add the resident refused outright, with nothing of it queued or in flight to try again.
bool SettingsWindow::refusedAdd(const QString& id)const{
 if(!notSaved_.contains(id+"|*")||acceptedHas(id))return false;
 if(saving_&&sending_.kind==SaveOperation::Kind::Fields&&sending_.id==id)return false;
 return !std::any_of(saveQueue_.cbegin(),saveQueue_.cend(),[&id](const SaveOperation& op){return op.kind==SaveOperation::Kind::Fields&&op.id==id;});
}
bool SettingsWindow::removalInFlight(const QString& id)const{return saving_&&sending_.kind==SaveOperation::Kind::Remove&&sending_.id==id;}
// Routes to a destination that will never be saved go too, and the footer says so.
void SettingsWindow::dropRoutesTo(const QString& id,const QString& reason){
 const auto names=[&id](const QJsonValue& value){return value==QJsonValue(id)||(value.isObject()&&value.toObject().value("profileId")==QJsonValue(id));};
 const auto before=saveQueue_.size();
 saveQueue_.erase(std::remove_if(saveQueue_.begin(),saveQueue_.end(),[&](const SaveOperation& op){return op.key.startsWith("routing:")&&std::any_of(op.values.cbegin(),op.values.cend(),names);}),saveQueue_.end());
 // Actions set to inherit a default output the file doesn't have, and that is no longer queued,
 // have nothing to inherit: the resident would refuse them.
 if(!acceptedDocument().value("captureDefaults").isObject()&&!queued("/captureDefaults"))saveQueue_.erase(std::remove_if(saveQueue_.begin(),saveQueue_.end(),[](const SaveOperation& op){return op.key.startsWith("routing:/actions/")&&setsInheritance(op);}),saveQueue_.end());
 if(saveQueue_.size()!=before){const auto message=reason.isEmpty()?putgd::strings::settings::settings_window::capture_settings_removed():reason;if(!removedElsewhere_.contains(message))removedElsewhere_.append(message);answered_=true;}
}
void SettingsWindow::queueOrder(){
 SaveOperation op;op.kind=SaveOperation::Kind::Order;op.key="order";op.order=profileOrder();op.controls[QString()]=destinationList_;
 enqueue(std::move(op));drainSaves();
}
// Capture routing: only the routes that differ from the accepted document, or that a queued or
// sent operation is changing, so sending them never puts back a route changed elsewhere that this
// window didn't touch.
QString SettingsWindow::routeOf(const QString& path){
 if(path.startsWith("/captureDefaults"))return QStringLiteral("/captureDefaults");
 if(path.startsWith("/actions/"))return path.section('/',0,2);
 return path;
}
void SettingsWindow::queueRouting(QWidget* control,const QString& onlyFor){
 const auto doc=candidate(),accepted=acceptedDocument();
 QSet<QString> removing;for(const auto& op:std::as_const(saveQueue_))if(op.kind==SaveOperation::Kind::Remove)removing.insert(op.id);if(saving_&&sending_.kind==SaveOperation::Kind::Remove)removing.insert(sending_.id);
 QMap<QString,QStringList> changed;
 for(const auto& path:routingPaths()){
  const auto route=routeOf(path);
  // A route that only falls back because its destination is being removed is the removal's,
  // worked out from the file when it is sent.
  const auto named=valueAt(accepted,pathParts(route)).toObject().value("profileId").toString(),shown=valueAt(doc,pathParts(route)).toObject().value("profileId").toString();
  // An action inheriting a default output the file doesn't have yet goes with that default output.
  const bool inherits=route.startsWith("/actions/")&&!accepted.value("captureDefaults").isObject()&&valueAt(doc,pathParts(route)).toObject().value("destination")==QJsonValue("default");
  const auto inherited=valueAt(doc,pathParts(QStringLiteral("/captureDefaults"))).toObject().value("profileId").toString();
  // After an add is saved, only the routes to it.
  if(!onlyFor.isEmpty()&&shown!=onlyFor&&!(inherits&&inherited==onlyFor))continue;
  if(removing.contains(named)&&shown.isEmpty()&&!queued(path))continue;
  // A route to an add refused outright waits for nothing: it goes once that add is saved.
  if(refusedAdd(shown)||(inherits&&refusedAdd(inherited))){const auto message=putgd::strings::settings::settings_window::capture_settings_unsaved();if(!removedElsewhere_.contains(message)){removedElsewhere_.append(message);answered_=true;}continue;}
  // A route set back to the accepted one still goes when a queued or sent operation is changing it.
  // With no default output in the file, the sharing mode shown is the Region action's: it goes
  // only if the user changed it.
  if(path=="/captureDefaults/publicationMode"&&!accepted.value("captureDefaults").isObject()&&valueAt(doc,pathParts(path))==QJsonValue(Settings::effectiveAction(accepted,"region").value("publicationMode").toString("default"))&&!queued(path))continue;
  if(valueAt(doc,pathParts(path))!=valueAt(accepted,pathParts(path))||queued(path))changed[route].append(path);
 }
 // Each field of a route goes only when it changed; destination and profileId always together. A
 // default output the file doesn't have yet is made from those when it is sent, with the default
 // sharing mode unless the user chose one (#1704, CodeRabbit).
 for(auto it=changed.begin();it!=changed.end();++it){
  auto& paths=it.value();
  if(paths.contains(it.key()+"/destination")||paths.contains(it.key()+"/profileId"))for(const auto* key:{"/destination","/profileId"})if(!paths.contains(it.key()+key))paths.append(it.key()+key);
 }
 if(!onlyFor.isEmpty()){for(auto it=changed.cbegin();it!=changed.cend();++it)queueGlobal("routing:"+it.key(),it.value(),control);if(changed.isEmpty())drainSaves();return;}
 for(auto& op:saveQueue_)if(op.key.startsWith("routing:")){const auto keep=changed.value(op.key.mid(8));for(auto it=op.values.begin();it!=op.values.end();)if(!keep.contains(it.key())){op.controls.remove(it.key());it=op.values.erase(it);}else ++it;}
 saveQueue_.erase(std::remove_if(saveQueue_.begin(),saveQueue_.end(),[](const SaveOperation& op){return op.key.startsWith("routing:")&&op.values.isEmpty();}),saveQueue_.end());
 if(changed.isEmpty()){dirty();drainSaves();return;}
 // Each route is an operation of its own, so one that waits for its destination holds no other.
 // The default output goes first: an action that inherits it needs it in the file.
 if(changed.contains("/captureDefaults"))queueGlobal("routing:/captureDefaults",changed.value("/captureDefaults"),control);
 for(auto it=changed.cbegin();it!=changed.cend();++it)if(it.key()!="/captureDefaults")queueGlobal("routing:"+it.key(),it.value(),control);
}
QStringList SettingsWindow::routingPaths()const{
 QStringList paths;for(const auto* key:{"destination","profileId","publicationMode"})paths.append(QString("/captureDefaults/")+key);
 for(const auto& name:Settings::presentationOrder())for(const auto* key:{"destination","profileId","publicationMode"})paths.append("/actions/"+name+"/"+key);
 return paths;
}
void SettingsWindow::queueGlobal(const QString& key,const QStringList& paths,QWidget* control){
 const auto doc=candidate();
 SaveOperation op;op.kind=SaveOperation::Kind::Global;op.key=key;
 for(const auto& queuedOp:std::as_const(saveQueue_))if(queuedOp.key==key)op=queuedOp;
 for(const auto& path:paths){
  // This is the newest value at this path: a queued operation sends none of its own there.
  for(auto& other:saveQueue_){if(other.key==key||other.kind==SaveOperation::Kind::Fields||other.kind==SaveOperation::Kind::Order)continue;
   // A removal keeps its routes, which it can't be saved without: they become the newest too.
   for(auto it=other.values.begin();it!=other.values.end();){if(within(it.key(),path)&&other.kind!=SaveOperation::Kind::Remove){other.controls.remove(it.key());it=other.values.erase(it);continue;}if(within(path,it.key())||within(it.key(),path))it.value()=valueAt(doc,pathParts(it.key()));++it;}}
  op.values[path]=valueAt(doc,pathParts(path));op.controls[path]=control;notSaved_.remove("|"+path);
 }
 // It goes last, after the destinations its routes may name.
 saveQueue_.erase(std::remove_if(saveQueue_.begin(),saveQueue_.end(),[&key](const SaveOperation& other){return other.key==key||(other.kind==SaveOperation::Kind::Global&&other.values.isEmpty());}),saveQueue_.end());
 saveQueue_.append(std::move(op));
 if(control&&!formOwnsFeedback(control))inlineError(control,{});
 dirty();drainSaves();
}
QString SettingsWindow::localProblem(const QJsonObject& profile,const QStringList& group)const{
 // Cloudflare R2's group is sent only when all three are valid; until then it keeps its saved values.
 if(profile["provider"]==r2::providerId&&group==r2Group()){
  for(const auto* field:{"accountId","jurisdiction","bucket"})if(const auto problem=r2::problem(profile["settings"].toObject(),field);!problem.isEmpty())return problem;
  return {};}
 if(profile["provider"]!="s3"||!group.contains("settings/region"))return {};
 const auto settings=profile["settings"].toObject();const auto endpoint=settings["endpoint"].toString();
 // The same check the form shows (updateRegionFeedback): aws-global only with Amazon S3 (#1712).
 if(!s3CloudflareR2Endpoint(endpoint))if(const auto problem=s3RegionProblem(settings["region"].toString(),endpoint);!problem.isEmpty())return problem;
 return s3EndpointProblem(endpoint,true);
}
QJsonObject SettingsWindow::acceptedDocument()const{return settings_.document().isEmpty()?Settings::defaults():settings_.document();}
// A group that can't be saved goes with the value the resident has, or the provider's default.
QJsonValue SettingsWindow::fallbackValue(const SaveOperation& op,const QJsonObject& accepted,const QString& path)const{
 for(const auto& value:accepted["profiles"].toArray()){const auto profile=value.toObject();if(profile["id"]==op.id&&profile["provider"]==op.profile["provider"])return valueAt(profile,pathParts(path));}
 return valueAt(destinationDefaults(op.profile["provider"].toString(),op.id),pathParts(path));
}
QMap<QString,QJsonValue> SettingsWindow::sendableValues(const SaveOperation& op,const QJsonObject& accepted,QJsonObject* insertion)const{
 QStringList groups=op.stripped;
 for(auto it=notSaved_.cbegin();it!=notSaved_.cend();++it)if(it.key().startsWith(op.id+"|")){const auto group=it.key().section('|',1);if(group!="*"&&!groups.contains(group))groups.append(group);}
 auto values=op.values;
 for(const auto& group:std::as_const(groups))for(const auto& field:group.split('+')){
  const auto fallback=fallbackValue(op,accepted,field);
  for(auto it=values.begin();it!=values.end();){if(it.key()==field){it=values.erase(it);continue;}if(within(field,it.key()))it.value()=withValue(it.value(),pathParts(field.mid(it.key().size())),0,fallback);++it;}
  if(insertion)*insertion=withValue(*insertion,pathParts(field),0,fallback).toObject();
 }
 return values;
}
QJsonObject SettingsWindow::applyOperation(QJsonObject doc,const SaveOperation& op)const{
 using Kind=SaveOperation::Kind;
 auto profiles=doc["profiles"].toArray();
 const auto indexOf=[&profiles](const QString& id){for(int i=0;i<profiles.size();++i)if(profiles[i].toObject()["id"]==id)return i;return -1;};
 if(op.kind==Kind::Fields){
  const int index=indexOf(op.id);
  if(index<0){
   // A destination the resident doesn't have yet goes in at its place in the list shown.
   auto profile=op.profile;sendableValues(op,doc,&profile);profile["id"]=op.id;
   // Right after the nearest destination above it that is accepted, else before the nearest below.
   const auto order=profileOrder();const int at=int(order.indexOf(op.id));int position=-1;
   for(int i=at-1;i>=0&&position<0;--i)if(const int index=indexOf(order[i]);index>=0)position=index+1;
   for(int i=at+1;at>=0&&i<order.size()&&position<0;++i)if(const int index=indexOf(order[i]);index>=0)position=index;
   // With no saved neighbour at all it goes first, before anything added elsewhere meanwhile.
   profiles.insert(position<0?(at<0?int(profiles.size()):0):position,profile);
  }else{
   QJsonValue profile=profiles[index];auto values=sendableValues(op,doc,nullptr);
   if(!op.probing.isEmpty())for(auto it=values.begin();it!=values.end();)if(fieldGroup(it.key(),op.profile["provider"].toString()).join('+')!=op.probing.first())it=values.erase(it);else ++it;
   for(auto it=values.cbegin();it!=values.cend();++it)profile=withValue(profile,pathParts(it.key()),0,it.value());
   auto object=profile.toObject();object["id"]=op.id;if(!shorteners::eligible(object))object.remove("shortener");profiles[index]=object;
  }
  doc["profiles"]=profiles;return doc;
 }
 if(op.kind==Kind::Order){
  QJsonArray ordered;QSet<int> placed;
  for(const auto& id:op.order)if(const int i=indexOf(id);i>=0&&!placed.contains(i)){placed.insert(i);ordered.append(profiles[i]);}
  for(int i=0;i<profiles.size();++i)if(!placed.contains(i))ordered.append(profiles[i]);
  doc["profiles"]=ordered;return doc;
 }
 if(op.kind==Kind::Remove){
  if(const int index=indexOf(op.id);index>=0){profiles.removeAt(index);doc["profiles"]=profiles;}
  // The routes that still name it fall back to no destination, as the form shows them.
  auto actions=doc.value("actions").toObject();for(auto it=actions.begin();it!=actions.end();++it){auto action=it.value().toObject();if(action.value("profileId")==QJsonValue(op.id)){action["destination"]="local";action["profileId"]=QJsonValue::Null;it.value()=action;}}doc["actions"]=actions;
  if(auto capture=doc.value("captureDefaults").toObject();capture.value("profileId")==QJsonValue(op.id)){capture["destination"]="local";capture["profileId"]=QJsonValue::Null;doc["captureDefaults"]=capture;}
 }
 QJsonValue value=doc;for(auto it=op.values.cbegin();it!=op.values.cend();++it)value=withValue(value,pathParts(it.key()),0,it.value());
 auto result=value.toObject();
 // A default output made by this request takes the sharing mode the window showed for it, the
 // Region action's in the file as it is now.
 if(auto capture=result.value("captureDefaults").toObject();result.value("captureDefaults").isObject()&&!capture.contains("publicationMode")){capture["publicationMode"]=Settings::effectiveAction(doc,"region").value("publicationMode").toString("default");result["captureDefaults"]=capture;}
 return result;
}
void SettingsWindow::updateCaptureInheritance(){
 auto describe=[this](QLabel* label,bool upload){
  const bool local=keep_->isChecked();
  const auto text=upload?(local?putgd::strings::settings::settings_window::uploads_and_keeps():putgd::strings::settings::settings_window::uploads_no_local()):(local?putgd::strings::settings::settings_window::uploads_off_keeps():putgd::strings::settings::settings_window::no_output());
  if(label==captureOutputNotice_){label->setText(text);Ui::role(label,!upload&&!local?"warning":"secondary");}else Ui::feedback(label,text,!upload&&!local);
 };
 const auto defaultLabel=[this](QComboBox* profile){const auto resolved=destinationDefaultSharing(profile->currentData().toString());return resolved.isEmpty()?sharingLabel("default"):(resolved=="private"?putgd::strings::settings::settings_window::destination_default_private():putgd::strings::settings::settings_window::destination_default_shared());};
 captureSharing_->setItemText(captureSharing_->findData("default"),defaultLabel(captureProfile_));
 const bool upload=!captureProfile_->currentData().toString().isEmpty();captureSharing_->setEnabled(upload);describe(captureOutputNotice_,upload);
 // The default's summary only repeats the controls around it; it shows while
 // there is no output, and its actions add one.
 const bool blocked=!upload&&!keep_->isChecked()&&!changesUnsaved();captureOutputBlock_->setVisible(blocked);captureOutputNotice_->setVisible(blocked);
 if(blocked){captureOutputNotice_->setText(putgd::strings::settings::settings_window::no_output());Ui::role(captureOutputNotice_,"warning");}
 chooseOutput_->setText(captureProfile_->count()>1?putgd::strings::settings::settings_window::choose_a_destination():putgd::strings::settings::settings_window::add_a_destination());
 for(const auto& name:Settings::presentationOrder()){
  auto *profile=actionProfiles_[name],*sharing=publicationModes_[name];
  // Hidden inherited controls retain the resolved values for agents.
  const bool inherit=useCaptureDefault_[name]->isChecked();
  if(inherit||(name=="record"&&!recordingRoutingEdited_&&draft_["actions"].toObject()[name].toObject()["destination"]=="default")){const QSignalBlocker a(profile),b(sharing);auto* sourceProfile=inherit&&name=="record"?actionProfiles_["region"]:captureProfile_;auto* sourceSharing=inherit&&name=="record"?publicationModes_["region"]:captureSharing_;profile->setCurrentIndex(profile->findData(sourceProfile->currentData()));sharing->setCurrentIndex(sharing->findData(sourceSharing->currentData()));}
  // Inherited values are locked (readable, quietly framed); sharing without an
  // upload is unavailable.
  const bool actionUpload=!profile->currentData().toString().isEmpty();profile->setEnabled(!inherit);Ui::setLocked(profile,inherit);sharing->setEnabled(!inherit&&actionUpload);Ui::setLocked(sharing,inherit&&actionUpload);for(auto* control:{profile,sharing})control->setMinimumHeight(qMax(Ui::scaled(Ui::Metric::control),control->sizeHint().height()));
  sharing->setItemText(sharing->findData("default"),defaultLabel(profile));
  const auto inherited=[inherit,name](const QString& label,QComboBox* combo){return !inherit?label:name=="record"?putgd::strings::settings::settings_window::inherited_from_region(label,combo->currentText()):putgd::strings::settings::settings_window::inherited_from_default(label,combo->currentText());};
  profile->setProperty("settingName",putgd::strings::settings::settings_window::action_destination(actionLabel(name)));sharing->setProperty("settingName",putgd::strings::settings::settings_window::action_sharing(actionLabel(name)));
  profile->setAccessibleName(inherited(putgd::strings::settings::settings_window::action_destination(actionLabel(name)),profile));sharing->setAccessibleName(inherited(putgd::strings::settings::settings_window::action_sharing(actionLabel(name)),sharing));
  // The status line feeds view state and agents; the row's summary shows it.
  describe(captureStatus_[name],actionUpload);captureStatus_[name]->hide();
  // Inherited rows defer to the default; errors belong to real overrides.
  // Only an overridden action shows its two fields.
  {const QSignalBlocker block(captureOverride_[name]);captureOverride_[name]->setChecked(!inherit);}findChild<QWidget*>("captureException"+title(name))->setVisible(!inherit);findChild<QAction*>("add"+title(name)+"Exception")->setVisible(inherit);captureEditors_[name]->setVisible(!inherit);captureEditors_[name]->layout()->invalidate();captureEditors_[name]->setMinimumHeight(captureEditors_[name]->layout()->minimumSize().height());captureEditors_[name]->updateGeometry();
  bool unsupportedPrivate=false;
  if(actionUpload&&sharing->currentData()=="private")for(const auto& value:draft_["profiles"].toArray())if(value.toObject()["id"].toString()==profile->currentData().toString())unsupportedPrivate=value.toObject()["provider"]!="proton-drive"&&value.toObject()["provider"]!=gdrive::providerId&&value.toObject()["provider"]!=dropbox::providerId;
  const bool fails=(!actionUpload&&!keep_->isChecked())||unsupportedPrivate;
  // An inherited failure is the default's, explained once under Destination above.
  const bool needsOutput=outputRecoveryActions_.contains(name)&&fails;
  captureSummary_[name]->setProperty("outputNeedsAttention",needsOutput);
  // An exception with no output is a warning, as under Destination: the glyph carries the tone, the words stay neutral.
  {auto summaryText=inherit?(name=="record"?outputSummary(profile,sharing):fails?putgd::strings::settings::settings_window::nothing_is_saved_uploaded():putgd::strings::settings::settings_window::same_as_above()):outputSummary(profile,sharing);
   // An image host with nowhere for other uploads takes only images from the clipboard (council 2026-12-08).
   if(name=="clipboard"&&actionUpload)for(const auto& value:draft_["profiles"].toArray()){const auto other=value.toObject();if(other["id"].toString()==profile->currentData().toString()&&OtherUploadsCard::takesOnlySomeTypes(other)&&!other.contains("otherUploads"))summaryText=putgd::strings::settings::settings_window::images_only(summaryText);}
   Ui::feedback(captureSummary_[name],summaryText);}Ui::role(captureSummary_[name],!inherit&&fails?"warning":"secondary");
 }
 int overrides=0;for(auto* inherit:std::as_const(useCaptureDefault_))overrides+=!inherit->isChecked();const auto summary=overrides?putgd::strings::settings::settings_window::exceptions_count(overrides):putgd::strings::settings::settings_window::none();findChild<QLabel*>("captureExceptionsSummary")->setText(summary);captureExceptions_->setAccessibleDescription(summary);findChild<QToolButton*>("addCaptureException")->setEnabled(overrides<Settings::presentationOrder().size());findChild<QLabel*>("recordingOutputInheritance")->setVisible(useCaptureDefault_["record"]->isChecked()&&(actionProfiles_["region"]->currentData()!=captureProfile_->currentData()||outputSummary(actionProfiles_["region"],publicationModes_["region"])!=outputSummary(captureProfile_,captureSharing_)));
 findChild<QWidget*>("captureExceptions")->setVisible(captureExceptions_->isChecked()&&overrides>0);captureExceptionRows_->invalidate();captureExceptionRows_->parentWidget()->layout()->invalidate();captureExceptionRows_->parentWidget()->updateGeometry();
}
// The output a capture gets, in the status band's words: Shared link or Private
// upload · destination, + local copy; Local only; or why the action fails.
QString SettingsWindow::outputSummary(QComboBox* profile,QComboBox* sharing)const{
 const auto id=profile->currentData().toString();const bool local=keep_->isChecked();
 if(id.isEmpty())return local?putgd::strings::settings::settings_window::local_only():putgd::strings::settings::settings_window::nothing_is_saved_uploaded();
 const auto mode=sharing->currentData().toString();const bool privateUpload=(mode=="default"?destinationDefaultSharing(id):mode)=="private";
 // #1871: a destination that gives no links (SFTP without a Link address) never promises one.
 bool links=true;const auto profiles=draft_["profiles"].toArray();for(int i=0;i<profiles.size();++i)if(profiles[i].toObject()["id"]==id)links=commandtext::givesLinks(i==profileIndex_?editedProfile():profiles[i].toObject());
 const QString shown=privateUpload?putgd::strings::settings::settings_window::private_upload_choice():links?putgd::strings::settings::settings_window::shared_link_choice():putgd::strings::settings::settings_window::upload_only();
 return local?putgd::strings::settings::settings_window::mode_destination_local(shown,profile->currentText()):putgd::strings::settings::settings_window::mode_destination(shown,profile->currentText());
}
QString SettingsWindow::destinationDefaultSharing(const QString& profileId)const{
 // Mirrors the providers' defaultPublicationMode: Proton Drive, Google Drive and Dropbox can default to private.
 const auto profiles=draft_["profiles"].toArray();
 for(int i=0;i<profiles.size();++i){
  if(profiles[i].toObject()["id"]!=profileId)continue;
  const auto p=i==profileIndex_?editedProfile():profiles[i].toObject();
  return (p["provider"]=="proton-drive"||p["provider"]==gdrive::providerId||p["provider"]==dropbox::providerId)&&!p["settings"].toObject()["shareByDefault"].toBool(true)?"private":"share";
 }
 return {};
}
QJsonObject SettingsWindow::captureRoutingState()const{
 auto route=[this](QComboBox* profile,QComboBox* sharing,QLabel* status){
  const auto id=profile->currentData().toString(),mode=sharing->currentData().toString();
  return QJsonObject{{"profileId",id},{"destination",profile->currentText()},{"publicationMode",mode},{"sharing",sharing->currentText()},{"effectivePublicationMode",id.isEmpty()?QString{}:mode=="default"?destinationDefaultSharing(id):mode},{"destinationEnabled",profile->isEnabledTo(this)},{"sharingEnabled",sharing->isEnabledTo(this)},{"status",status->text()}};
 };
 QJsonObject routing{{"default",route(captureProfile_,captureSharing_,captureOutputNotice_)}};
 for(const auto& name:Settings::presentationOrder()){auto action=route(actionProfiles_[name],publicationModes_[name],captureStatus_[name]);action["inherited"]=useCaptureDefault_[name]->isChecked();routing[name]=action;}
 return routing;
}
void SettingsWindow::queueCaptureEdit(QWidget* control){
 if(loading_||resetting_||!typingPause_)return;
 if(control==useCaptureDefault_.value("record")||control==actionProfiles_.value("record")||control==publicationModes_.value("record"))recordingRoutingEdited_=true;
 captureDefaultsEnabled_=true;captureRoutingEdited_=true;updateCaptureInheritance();
 if(initialProfile_&&captureProfile_->currentData().toString().isEmpty()&&std::all_of(actionProfiles_.cbegin(),actionProfiles_.cend(),[](auto* combo){return combo->currentData().toString().isEmpty();})){
  // Park unfinished first-launch connection details outside saved routing.
  storeProfile();provisionalProfile_={{"profile",editedProfile()},{"editor",retainedProfileEditor()}};
  if(profileIndex_>=0&&profileIndex_<credentialDrafts_.size())provisionalCredentials_=std::move(credentialDrafts_[profileIndex_]);
  loading_=true;clearCurrentCredentialInputs();draft_["profiles"]=QJsonArray{};profileEditors_={};credentialDrafts_.clear();initialProfile_=false;rebuildProfiles(-1);loading_=false;
 }
 queueRouting(control);
}
QString SettingsWindow::autosaveText()const{
 if(conflict_)return putgd::strings::settings::settings_window::settings_changed_elsewhere();
 if(autosaveBlocked_)return putgd::strings::settings::settings_window::couldnt_save_changes_select_retry();
 if(!protonPassword_->text().isEmpty())return putgd::strings::settings::settings_window::select_to_apply_link_password(findControl<QPushButton*>("storeProtonPassword")->text());
 if(!access_->text().isEmpty()||(!savedSecretShown_&&!secret_->text().isEmpty())||!token_->text().isEmpty())return putgd::strings::settings::settings_window::select_to_apply_credentials(credentialStoreButton_->text());
 return {};
}
void SettingsWindow::clearCompletedFeedback(){
 if(!status_)return;
 if(status_->property("feedbackTone").toString()=="error"||!setupJobs_.isEmpty()||saving_||conflict_||autosaveBlocked_)return;
 Ui::feedback(plain(status_),{});
}
// Deep links finish the move: the page from its top, then the control in view
// and focused once the page has laid out.
void SettingsWindow::revealAndFocus(QWidget* target){
 QTimer::singleShot(0,this,[this,target=QPointer<QWidget>(target)]{
  if(!target)return;
  if(auto* scroll=qobject_cast<QScrollArea*>(tabs_->currentWidget())){if(auto* layout=scroll->widget()->layout())layout->activate();scroll->ensureWidgetVisible(target,24,24);}
  target->setFocus(Qt::TabFocusReason);target->setAttribute(Qt::WA_KeyboardFocusChange);target->window()->setAttribute(Qt::WA_KeyboardFocusChange);target->update();
 });
}
void SettingsWindow::showLocalCopySettings(){
 showPage("Output");revealAndFocus(keep_);
}
const QStringList& SettingsWindow::pageKeys(){static const QStringList keys{"General","Capture","Output","Shorteners","Text","Shortcuts","Advanced","Errors"};return keys;}
// Every page names itself here, so a page's visible name is never its key.
QString SettingsWindow::pageName(const QString& key){static const QHash<QString,QString> names{{"Shorteners",strings::settings::shorteners::title()},{"General",putgd::strings::settings::settings_window::page_general()},{"Capture",putgd::strings::settings::settings_window::page_capture()},{"Output",putgd::strings::settings::settings_window::save_share()},{"Text",putgd::strings::settings::settings_window::page_text()},{"Shortcuts",putgd::strings::settings::settings_window::hotkeys()},{"Advanced",putgd::strings::settings::settings_window::page_advanced()},{"Errors",putgd::strings::settings::settings_window::error_log()}};return names.value(key);}
// Pages are found by the key each page widget carries, never by tab or rail text, so wording a page differently can't lose it.
QString SettingsWindow::pageKeyAt(int index)const{auto* page=index>=0?tabs_->widget(index):nullptr;return page?page->property(kPageKey).toString():QString{};}
int SettingsWindow::pageIndex(const QString& key)const{for(int i=0;i<tabs_->count();++i)if(pageKeyAt(i)==key)return i;return -1;}
QString SettingsWindow::currentPage()const{return pageKeyAt(tabs_->currentIndex());}
void SettingsWindow::startPaddleModelDownload(){
 paddleTransientNotice_.clear();
 paddleModelAction_->setEnabled(false);
 if(paddleModelDelete_)paddleModelDelete_->setEnabled(false);
 paddleDownloadStarting_=true;
 showTextEngineStatus();
 settings_.request("text.downloadModel",{},this,[g=QPointer<SettingsWindow>(this)](Error error,QJsonObject){
  if(!g)return;
  if(error){g->paddleDownloadStarting_=false;g->paddleTransientNotice_=error.message;g->showTextEngineStatus();return;}
  g->settings_.refreshSnapshotAfter([g](Error){if(!g)return;g->paddleDownloadStarting_=false;g->showTextLanguages();});
 });
}
void SettingsWindow::maybeRecheckOrtOnTextPage(){
 // Sol S8: when opening Text & redaction (via sidebar click or showPage) while
 // ORT was previously missing, trigger a bounded async recheck via text.status
 // so installing libonnxruntime takes effect without restarting put.gd.
 if(ortRecheckInFlight_)return;
 const auto ort=textCapabilities_.value("paddle").toObject()["ort"].toObject();
 if(ort.isEmpty()||ort["available"].toBool())return;
 ortRecheckInFlight_=true;
 QPointer<SettingsWindow> g(this);
 settings_.request("text.status",{},this,[g](Error error,QJsonObject){
  if(!g)return;
  g->ortRecheckInFlight_=false;
  if(!error)g->settings_.refreshSnapshot([g](Error){if(g)g->showTextLanguages();});
 });
}
void SettingsWindow::previewRequest(QJsonObject params){
 const auto request=++previewRequestId_;
 if(params["action"]=="scan"||params["action"]=="restore"||params["action"].toString().startsWith("clear")){previewSummary_.clear();previewRetry_=false;}
 settings_.request("history.previews",params,this,[this,request](Error error,QJsonObject result){
  if(request!=previewRequestId_)return;
  namespace labels=strings::settings::settings_window;
  if(error){previewUsage_->setText(error.message);return;}
  const auto state=result["state"].toString(),action=result["action"].toString();
  const auto number=[&](const QString& key){return QString::number(result.value(key).toInteger());};
  const auto bytes=[&](const QString& key){return ByteSize::fileSummary(result.value(key).toInteger());};
  previewJob_=result["jobId"].toString();
  const bool running=state=="running",scanned=action=="scan"&&state=="done";
  const bool local=result["local"].toInt()>0,canRestore=scanned&&(local||result["remote"].toInt()>0);
  const bool checking=action=="usage"||action=="scan";
  cancelPreviews_->setText(checking?labels::preview_cancel_check():labels::preview_cancel());
  cancelPreviews_->setVisible(running&&!action.startsWith("clear"));scanPreviews_->setEnabled(!running);scanPreviews_->setVisible(!running&&!canRestore);
  if(auto* cleanup=findChild<QToolButton*>("previewCleanup"))cleanup->setEnabled(!running);
  restorePreviews_->setProperty("hasLocal",local);restorePreviews_->setEnabled(local);
  downloadPreviews_->setChecked(false);downloadPreviews_->setVisible(scanned&&result["remote"].toInt()>0);
  restorePreviews_->setVisible(canRestore);
  QStringList lines;
  scanPreviews_->setText(previewRetry_?labels::preview_retry():labels::preview_scan());
  if(!previewSummary_.isEmpty())lines<<previewSummary_;
  if(running){
   if(action=="usage")lines<<labels::preview_check_storage(number("processed"));
   else if(action=="scan")lines<<labels::preview_check_sources(number("processed"));
   else lines<<labels::preview_work(number("processed"),number("restored"));
   QTimer::singleShot(500,this,[this,request]{if(request==previewRequestId_&&isVisible())previewRequest({{"action","status"}});});
  }else if((scanned||action=="usage")&&state=="done"){
   lines<<labels::preview_usage(number("thumbnails"),bytes("thumbnailBytes"),number("details"),bytes("detailBytes"),number("missing"));
   if(scanned)lines<<labels::preview_sources(number("local"),number("remote"),number("unavailable"));
  }else if(state.isEmpty()||state=="stale"||(action.startsWith("clear")&&state=="done")){
   previewRequest({{"action","usage"}});return;
  }else if(action=="scan"||action=="usage"){
   if(state=="cancelled")lines<<labels::preview_scan_stopped();
  }else if(action=="restore"||action=="refresh"){
   lines.clear();
   if(state=="cancelled")lines<<labels::preview_stopped();
   lines<<labels::preview_result(number("restored"),number("failed"),number("unavailable"));
   if(!result["message"].toString().isEmpty())lines<<result["message"].toString();
   previewSummary_=lines.join(QChar::LineFeed);
   previewRetry_=state!="done"||result["failed"].toInt()>0;
   previewRequest({{"action","usage"}});return;
  }
  if(!result["message"].toString().isEmpty())lines<<result["message"].toString();
  previewUsage_->setText(lines.join(QChar::LineFeed));
 });
}
bool SettingsWindow::showPage(const QString& key){
 const int index=pageIndex(key);if(index<0)return false;
 const bool alreadyCurrent=(tabs_->currentIndex()==index);
 tabs_->setCurrentIndex(index);
 if(alreadyCurrent&&key==QLatin1String("Text"))maybeRecheckOrtOnTextPage();
 return true;
}
void SettingsWindow::showCaptureSettings(const QStringList& affectedActions){
 outputRecoveryActions_=affectedActions;updateCaptureInheritance();
 showPage("Output");if(auto* scroll=qobject_cast<QScrollArea*>(tabs_->widget(pageIndex("Output"))))scroll->verticalScrollBar()->setValue(0);
 QStringList targets=affectedActions;if(targets.isEmpty())for(const auto& action:Settings::presentationOrder())if(!useCaptureDefault_[action]->isChecked())targets<<action;
 QWidget* target=captureProfile_;bool overriding=false;
 for(const auto& action:std::as_const(targets))if(actionProfiles_.contains(action)&&!useCaptureDefault_[action]->isChecked()){target=actionProfiles_[action];overriding=true;break;}
 captureExceptions_->setChecked(overriding);
 revealAndFocus(target);
}
bool SettingsWindow::showEncryptedLinks(const QString& profileId,const QString& focus){
 if(profileId.isEmpty()||profileIndex_<0||profileId_->text()!=profileId)return false;
 // #2145: a destination that can never encrypt has no card: its page opens as Destinations opens it.
 if(encryptPanel_&&!encryptPanel_->shown()){revealEncryptFor_.clear();return true;}
 // Kept until the card is on screen: a fresh window shows its page, and lays it out, only later.
 revealEncryptFor_=profileId;revealEncryptFocus_=focus;revealEncryptedLinks();return true;
}
void SettingsWindow::revealEncryptedLinks(){
 if(revealEncryptFor_.isEmpty())return;
 QTimer::singleShot(0,this,[this]{
  // findControl: the destination page may live in the main window, outside this one.
  auto* section=findControl<QWidget*>("encryptedLinksSection");
  if(revealEncryptFor_.isEmpty()||!section||!encryptPanel_||profileId_->text()!=revealEncryptFor_){if(profileId_->text()!=revealEncryptFor_)revealEncryptFor_.clear();return;}
  if(!encryptPanel_->shown()){revealEncryptFor_.clear();return;}
  if(!section->isVisible())return;
  // #2179: focused on what the reason needs: Test upload and link, else Unlock passphrase, else the
  // passphrase field; a locked passphrase (focus "passphrase") skips Test.
  const auto usable=[](QWidget* w){return w&&w->isVisible()&&w->isEnabled();};
  auto* test=findControl<QPushButton*>("encryptedLinksTest");auto* unlock=findControl<QPushButton*>("encryptedLinksUnlockPassphrase");auto* field=findControl<QLineEdit*>("encryptedLinksPassphrase");
  QWidget* target=encryptPanel_->control();
  if(revealEncryptFocus_!="passphrase"&&usable(test))target=test;else if(usable(unlock))target=unlock;else if(usable(field))target=field;else if(usable(test))target=test;
  for(auto* parent=section->parentWidget();parent;parent=parent->parentWidget())if(auto* scroll=qobject_cast<QScrollArea*>(parent)){if(auto* layout=scroll->widget()->layout())layout->activate();scroll->ensureWidgetVisible(section,24,24);scroll->ensureWidgetVisible(target,24,24);break;}
  target->setFocus(Qt::TabFocusReason);target->setAttribute(Qt::WA_KeyboardFocusChange);target->window()->setAttribute(Qt::WA_KeyboardFocusChange);target->update();
  revealEncryptFor_.clear();revealEncryptFocus_.clear();
 });
}
bool SettingsWindow::showOtherUploads(const QString& profileId){
 if(profileId.isEmpty()||profileIndex_<0||profileId_->text()!=profileId)return false;
 // Kept until the card is on screen, as the Encrypted links card is.
 revealOtherUploadsFor_=profileId;revealOtherUploads();return true;
}
void SettingsWindow::revealOtherUploads(){
 if(revealOtherUploadsFor_.isEmpty())return;
 QTimer::singleShot(0,this,[this]{
  if(revealOtherUploadsFor_.isEmpty()||profileId_->text()!=revealOtherUploadsFor_){revealOtherUploadsFor_.clear();return;}
  // The card's "Go to" box (OtherUploadsCard); a destination without the card opens as Destinations opens it.
  auto* section=findControl<QWidget*>("otherUploadsSection");auto* box=findControl<QWidget*>("otherUploads");
  if(!section||!box){revealOtherUploadsFor_.clear();return;}
  if(!box->isVisible())return;
  for(auto* parent=section->parentWidget();parent;parent=parent->parentWidget())if(auto* scroll=qobject_cast<QScrollArea*>(parent)){if(auto* layout=scroll->widget()->layout())layout->activate();scroll->ensureWidgetVisible(section,24,24);scroll->ensureWidgetVisible(box,24,24);break;}
  box->setFocus(Qt::TabFocusReason);box->setAttribute(Qt::WA_KeyboardFocusChange);box->window()->setAttribute(Qt::WA_KeyboardFocusChange);box->update();
  revealOtherUploadsFor_.clear();
 });
}
void SettingsWindow::showUpdates(){
 showPage("General");revealUpdates_=true;revealUpdates();
 // The action the update state offers, else Check now, else the status itself.
 QTimer::singleShot(0,this,[this]{
  QWidget* target=updateStatus_;
  for(auto* button:{restartUpdate_,installUpdate_,openUpdates_,downloadUpdate_,checkNow_})if(button->isVisibleTo(this)&&button->isEnabled()){target=button;break;}
  revealAndFocus(target);
 });
}
void SettingsWindow::revealUpdates(){
 // The status, then its actions and an install's progress below it (#293 phase 3).
 if(auto* scroll=qobject_cast<QScrollArea*>(generalPage_)){scroll->ensureWidgetVisible(updateStatus_);for(auto* row:{updateActionsRow_,installRow_,findChild<QWidget*>("updateBrowserFeedback")})if(row&&row->isVisible())scroll->ensureWidgetVisible(row);}
}
// Everything the draft holds that the accepted document doesn't, path by path: a new destination
// whole, each changed field of the others, each one gone, the order, and each changed setting.
// Used where nothing is queued yet: Retry saving after a restored checkpoint, or after a conflict.
void SettingsWindow::queueDraftDifferences(const QJsonObject& base,bool withOrder){
 // The draft is read while it still counts as restored: its Updates keys come from its own base (#1732).
 storeProfile();const auto draft=candidate();restoredDraft_=false;const auto accepted=base.isEmpty()?acceptedDocument():base;
 std::function<void(const QJsonValue&,const QJsonValue&,const QString&,QStringList&)> leaves=[&](const QJsonValue& now,const QJsonValue& before,const QString& path,QStringList& out){
  if(now==before)return;
  if(now.isObject()&&before.isObject()){const auto a=now.toObject(),b=before.toObject();auto keys=a.keys();for(const auto& key:b.keys())if(!a.contains(key))keys.append(key);for(const auto& key:std::as_const(keys))leaves(a.value(key),b.value(key),path+"/"+key,out);return;}
  out.append(path);
 };
 if(!initialProfile_){
  QHash<QString,QJsonObject> saved;QStringList savedOrder;for(const auto& value:accepted["profiles"].toArray()){const auto profile=value.toObject();saved.insert(profile["id"].toString(),profile);savedOrder.append(profile["id"].toString());}
  QStringList drafted;
  for(const auto& value:draft["profiles"].toArray()){
   const auto profile=value.toObject();const auto id=profile["id"].toString();drafted.append(id);
   if(!saved.contains(id)){queueWholeDestination(id,nullptr);for(auto& op:saveQueue_)if(op.key=="destination:"+id)op.adding=true;continue;}
   QStringList changed;leaves(profile,saved.value(id),QString(),changed);if(changed.isEmpty())continue;
   // A switch to another service goes whole, as it does in the window it was made in: field by field, a
   // refused bucket name would leave the old service's in the new one's settings (#3105).
   if(changed.contains("/provider")){serviceSwitched_[id]=profile["provider"].toString();queueWholeDestination(id,nullptr,true);continue;}
   SaveOperation op;op.kind=SaveOperation::Kind::Fields;op.key="destination:"+id;op.id=id;
   for(const auto& queuedOp:std::as_const(saveQueue_))if(queuedOp.key==op.key)op=queuedOp;
   SaveOperation edit;edit.kind=op.kind;edit.profile=profile;
   for(auto path:std::as_const(changed)){
    path=path.mid(1);const auto group=fieldGroup(path,profile["provider"].toString());const auto groupKey=id+"|"+group.join('+');
    // A group that fails the form's own check stays as typed and isn't sent, as when it is typed (#1712).
    if(!notSaved_.contains(groupKey))if(const auto problem=localProblem(profile,group);!problem.isEmpty())notSaved_[groupKey]=problem;
    if(!notSaved_.contains(groupKey))for(const auto& field:group)edit.values[field]=valueAt(profile,pathParts(field));}
   op=merged(std::move(op),edit);if(!op.values.isEmpty())enqueue(std::move(op));
  }
  for(const auto& id:std::as_const(savedOrder))if(!drafted.contains(id))queueRemoval(id);
  QStringList kept;for(const auto& id:std::as_const(drafted))if(saved.contains(id))kept.append(id);QStringList was;for(const auto& id:std::as_const(savedOrder))if(drafted.contains(id))was.append(id);
  if(withOrder&&kept!=was)queueOrder();
 }
 QStringList routes,settings;
 for(const auto& key:draft.keys()+accepted.keys()){
  if(key=="profiles"||(key=="captureDefaults"&&!captureDefaultsEnabled_))continue;
  QStringList changed;leaves(draft.value(key),accepted.value(key),"/"+key,changed);
  for(const auto& path:std::as_const(changed)){auto& out=(path.startsWith("/captureDefaults")||(path.startsWith("/actions/")&&!path.endsWith("/shortcut")))?routes:settings;if(!out.contains(path))out.append(path);}
 }
 // A route object the base lacks goes field by field, the pair together, never as a whole object.
 {QStringList expanded;for(const auto& path:std::as_const(routes)){if(path!=routeOf(path)){if(!expanded.contains(path))expanded.append(path);continue;}
   const auto object=valueAt(draft,pathParts(path)).toObject();const auto shown=path=="/captureDefaults"?Settings::effectiveAction(accepted,"region").value("publicationMode").toString("default"):QStringLiteral("default");
   for(const auto* key:{"destination","profileId","publicationMode"})if(object.contains(key)&&!(QString(key)=="publicationMode"&&object.value(key)==QJsonValue(shown)))expanded.append(path+"/"+key);}
  routes=expanded;}
 // A route's destination and profile go together; the default output goes first, since an action
 // inheriting it needs it in the file.
 {QMap<QString,QStringList> byRoute;for(const auto& path:std::as_const(routes))byRoute[routeOf(path)].append(path);
  for(auto it=byRoute.begin();it!=byRoute.end();++it)if(it.value().contains(it.key()+"/destination")||it.value().contains(it.key()+"/profileId"))for(const auto* key:{"/destination","/profileId"})if(!it.value().contains(it.key()+key))it.value().append(it.key()+key);
  if(byRoute.contains("/captureDefaults"))queueGlobal("routing:/captureDefaults",byRoute.value("/captureDefaults"),nullptr);
  for(auto it=byRoute.cbegin();it!=byRoute.cend();++it)if(it.key()!="/captureDefaults")queueGlobal("routing:"+it.key(),it.value(),nullptr);}
 if(!settings.isEmpty())queueGlobal("restored",settings,nullptr);
}
// A restored checkpoint's draft against the configuration saved with it: only the user's own
// changes become operations, and edits queued since go on top of them.
bool SettingsWindow::replayRestoredDraft(){
 // An older checkpoint saved no base, and the file has changed since: what the user changed can't
 // be told from what changed elsewhere, so nothing is guessed.
 if(restoredBase_.isEmpty()){status({"config_conflict",putgd::strings::settings::settings_window::changes_before_update(),{}});return false;}
 auto later=std::exchange(saveQueue_,{});
 // A kept destination order is never replayed; a move made since restoring is queued already (#1716).
 queueDraftDifferences(restoredBase_,false);
 for(auto& op:later){bool merged_=false;for(auto& queuedOp:saveQueue_)if(queuedOp.key==op.key){queuedOp=merged(std::move(queuedOp),op);merged_=true;break;}if(!merged_)saveQueue_.append(std::move(op));}
 checkQueue();return true;
}
void SettingsWindow::flushTyping(){
 if(!typingControl_)return;
 QWidget* control=typingControl_.data();typingControl_=nullptr;if(typingPause_)typingPause_->stop();queueEdit(control);
}
bool SettingsWindow::flushAutosave(){
 flushTyping();
 // A destination whose login is being deleted (#3090) is removed before the window goes.
 if(!loginForgetting_.isEmpty()||(!autosaveBlocked_&&!conflict_&&!saveQueue_.isEmpty()&&(setupAccepting_||!setupJobs_.isEmpty()))){const auto waiting=putgd::strings::settings::settings_window::waiting_for_setup_save();if(status_->text()!=waiting||status_->property("feedbackTone").toString()!="neutral")Ui::feedback(plain(status_),waiting);return false;}
 // The window stays open until the queue is sent, unless saving waits for Retry saving or a
 // reload, or what is left waits for a destination that couldn't be saved.
 if(autosaveBlocked_||conflict_)return true;
 drainSaves();return !saving_;
}
// The shortener form has an explicit Save. Serialize it with autosaves and apply
// only its fields to the accepted document, never a destination's unsaved inputs.
void SettingsWindow::saveShorteners(const QJsonArray& defs,const QString& removed,std::function<void(Result)> done,std::optional<QString> clipboard){
 if(conflict_||resetting_||autosaveBlocked_||baseRevision_!=settings_.revision()){
  done({{"config_conflict",conflictMessage(),{}}});return;
 }
 if(saving_||setupAccepting_||!setupJobs_.isEmpty()){
  saveWaiters_.append([this,defs,removed,clipboard,done=std::move(done)](Error error){
   if(error)done({error});else saveShorteners(defs,removed,done,clipboard);
  });
  return;
 }
 const auto apply=[defs,removed,clipboard](QJsonObject& doc){
  if(clipboard){
   if(clipboard->isEmpty())doc.remove("clipboardShortener");else doc["clipboardShortener"]=*clipboard;
   return;
  }
  if(defs.isEmpty())doc.remove("shorteners");else doc["shorteners"]=defs;
  if(removed.isEmpty())return;
  if(doc.value("clipboardShortener")==removed)doc.remove("clipboardShortener");
  auto profiles=doc.value("profiles").toArray();
  for(auto value:profiles){
   auto profile=value.toObject();
   if(profile.value("shortener")==removed){profile.remove("shortener");value=profile;}
  }
  doc["profiles"]=profiles;
 };
 auto doc=acceptedDocument();apply(doc);
 saving_=true;sending_={};sending_.key="/shorteners";emit viewStateChanged();
 settings_.saveAsync(doc,observed_,[guard=QPointer<SettingsWindow>(this),apply,removed,done=std::move(done)](Result result){
  if(!guard)return;
  auto& w=*guard;
  w.saving_=false;w.sending_={};
  if(result){
   w.baseRevision_=w.settings_.revision();w.baseDocument_=w.settings_.document();
   w.observed_=w.settings_.metadata()["observedRevision"].toString();
   apply(w.draft_);
   if(w.restoredDraft_&&!w.restoredBase_.isEmpty())apply(w.restoredBase_);
   for(auto& op:w.saveQueue_)if(!removed.isEmpty()&&op.kind==SaveOperation::Kind::Fields){
    if(op.profile.value("shortener")==removed)op.profile.remove("shortener");
    if(op.values.value("shortener")==removed)op.values["shortener"]=QJsonValue::Undefined;
    auto whole=op.values.value(QString()).toObject();
    if(whole.value("shortener")==removed){whole.remove("shortener");op.values[QString()]=whole;}
   }
   w.loadEncryptPanel(true);
  }
  done(result);
  if(guard)w.drainSaves();
 });
}
// The one place an autosave is sent: after a reply, when setup or a connection test ends, on Retry
// saving, and whenever an edit is queued while nothing is in flight.
void SettingsWindow::drainSaves(){
 if(saving_||autosaveBlocked_||conflict_||resetting_||setupAccepting_||!setupJobs_.isEmpty())return;
 for(int i=0;i<saveQueue_.size();){
  const auto accepted=acceptedDocument();
  if(waitsForDestination(saveQueue_[i],accepted)){++i;continue;}
  auto op=saveQueue_.takeAt(i);i=0;
  if(!meetsPreconditions(op))continue;
  const auto doc=applyOperation(acceptedDocument(),op);
  if(doc==acceptedDocument()){
   // A whole destination may have left a refused field out, whose message stays.
   if(!op.values.contains(QString())&&!op.values.contains("settings"))clearDavProblems(op);
   operationSettled(op);continue;
  }
  saving_=true;sending_=op;emit viewStateChanged();
  // A restored checkpoint's base with this operation as it is sent now; it replaces the base once
  // the save is accepted (#1735).
  const auto restoredSent=restoredDraft_&&!restoredBase_.isEmpty()?applyOperation(restoredBase_,op):QJsonObject{};
  settings_.saveAsync(doc,observed_,[g=QPointer<SettingsWindow>(this),op,doc,restoredSent](Result result){if(g)g->saveAnswered(op,result,doc,restoredSent);});
  return;
 }
 // A switch the resident accepted is done: a later service change elsewhere is never undone from here.
 for(auto it=serviceSwitched_.begin();it!=serviceSwitched_.end();){bool done=true;for(const auto& value:acceptedDocument()["profiles"].toArray())if(value.toObject()["id"]==it.key()&&value.toObject()["provider"]!=it.value())done=false;if(done)it=serviceSwitched_.erase(it);else ++it;}
 settleDirty();updateR2Feedback();
 // A refusal can also go without an answer: the saved value typed back, a refused destination removed, its service
 // switched back. Its message goes with it (#3040).
 const auto said=std::exchange(refusalsSaid_,notSaved_);const bool gone=std::any_of(said.keyBegin(),said.keyEnd(),[this](const QString& key){return !notSaved_.contains(key);});
 if(std::exchange(answered_,false)||gone)showUnsavedDestinations();
 if(!saving_&&!autosaveBlocked_&&!conflict_)settleSaveWaiters();
 emit viewStateChanged();
}
void SettingsWindow::settleSaveWaiters(const Error& error){
 if(saveWaiters_.isEmpty())return;
 auto waiters=std::exchange(saveWaiters_,{});
 for(auto& waiter:waiters)if(waiter)waiter(error);
}
// #1872: a Nextcloud or WebDAV field saved now, or back at its saved value, loses its earlier refusal; the plain
// HTTP switch clears the addresses it was saved with.
void SettingsWindow::clearDavProblems(const SaveOperation& op){
 if(!dav_||op.id!=profileId_->text())return;
 for(auto it=op.values.cbegin();it!=op.values.cend();++it)if(it.key().isEmpty()||it.key()=="settings")dav_->showProblem({},{});else if(it.key().startsWith("settings/")){const auto field=it.key().mid(9);dav_->showProblem(field,{});if(field=="allowInsecureHttp")for(const auto* other:{"server","address","linkBase"})dav_->showProblem(other,{});}
}
// What an operation's end, accepted or with nothing to send, settles beyond the accepted document.
void SettingsWindow::operationSettled(const SaveOperation& op){
 // A saved order is the one a later conflicting move goes back to (#1713).
 // A newer order settled: an older one's refusal no longer stands.
 if(op.kind==SaveOperation::Kind::Order){notSaved_.remove("|order");if(!queued("order"))reorderPending_=false;}
 if(op.values.contains(themePath)&&!queued(themePath))endAppearancePreview();
 if(uploader_&&op.kind==SaveOperation::Kind::Fields&&std::any_of(op.controls.cbegin(),op.controls.cend(),[this](const QPointer<QWidget>& control){return control==uploader_;})&&!queued(op.key))uploader_->showProblem({},{});
}
// A reply changes the accepted state and the saved or "wasn't saved" line. It never changes a
// field's text, cursor or message, since it can arrive while the next value is being typed; it may
// update the destination list's state and the stored-credential hint.
void SettingsWindow::saveAnswered(SaveOperation op,const Result& result,const QJsonObject& sent,const QJsonObject& restoredSent){
 saving_=false;sending_={};answered_=true;
 // A switch the resident accepted is done before anything else is sent: a later service change
 // made elsewhere is never undone from here (#1699).
 if(result&&op.kind==SaveOperation::Kind::Fields)for(const auto& value:settings_.document()["profiles"].toArray())if(value.toObject()["id"]==op.id&&serviceSwitched_.contains(op.id)&&value.toObject()["provider"]==serviceSwitched_.value(op.id))serviceSwitched_.remove(op.id);
 if(!result){
  const auto& error=result.error;// A refused value holds back only itself; anything else is a save that failed, and stops the queue.
  const bool refused=error.code=="config_invalid"||settingsInvalid(error.code)||error.code.startsWith("http_");
  // An add removed here while it was in flight, and not saved: nothing of it is kept, and the
  // removal queued for it goes too (meetsPreconditions).
  if(op.kind==SaveOperation::Kind::Fields&&!profileOrder().contains(op.id)){
   // Its removal waited on the add being saved. Refused or met with a conflict, the add wasn't
   // saved and nothing is removed. Otherwise its outcome is unknown: the removal goes only if the
   // file then holds exactly the destination that was sent, so nobody else's is ever removed.
   const bool unknown=!refused&&error.code!="config_conflict";QJsonObject added;for(const auto& value:sent["profiles"].toArray())if(value.toObject()["id"]==op.id)added=value.toObject();
   bool reconciling=false;
   for(auto it=saveQueue_.begin();it!=saveQueue_.end();)if(it->kind==SaveOperation::Kind::Remove&&it->id==op.id&&it->adding){if(unknown&&!added.isEmpty()){it->profile=added;it->reconciling=reconciling=true;++it;}else it=saveQueue_.erase(it);}else ++it;
   // The file this window knows predates the add: the removal is decided once it is read again.
   if(reconciling)settings_.refreshSnapshot([g=QPointer<SettingsWindow>(this)](Error e){if(g&&!e)g->reconciled();});
   if(refused)drainSaves();else autosaveFailure(error);return;}
  if(refused){saveRefused(std::move(op),error,sent);settleSaveWaiters(error);drainSaves();return;}
  // Anything else stops the queue with this operation first in it, for Retry saving.
  requeue(std::move(op));autosaveFailure(error);settleSaveWaiters(error);return;
 }
 baseRevision_=settings_.revision();baseDocument_=settings_.document();observed_=settings_.metadata()["observedRevision"].toString();
 // A restored checkpoint's base takes what this window saved since, as it was sent, and nothing
 // saved elsewhere: the draft's optional keys then follow this window's saves, and a replay still
 // finds only the checkpoint's own edits (#1735).
 if(restoredDraft_&&!restoredSent.isEmpty())restoredBase_=restoredSent;
 if(!settings_.document()["profiles"].toArray().isEmpty())initialProfile_=false;
 if(op.kind==SaveOperation::Kind::Fields){
  notSaved_.remove(op.id+"|*");
  clearDavProblems(op);
  // Saved: what comes next for it is an edit, and a removal waiting on this add may go.
  for(auto& queuedOp:saveQueue_)if(queuedOp.key==op.key||(queuedOp.kind==SaveOperation::Kind::Remove&&queuedOp.id==op.id))queuedOp.adding=false;
  // Routes to it that the form holds and that waited for nothing go now.
  if(op.adding)queueRouting(nullptr,op.id);
  // One group of a refusal that named no field went through; the next is sent on its own.
  if(!op.probing.isEmpty()){const auto group=op.probing.takeFirst();op.adding=false;for(auto it=op.values.begin();it!=op.values.end();)if(fieldGroup(it.key(),op.profile["provider"].toString()).join('+')==group){op.controls.remove(it.key());it=op.values.erase(it);}else ++it;if(!op.values.isEmpty())requeue(op);}
 }
 autosaveBlocked_=false;for(auto* button:std::as_const(retryAutosave_))button->hide();
 operationSettled(op);
 refreshMetadata();refreshDestinationList();if(op.kind==SaveOperation::Kind::Fields&&op.id==profileId_->text())refreshCredentialHint();
 drainSaves();emit viewStateChanged();
}
void SettingsWindow::strip(SaveOperation& op,const QString& group)const{
 if(!op.stripped.contains(group))op.stripped.append(group);
 for(const auto& field:group.split('+')){op.values.remove(field);op.controls.remove(field);}
 op.probing.removeAll(group);
}
void SettingsWindow::saveRefused(SaveOperation op,const Error& error,const QJsonObject& sent){
 using Kind=SaveOperation::Kind;
 const auto field=error.details["field"].toString();
 static const QRegularExpression destinationPath("^/profiles/\\d+(?:/(.*))?$");
 const auto at=error.details["path"].toString();const auto match=destinationPath.match(at);
 if(op.kind==Kind::Fields){
  // A destination no longer in this window has nothing left to say.
  if(!profileOrder().contains(op.id))return;
  const auto id=op.id;const auto submitted=op.profile;
  const SaveOperation* newer=nullptr;for(const auto& queuedOp:std::as_const(saveQueue_))if(queuedOp.key==op.key)newer=&queuedOp;
  const auto edited=[&](const QString& group){if(!newer)return false;for(const auto& part:group.split('+'))for(auto it=newer->values.cbegin();it!=newer->values.cend();++it)if(within(part,it.key())||within(it.key(),part))return true;return false;};
  QString path=settingsInvalid(error.code)&&!error.code.startsWith("http_")&&!field.isEmpty()?"settings/"+field:match.hasMatch()&&!match.captured(1).isEmpty()?match.captured(1):QString();
  // While groups are sent one at a time, the one sent is the one refused.
  if(path.isEmpty()&&!op.probing.isEmpty())path=op.probing.first().section('+',0,0);
  bool report=false;QString refusedGroup;
  if(!path.isEmpty()){
   // Only the refused group stops, unless it was edited again since; the rest is sent again.
   refusedGroup=fieldGroup(path,op.profile["provider"].toString()).join('+');
   // While groups go one at a time, a refusal about a group this operation is itself repairing
   // (a saved Region today's rules refuse, while a fix for it waits its turn) sends that repair first.
   if(!op.probing.isEmpty()&&op.probing.first()!=refusedGroup&&op.probing.contains(refusedGroup)&&!op.promoted.contains(refusedGroup)){op.promoted.append(refusedGroup);op.probing.removeAll(refusedGroup);op.probing.prepend(refusedGroup);requeue(std::move(op));return;}
   if(!edited(refusedGroup)){strip(op,refusedGroup);notSaved_[op.id+"|"+refusedGroup]=error.message;report=true;}
   // What would go next is what was refused, such as an edit of a destination whose saved Region
   // today's rules refuse: it stops, said so, and the rest of the queue goes on.
   SaveOperation next=op;if(newer)next=merged(next,*newer);
   if(applyOperation(acceptedDocument(),next)==sent){notSaved_[id+"|*"]=error.message;report=true;saveQueue_.erase(std::remove_if(saveQueue_.begin(),saveQueue_.end(),[&](const SaveOperation& queuedOp){return queuedOp.key==op.key;}),saveQueue_.end());}
   else requeue(std::move(op));
  }else{
   QStringList fresh;for(auto it=op.values.cbegin();it!=op.values.cend();++it)if(const auto group=fieldGroup(it.key(),op.profile["provider"].toString()).join('+');!group.isEmpty()&&!edited(group)&&!fresh.contains(group))fresh.append(group);
   const bool whole=op.values.contains(QString())||!acceptedHas(op.id);
   QStringList sentGroups;for(auto it=op.values.cbegin();it!=op.values.cend();++it)if(const auto group=fieldGroup(it.key(),op.profile["provider"].toString()).join('+');!sentGroups.contains(group))sentGroups.append(group);
   if(!whole&&newer&&fresh.size()<sentGroups.size()){
    // What it refused may be a value edited again since: the newer one goes with the rest, and
    // nothing is called unsaved yet.
    requeue(std::move(op));return;
   }
   if(!whole&&fresh.size()>1){
    // A refusal that names no field: the groups not edited since go again one at a time, so the
    // refused one is found and the others save.
    op.probing=fresh;requeue(std::move(op));return;
   }
   if(!whole&&fresh.size()==1){refusedGroup=fresh.first();strip(op,refusedGroup);notSaved_[op.id+"|"+refusedGroup]=error.message;report=true;
    SaveOperation next=op;if(newer)next=merged(next,*newer);
    if(applyOperation(acceptedDocument(),next)==sent){notSaved_[id+"|*"]=error.message;saveQueue_.erase(std::remove_if(saveQueue_.begin(),saveQueue_.end(),[&](const SaveOperation& queuedOp){return queuedOp.key==op.key;}),saveQueue_.end());}
    else requeue(std::move(op));}
   else if(newer){
    // What it refused was edited again since: the newer edit decides.
    op.values.clear();op.controls.clear();requeue(std::move(op));
   }else{notSaved_[op.id+"|*"]=error.message;report=true;}
  }
  if(!report)return;
  // A destination that isn't shown is named in the footer.
  QString label=error.details["profileLabel"].toString();for(const auto& value:draft_["profiles"].toArray())if(label.isEmpty()&&value.toObject()["id"]==id)label=value.toObject()["label"].toString();if(label.isEmpty())label=id;
  // An add refused outright takes the routes waiting on it, so none waits for it indefinitely.
  if(refusedAdd(id))dropRoutesTo(id,putgd::strings::settings::settings_window::routes_not_saved(label));
  if(id!=profileId_->text()){
   for(auto* line:{status_,destinationStatus_}){plain(line);line->setProperty("errorCode",error.code);Ui::feedback(line,putgd::strings::settings::settings_window::not_saved_reason(label,error.message),true);}
   return;
  }
  // The shown destination: the footer says why, about the values that were sent. A field's own
  // message stays the form's, so a refusal never lands under a value being typed.
  if(error.code=="s3_settings_invalid"&&!QStringList{"region","endpoint"}.contains(field)){
   QString bucket=submitted["settings"].toObject()["bucket"].toString();for(const auto& value:sent["profiles"].toArray())if(value.toObject()["id"]==id)bucket=value.toObject()["settings"].toObject()["bucket"].toString();QString reason;
   if(field.isEmpty()||field=="bucket"){if(bucket.isEmpty())reason=putgd::strings::settings::settings_window::enter_bucket_name();else if(bucket.contains('/')||bucket.contains(':')||bucket.contains(' '))reason=putgd::strings::settings::settings_window::bucket_name_only();else if(bucket.toUtf8().size()<3||bucket.toUtf8().size()>63)reason=putgd::strings::settings::settings_window::bucket_length();}
   const auto message=reason.isEmpty()?error.message:putgd::strings::settings::settings_window::invalid_s3_settings(reason);
   for(auto* line:{status_,destinationStatus_}){plain(line);line->setProperty("errorCode",error.code);line->setProperty("errorField",field.isEmpty()&&!reason.isEmpty()?QStringLiteral("bucket"):field);line->setToolTip(error.code);Ui::feedback(line,message,true);}
   placeConflictBanners();return;
  }
  if(error.code.startsWith("http_")&&uploader_)uploader_->showProblem(field,error.message);
  // #1872: beside the Nextcloud or WebDAV field it names.
  if(error.code=="webdav_settings_invalid"&&dav_)dav_->showProblem(field=="allowInsecureHttp"||field.isEmpty()?(dav_->provider()==dav::nextcloudId?QStringLiteral("server"):QStringLiteral("address")):field,error.message);
  // #1871: a refused SFTP field gets its message beside it, as a local check would show it.
  if(error.code=="sftp_settings_invalid"&&sftpPanel_)sftpPanel_->showProblem(field,error.message);
  status(error);return;
 }
 QWidget* control=nullptr;
 if(op.kind==Kind::Global){
  // The refused path stops; the operation's other paths are sent again.
  QString refused;for(auto it=op.values.cbegin();it!=op.values.cend();++it)if(!at.isEmpty()&&(within(at,it.key())||within(it.key(),at)))refused=it.key();
  if(refused.isEmpty()&&op.values.size()==1)refused=op.values.firstKey();
  const bool theme=op.values.contains(themePath);
  if(!refused.isEmpty()){control=op.controls.value(refused).data();op.values.remove(refused);op.controls.remove(refused);if(!queued(refused))notSaved_["|"+refused]=error.message;if(!op.values.isEmpty())requeue(std::move(op));}
  else notSaved_["|"+op.key]=error.message;
  if(theme&&!queued(themePath))endAppearancePreview();
  if(control&&!formOwnsFeedback(control)&&control!=typingControl_)inlineError(control,error.message);
  status(error);return;
 }
 // A refused order goes back to the accepted one; a refused removal stays in the window.
 if(op.kind==Kind::Order&&!queued("order"))restoreReorderBaseline();
 else notSaved_["|"+op.key]=error.message;
 status(error);
}
// #1701: a destination that couldn't be saved is named once the queue is sent, so a save that
// went through never hides one that didn't. The shown one's own line says it already.
void SettingsWindow::showUnsavedDestinations(){
 if(conflict_||autosaveBlocked_)return;
 QString text;
 if(!removedElsewhere_.isEmpty())text=removedElsewhere_.takeFirst();
 const auto shown=profileId_->text();
 for(auto it=notSaved_.cbegin();text.isEmpty()&&it!=notSaved_.cend();++it){
  const auto id=it.key().section('|',0,0);if(id.isEmpty()||id==shown)continue;
  QString label=id;for(const auto& value:draft_["profiles"].toArray())if(value.toObject()["id"]==id)label=value.toObject()["label"].toString();
  text=putgd::strings::settings::settings_window::not_saved_reason(label,it.value());
 }
 if(!text.isEmpty()){for(auto* line:{status_,destinationStatus_})if(line->text()!=text){plain(line);line->setProperty("errorCode",QStringLiteral("settings_not_saved"));Ui::feedback(line,text,true);}return;}
 // Region and Endpoint feedback belongs to the form (updateRegionFeedback); an answer leaves it.
 if(!dirty_)for(auto* label:{status_,destinationStatus_})if(!QStringList{"region","endpoint"}.contains(label->property("errorField").toString()))Ui::feedback(plain(label),{});
}
// Unsaved: queued, refused, being typed, or a draft only the form holds, such as one restored
// from a checkpoint, which is never sent by itself.
void SettingsWindow::settleDirty(){dirty_=savePending()||!notSaved_.isEmpty()||typingControl_||candidate()!=settings_.document();}
void SettingsWindow::autosaveFailure(const Error& error){
 autosaveBlocked_=true;if(error.code=="config_conflict")conflict_=true;
 // The theme shown goes back to the accepted one; the queue keeps the pick for Retry saving.
 endAppearancePreview();
 // A conflicting reorder is not kept: the list goes back to the saved order.
 const bool reordered=conflict_&&reorderPending_;if(reordered)restoreReorderBaseline();
 auto message=error;if(conflict_)message.message=reordered?strings::settings::notice::followed_by(conflictMessage(),strings::settings::settings_window::order_restored()):conflictMessage();else message.message=strings::settings::notice::followed_by(message.message,putgd::strings::settings::settings_window::retry_saving_when_ready());status(message);
 for(auto* button:std::as_const(retryAutosave_))button->setVisible(true);showConflictActions();
 settleDirty();settleSaveWaiters(error);emit viewStateChanged();
}
// #1704: Retry saving sends the kept queue. After a conflict the resident reads the file again
// first, and saving stays stopped, with the file's own line saying why, unless that file is valid:
// a refused file's revision must never let these edits overwrite it.
// The file has been read again since an add's answer was lost: removals waiting on it are decided.
void SettingsWindow::reconciled(){for(auto& op:saveQueue_)op.reconciling=false;}
void SettingsWindow::retrySaving(){
 if(resetting_)return;
 flushTyping();
 // An add's answer was lost and the file hasn't been read since: Retry waits until it is. If that
 // fails, the removal stays pending and Retry saving stays.
 if(!conflict_&&std::any_of(saveQueue_.cbegin(),saveQueue_.cend(),[](const SaveOperation& op){return op.reconciling;})){
  for(auto* button:std::as_const(retryAutosave_))button->setEnabled(false);
  settings_.refreshSnapshot([g=QPointer<SettingsWindow>(this)](Error e){
   if(!g)return;
   for(auto* button:std::as_const(g->retryAutosave_))button->setEnabled(true);
   if(e){g->status(e);emit g->viewStateChanged();return;}
   g->reconciled();g->retrySaving();});
  return;}
 if(!conflict_){autosaveBlocked_=false;for(auto* button:std::as_const(retryAutosave_))button->hide();if(restoredDraft_){if(!replayRestoredDraft()){autosaveBlocked_=true;for(auto* button:std::as_const(retryAutosave_))button->show();emit viewStateChanged();return;}}else if(!savePending())queueDraftDifferences({});drainSaves();return;}
 for(auto* button:std::as_const(retryAutosave_))button->setEnabled(false);
 settings_.reloadAsync([g=QPointer<SettingsWindow>(this)](Result result){
  if(!g)return;
  for(auto* button:std::as_const(g->retryAutosave_))button->setEnabled(true);
  g->showFileError();
  const auto code=g->settings_.metadata()["validation"].toObject()["error"].toObject()["code"].toString();
  if(!code.isEmpty()&&code!="config_missing"){emit g->viewStateChanged();return;}
  if(!result){g->status(result.error);emit g->viewStateChanged();return;}
  g->reconciled();g->retryAfterConflict();g->drainSaves();
 });
}
// Retry saving after a conflict: the window takes the file as it is now with its queued edits on
// top, and those edits are applied to it; a value that couldn't be saved stays as typed.
void SettingsWindow::retryAfterConflict(){
 // Anything typed while the file was read again goes into the queue first.
 flushTyping();
 // A restored checkpoint's own edits: what its draft holds that the configuration it was based on
 // doesn't. In a running window the queue already holds every edit, and the rest of the file is
 // someone else's.
 if(restoredDraft_&&!replayRestoredDraft()){conflict_=true;showConflictActions();settleSaveWaiters(actionSaveError());emit viewStateChanged();return;}
 // A queued value equal to what this window last had accepted changes nothing of the user's, so it
 // never puts back what was changed elsewhere since.
 {QHash<QString,QJsonObject> before;for(const auto& value:baseDocument_["profiles"].toArray())before.insert(value.toObject()["id"].toString(),value.toObject());
  for(auto& op:saveQueue_){
   if(op.kind==SaveOperation::Kind::Global){
    // A route's destination and profileId stay together: both go, or neither.
    const auto unchanged=[&](const QString& path){return !op.values.contains(path)||valueAt(baseDocument_,pathParts(path))==op.values.value(path);};
    for(auto it=op.values.begin();it!=op.values.end();){const auto& path=it.key();bool drop=valueAt(baseDocument_,pathParts(path))==it.value();
     if(drop&&(path.endsWith("/destination")||path.endsWith("/profileId"))&&op.key.startsWith("routing:")){const auto route=path.section('/',0,-2);drop=unchanged(route+"/destination")&&unchanged(route+"/profileId");}
     if(drop){op.controls.remove(it.key());it=op.values.erase(it);}else ++it;}}
   else if(op.kind==SaveOperation::Kind::Fields&&before.contains(op.id)){
    // A group, such as Region with Endpoint, goes whole if any of it changed.
    const auto unchanged=[&](const QString& path){return !op.values.contains(path)||valueAt(before.value(op.id),pathParts(path))==op.values.value(path);};
    for(auto it=op.values.begin();it!=op.values.end();){const auto group=fieldGroup(it.key(),op.profile["provider"].toString());const bool drop=!it.key().isEmpty()&&std::all_of(group.cbegin(),group.cend(),unchanged);if(drop){op.controls.remove(it.key());it=op.values.erase(it);}else ++it;}}
  }
  saveQueue_.erase(std::remove_if(saveQueue_.begin(),saveQueue_.end(),[](const SaveOperation& op){return op.kind==SaveOperation::Kind::Global&&op.values.isEmpty();}),saveQueue_.end());}
 // A destination added here and never saved, with nothing queued for it, stays: it goes again as
 // an add. One this window had saved and the file no longer has was removed elsewhere.
 QSet<QString> known;for(const auto& value:baseDocument_["profiles"].toArray())known.insert(value.toObject()["id"].toString());
 for(const auto& id:profileOrder())if(!known.contains(id)&&!std::any_of(saveQueue_.cbegin(),saveQueue_.cend(),[&id](const SaveOperation& op){return op.kind==SaveOperation::Kind::Fields&&op.id==id;})){
  queueWholeDestination(id,nullptr);for(auto& op:saveQueue_)if(op.key=="destination:"+id)op.adding=true;}
 // Edits of destinations removed elsewhere are dropped; adds whose ID was taken get a fresh one.
 // By key: dropping one may drop routes queued before it, so positions move.
 {QStringList keys;for(const auto& op:std::as_const(saveQueue_))keys.append(op.key);
  for(const auto& key:std::as_const(keys)){int i=0;while(i<saveQueue_.size()&&saveQueue_[i].key!=key)++i;if(i==saveQueue_.size())continue;auto op=saveQueue_.takeAt(i);if(meetsPreconditions(op))saveQueue_.insert(qMin(i,int(saveQueue_.size())),std::move(op));}}
 // A route to a destination that neither the file has nor this window adds isn't kept.
 {QSet<QString> adding;for(const auto& op:std::as_const(saveQueue_))if(op.kind==SaveOperation::Kind::Fields&&op.adding)adding.insert(op.id);
  QSet<QString> missing;for(const auto& op:std::as_const(saveQueue_))if(op.key.startsWith("routing:"))for(auto it=op.values.cbegin();it!=op.values.cend();++it){const auto id=it.value().isObject()?it.value().toObject().value("profileId").toString():it.key().endsWith("/profileId")?it.value().toString():QString();if(!id.isEmpty()&&!acceptedHas(id)&&!adding.contains(id))missing.insert(id);}
  for(const auto& id:std::as_const(missing))dropRoutesTo(id);}
 checkQueue();
 storeProfile();
 const auto shown=profileId_->text();const auto before=candidate();const auto previousOrder=profileOrder();
 auto rebuilt=acceptedDocument();for(const auto& op:std::as_const(saveQueue_))rebuilt=applyOperation(rebuilt,op);
 auto profiles=rebuilt["profiles"].toArray();
 for(auto it=notSaved_.cbegin();it!=notSaved_.cend();++it){
  const auto id=it.key().section('|',0,0),group=it.key().section('|',1);if(id.isEmpty()||group=="*")continue;
  QJsonObject typed;for(const auto& value:before["profiles"].toArray())if(value.toObject()["id"]==id)typed=value.toObject();
  for(int i=0;i<profiles.size();++i)if(profiles[i].toObject()["id"]==id){QJsonValue profile=profiles[i];for(const auto& field:group.split('+'))profile=withValue(profile,pathParts(field),0,valueAt(typed,pathParts(field)));profiles[i]=profile;}
 }
 // A route to a destination this window added and hasn't saved yet stays in the form, to go once
 // that destination is saved. One removed elsewhere is in neither the file nor the rebuilt list.
 QSet<QString> kept;for(const auto& value:std::as_const(profiles))kept.insert(value.toObject()["id"].toString());
 for(const auto& path:routingPaths()){const auto route=routeOf(path);const auto id=valueAt(before,pathParts(route)).toObject().value("profileId").toString();if(!id.isEmpty()&&kept.contains(id)&&!acceptedHas(id))rebuilt=withValue(rebuilt,pathParts(path),0,valueAt(before,pathParts(path))).toObject();}
 // A setting the resident refused stays as typed too, so the form still shows what isn't saved.
 for(auto it=notSaved_.cbegin();it!=notSaved_.cend();++it)if(it.key().startsWith("|/")){const auto path=it.key().mid(1);rebuilt=withValue(rebuilt,pathParts(path),0,valueAt(before,pathParts(path))).toObject();}
 rebuilt["profiles"]=profiles;
 // Editors and typed credentials follow their destination by ID; a destination's editor is
 // rebuilt from its new values, keeping the other services it retains.
 QHash<QString,QJsonValue> editors;QHash<QString,QHash<QString,CredentialInputs>> credentials;
 for(int i=0;i<previousOrder.size();++i){if(i<profileEditors_.size()){auto editor=profileEditors_[i].toObject();editor.remove("id");editors.insert(previousOrder[i],editor.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(editor));}if(i<credentialDrafts_.size())credentials.insert(previousOrder[i],std::move(credentialDrafts_[i]));}
 profileEditors_={};credentialDrafts_.clear();
 for(const auto& value:std::as_const(profiles)){const auto id=value.toObject()["id"].toString();profileEditors_.append(editors.value(id,QJsonValue::Null));credentialDrafts_.append(credentials.take(id));}
 loading_=true;draft_=rebuilt;baseDocument_=settings_.document();baseRevision_=settings_.revision();observed_=settings_.metadata()["observedRevision"].toString();conflict_=false;autosaveBlocked_=false;reorderPending_=false;
 for(auto* button:std::as_const(retryAutosave_))button->hide();
 populate();loading_=true;profile_->setCurrentIndex(profile_->findData(shown));loadProfile();loading_=false;
 Ui::feedback(plain(status_),{});plain(destinationStatus_);showConflictActions();updateRegionFeedback();refreshMetadata();refreshDestinationList();refreshCredentialHint();
}
void SettingsWindow::endAppearancePreview(){
 if(!std::exchange(appearancePreviewed_,false))return;
 emit appearancePreview({});
}
QWidget* SettingsWindow::settingsField(const QString& field)const{
 if(field=="accountId")return r2AccountId_;
 if(field=="jurisdiction")return r2Jurisdiction_;
 return s3_.value(field);
}
Error SettingsWindow::moveToCloudflareR2(){
 const Error unavailable{"control_unavailable",putgd::strings::settings::settings_window::r2_move_unavailable(),{}};
 if(loading_||providerType_->currentData()!="s3")return unavailable;
 flushTyping();storeProfile();
 auto profiles=draft_["profiles"].toArray();if(profileIndex_<0||profileIndex_>=profiles.size())return unavailable;
 auto profile=profiles[profileIndex_].toObject();
 const auto settings=r2::fromS3Settings(profile["settings"].toObject());
 if(!settings){status(unavailable);return unavailable;}
 // What Cloudflare R2 would refuse, such as a Link domain it can't use, is said first and nothing
 // moves: a refused move would otherwise save without that value while the form still shows it.
 if(const auto invalid=r2::validate(*settings)){const Error error{"r2_move_refused",putgd::strings::settings::settings_window::before_moving_to_r2(invalid.message),invalid.details};status(error);return error;}
 // In place: the same ID, so routes, shortcuts and the default still name it, and the same
 // credential reference, so its stored keys stay with it.
 profile["provider"]=r2::providerId;profile["settings"]=*settings;
 while(profileEditors_.size()<profiles.size())profileEditors_.append(QJsonValue::Null);
 profileEditors_[profileIndex_]=QJsonValue::Null;
 profiles[profileIndex_]=profile;draft_["profiles"]=profiles;
 // One Fields operation on the existing ID: the service and its settings change together.
 serviceSwitched_[profile["id"].toString()]=r2::providerId;
 // The bucket now shown came with the moved account and jurisdiction (#1699).
 r2BucketFrom_[profile["id"].toString()]=(*settings)["accountId"].toString()+"|"+(*settings)["jurisdiction"].toString();
 for(auto it=notSaved_.begin();it!=notSaved_.end();)if(it.key().startsWith(profile["id"].toString()+"|"))it=notSaved_.erase(it);else ++it;
 loadProfile();dirty();queueEdit(providerType_,"/profiles/{profile}");return {};
}

void SettingsWindow::refreshCredentialHint(){
 if(!credentialHint_)return;
 findControl<QPushButton*>("unlockCredentials")->hide();credentialHint_->clear();credentialForm_->setRowVisible(PreferenceRows::rowFor(credentialHint_),false);access_->setPlaceholderText({});secret_->setPlaceholderText({});token_->setPlaceholderText(putgd::strings::settings::settings_window::paste_a_session_token_optional());
 uploader_->setStored({},false);sftpPanel_->setStored({},false);gcsPanel_->setStored(false,false);gdrivePanel_->setStored(false,false,false);dropboxPanel_->setStored(false,false,false);catboxPanel_->setStored(false,false);
 if(!QStringList{"s3","backblaze-b2",r2::providerId,gcs::providerId,gdrive::providerId,dropbox::providerId,catbox::catboxId,dav::nextcloudId,dav::webdavId,CustomUploaderPanel::provider(),SftpPanel::provider()}.contains(providerType_->currentData().toString())||initialProfile_||profileIndex_<0)return;
 const auto id=profileId_->text();const auto revision=settings_.revision();
 // The saved credentials are this destination's only while it is saved as the service shown: a
 // switch not saved yet (such as S3 to Cloudflare R2) shows no other service's key (#1699).
 const auto savedAs=[this](const QString& profileId){for(const auto& value:settings_.document()["profiles"].toArray())if(value.toObject()["id"]==profileId)return value.toObject()["provider"].toString();return QString();};
 if(savedAs(id)!=providerType_->currentData().toString())return;
 settings_.request("setup.credentialHint",{{"profileId",id},{"expectedRevision",revision}},this,[g=QPointer<SettingsWindow>(this),id,revision,savedAs](Error error,QJsonObject hint){
  if(!g||g->profileId_->text()!=id||g->settings_.revision()!=revision||!QStringList{"s3","backblaze-b2",r2::providerId,gcs::providerId,gdrive::providerId,dropbox::providerId,catbox::catboxId,dav::nextcloudId,dav::webdavId,CustomUploaderPanel::provider(),SftpPanel::provider()}.contains(g->providerType_->currentData().toString())||savedAs(id)!=g->providerType_->currentData().toString())return;
  if(error)return;
  // #2079: whether this destination's Encrypted links passphrase is loaded, never the passphrase; only a current answer counts.
  if(g->encryptPanel_)g->encryptPanel_->setPassphraseLoaded(hint["encryptPassphraseLoaded"].toBool());
  // Catbox: whether a userhash is stored, never the userhash.
  if(g->providerType_->currentData()==catbox::catboxId){
   QStringList stored;for(const auto& value:hint["storedValues"].toArray())stored.append(value.toString());
   const bool hasUserhash=stored.contains(catbox::userhashKey());
   const bool keychain=hint["mode"]=="keychain";const bool loaded=hint["available"].toBool();
   const bool locked=hint.contains("locked")?hint["locked"].toBool():(keychain&&!loaded);
   g->catboxPanel_->setStored(hasUserhash,!locked);
   const bool needed=g->catboxPanel_->usesUserhash();
   g->findControl<QPushButton*>("unlockCredentials")->setVisible(needed&&locked);
   g->credentialAvailability_[id]=!needed||hasUserhash||locked;g->refreshDestinationList();
   g->credentialForm_->setRowVisible(PreferenceRows::rowFor(g->credentialHint_),true);
   if(locked)Ui::feedback(g->credentialHint_,putgd::strings::settings::settings_window::locked_in_the_system_keychain());
   else if(hasUserhash)Ui::feedback(g->credentialHint_,putgd::strings::settings::settings_window::cred::userhash_stored()+QStringLiteral(" · ")+(keychain?putgd::strings::settings::settings_window::in_the_system_keychain():putgd::strings::settings::settings_window::cred::for_this_session()));
   else Ui::feedback(g->credentialHint_,putgd::strings::settings::settings_window::cred::none_stored());
   if(g->updateProviderVisibility_)g->updateProviderVisibility_();
   g->updateStoreButtons();
   return;
  }
  // #2359: Dropbox optional App key override and OAuth session; never displays tokens or keys.
  if(g->providerType_->currentData()==dropbox::providerId){
   QStringList stored;for(const auto& value:hint["storedValues"].toArray())stored.append(value.toString());
   const bool hasClient=stored.contains(dropbox::appKeyKey());
   const bool hasSession=stored.contains(dropbox::oauthSessionKey());
   const bool keychain=hint["mode"]=="keychain";const bool loaded=hint["available"].toBool();
   const bool locked=hint.contains("locked")?hint["locked"].toBool():(keychain&&!loaded);
   g->dropboxPanel_->setStored(hasClient,hasSession,!locked);
   if(g->updateProviderVisibility_)g->updateProviderVisibility_();
   g->findControl<QPushButton*>("unlockCredentials")->setVisible(locked);
   g->credentialAvailability_[id]=hasSession||locked;g->refreshDestinationList();
   g->credentialForm_->setRowVisible(PreferenceRows::rowFor(g->credentialHint_),true);
   QStringList parts;
   if(hasSession)parts.append(putgd::strings::settings::settings_window::cred::dropbox_session_stored());
   if(hasClient)parts.append(putgd::strings::settings::settings_window::cred::custom_app_key_stored());
   else if(dropbox::hasBuiltInOAuthClient())parts.append(putgd::strings::settings::settings_window::cred::built_in_app_key());
   if(locked)Ui::feedback(g->credentialHint_,putgd::strings::settings::settings_window::locked_in_the_system_keychain());
   else if(!parts.isEmpty())Ui::feedback(g->credentialHint_,parts.join(QStringLiteral(" · "))+QStringLiteral(" · ")+(keychain?putgd::strings::settings::settings_window::in_the_system_keychain():putgd::strings::settings::settings_window::cred::for_this_session()));
   else Ui::feedback(g->credentialHint_,putgd::strings::settings::settings_window::cred::none_stored());
   g->updateStoreButtons();
   return;
  }
  // #2346: Google Drive OAuth Desktop client JSON and OAuth session; never displays tokens or client_secret.
  if(g->providerType_->currentData()==gdrive::providerId){
   QStringList stored;for(const auto& value:hint["storedValues"].toArray())stored.append(value.toString());
   const bool hasClient=stored.contains(gdrive::oauthClientKey());
   const bool hasSession=stored.contains(gdrive::oauthSessionKey());
   const bool keychain=hint["mode"]=="keychain";const bool loaded=hint["available"].toBool();
   const bool locked=hint.contains("locked")?hint["locked"].toBool():(keychain&&!loaded);
   g->gdrivePanel_->setStored(hasClient,hasSession,!locked);
   if(g->updateProviderVisibility_)g->updateProviderVisibility_();
   g->findControl<QPushButton*>("unlockCredentials")->setVisible(locked);
   g->credentialAvailability_[id]=hasSession||locked;g->refreshDestinationList();
   g->credentialForm_->setRowVisible(PreferenceRows::rowFor(g->credentialHint_),true);
   QStringList parts;
   if(hasSession)parts.append(putgd::strings::settings::settings_window::cred::google_session_stored());
   if(hasClient)parts.append(putgd::strings::settings::settings_window::cred::custom_oauth_client_stored());
   else if(gdrive::hasBuiltInOAuthClient())parts.append(putgd::strings::settings::settings_window::cred::built_in_oauth_client());
   if(locked)Ui::feedback(g->credentialHint_,putgd::strings::settings::settings_window::locked_in_the_system_keychain());
   else if(!parts.isEmpty())Ui::feedback(g->credentialHint_,parts.join(QStringLiteral(" · "))+QStringLiteral(" · ")+(keychain?putgd::strings::settings::settings_window::in_the_system_keychain():putgd::strings::settings::settings_window::cred::for_this_session()));
   else Ui::feedback(g->credentialHint_,putgd::strings::settings::settings_window::cred::none_stored());
   g->updateStoreButtons();
   return;
  }
  // #2339: a Google Cloud Storage destination's Service Account JSON key; never displays email, project or key material.
  if(g->providerType_->currentData()==gcs::providerId){
   QStringList stored;for(const auto& value:hint["storedValues"].toArray())stored.append(value.toString());
   const bool hasKey=stored.contains(gcs::serviceAccountKey());
   const bool keychain=hint["mode"]=="keychain";const bool loaded=hint["available"].toBool();
   const bool locked=hint.contains("locked")?hint["locked"].toBool():(keychain&&!loaded);
   g->gcsPanel_->setStored(hasKey,!locked);
   g->findControl<QPushButton*>("unlockCredentials")->setVisible(locked);
   g->credentialAvailability_[id]=hasKey||locked;g->refreshDestinationList();
   g->credentialForm_->setRowVisible(PreferenceRows::rowFor(g->credentialHint_),true);
   if(locked)Ui::feedback(g->credentialHint_,putgd::strings::settings::settings_window::locked_in_the_system_keychain());
   else if(hasKey)Ui::feedback(g->credentialHint_,putgd::strings::settings::settings_window::cred::service_account_key_stored()+QStringLiteral(" · ")+(keychain?putgd::strings::settings::settings_window::in_the_system_keychain():putgd::strings::settings::settings_window::cred::for_this_session()));
   else Ui::feedback(g->credentialHint_,putgd::strings::settings::settings_window::cred::none_stored());
   g->updateStoreButtons();
   return;
  }
  // #1871: an SFTP destination's password and key passphrase, each optional: which are stored, never a value.
  if(g->providerType_->currentData()==SftpPanel::provider()){
   QStringList stored;for(const auto& value:hint["storedValues"].toArray())stored.append(value.toString());
   const bool keychain=hint["mode"]=="keychain";const bool loaded=hint["available"].toBool();
   const bool locked=hint.contains("locked")?hint["locked"].toBool():(keychain&&!loaded);
   g->sftpPanel_->setStored(stored,!locked);
   g->findControl<QPushButton*>("unlockCredentials")->setVisible(locked);
   g->credentialAvailability_[id]=true;g->refreshDestinationList();
   // #1892: the fields say what is stored (•••• stored, Clear); this row only says the keychain is locked.
   g->credentialForm_->setRowVisible(PreferenceRows::rowFor(g->credentialHint_),locked);
   const bool password=stored.contains("password"),passphrase=stored.contains("passphrase");
   if(locked)Ui::feedback(g->credentialHint_,putgd::strings::settings::settings_window::locked_in_the_system_keychain());
   else Ui::feedback(g->credentialHint_,!password&&!passphrase?putgd::strings::settings::settings_window::cred::none_stored_ssh():(password&&passphrase?putgd::strings::settings::settings_window::cred::password_passphrase_stored():password?putgd::strings::settings::settings_window::cred::password_stored():putgd::strings::settings::settings_window::cred::passphrase_stored())+QStringLiteral(" · ")+(keychain?putgd::strings::settings::settings_window::in_the_system_keychain():putgd::strings::settings::settings_window::cred::for_this_session()));
   g->updateStoreButtons();
   return;
  }
  // #1361: a custom uploader stores named values. The hint says which are loaded, never a value.
  if(g->providerType_->currentData()==CustomUploaderPanel::provider()){
   QStringList stored;for(const auto& value:hint["storedValues"].toArray())stored.append(value.toString());
   const int missing=int(hint["missingValues"].toArray().size());const bool keychain=hint["mode"]=="keychain";const bool loaded=hint["available"].toBool();const bool needed=!stored.isEmpty()||missing>0;
   const bool locked=hint.contains("locked")?hint["locked"].toBool():(keychain&&!loaded);
   g->uploader_->setStored(stored,!locked);
   g->findControl<QPushButton*>("unlockCredentials")->setVisible(locked&&needed);
   g->credentialAvailability_[id]=!needed||missing==0||locked;g->refreshDestinationList();
   g->credentialForm_->setRowVisible(PreferenceRows::rowFor(g->credentialHint_),true);
   const auto where=keychain?putgd::strings::settings::settings_window::in_the_system_keychain():putgd::strings::settings::settings_window::cred::for_this_session();
   if(!needed)Ui::feedback(g->credentialHint_,putgd::strings::settings::settings_window::request_has_no_secret_values());
   else if(locked)Ui::feedback(g->credentialHint_,putgd::strings::settings::settings_window::locked_in_the_system_keychain());
   else{QStringList parts{stored.isEmpty()?putgd::strings::settings::settings_window::cred::none_stored():putgd::strings::settings::settings_window::cred::secrets_stored(stored.size())};if(missing)parts<<putgd::strings::settings::settings_window::cred::secrets_not_stored_yet(missing);if(!stored.isEmpty())parts<<where;Ui::feedback(g->credentialHint_,parts.join(QStringLiteral(" · ")));}
   g->updateStoreButtons();
   return;
  }
  const bool keychain=hint["mode"]=="keychain";const bool loaded=hint["available"].toBool();
  const bool locked=hint.contains("locked")?hint["locked"].toBool():(keychain&&!loaded);
  g->findControl<QPushButton*>("unlockCredentials")->setVisible(locked);g->credentialAvailability_[id]=loaded||locked;g->refreshDestinationList();g->credentialForm_->setRowVisible(PreferenceRows::rowFor(g->credentialHint_),true);
  if(loaded){
   // Only the short identifying prefix, never the key.
   {QStringList parts{hint["accessKeyHint"].toString()+QStringLiteral(" · ")+(g->providerType_->currentData()==dav::nextcloudId?putgd::strings::settings::settings_window::cred::app_password_stored():g->providerType_->currentData()==dav::webdavId?putgd::strings::settings::settings_window::cred::password_stored():putgd::strings::settings::settings_window::cred::secret_key_stored())};if(hint["tokenStored"].toBool()&&!dav::isDav(g->providerType_->currentData().toString()))parts<<putgd::strings::settings::settings_window::cred::session_token_stored();parts<<(keychain?putgd::strings::settings::settings_window::in_the_system_keychain():putgd::strings::settings::settings_window::cred::for_this_session());Ui::feedback(g->credentialHint_,parts.join(QStringLiteral(" · ")));}
   g->access_->setPlaceholderText(putgd::strings::settings::settings_window::cred::type_new_key_id());g->secret_->setPlaceholderText(putgd::strings::settings::settings_window::cred::type_new_secret());if(hint["tokenStored"].toBool())g->token_->setPlaceholderText(putgd::strings::settings::settings_window::cred::type_new_token());
  }else Ui::feedback(g->credentialHint_,locked?putgd::strings::settings::settings_window::locked_in_the_system_keychain():putgd::strings::settings::settings_window::cred::none_stored());
 });
}
void SettingsWindow::refreshDestinationList(const QJsonObject& document){
 if(!destinationList_)return;
 const QSignalBlocker block(destinationList_);const auto doc=document.isEmpty()?candidate():document;const auto profiles=doc["profiles"].toArray();
 findControl<QWidget*>("destinationContent")->setVisible(!profiles.isEmpty());findControl<QWidget*>("destinationScroll")->setVisible(!profiles.isEmpty());findControl<QLabel*>("destinationsEmpty")->setVisible(profiles.isEmpty());
 {
  const bool empty=profiles.isEmpty();
  auto* start=findControl<QWidget*>("destinationStart");
  auto* choices=findControl<QWidget*>("firstDestinationActions");
  auto* target=empty?choices:destinationRail_;
  if(addDestination_->parentWidget()!=target){
   // A single Add action keeps its menu, focus behavior and automation ID.
   auto* box=static_cast<QBoxLayout*>(target->layout());
   box->insertWidget(empty?0:box->count(),addDestination_);
   for(const auto* key:{"alignLeft","uiNavRow","uiFlush"})addDestination_->setProperty(key,!empty);
   Ui::role(addDestination_,empty?"primary":"quiet");
   addDestination_->show();
  }
  start->setVisible(empty);
  destinationRail_->setVisible(!empty);
 }
 // Rows are updated in place: rebuilding them here, which runs when a press changes the
 // selection, would drop the view's pressed row, so the drag that follows never starts.
 while(destinationList_->count()>profiles.size())delete destinationList_->takeItem(destinationList_->count()-1);int row=0;const auto actions=doc["actions"].toObject();bool selectedDefault=false;
 for(const auto& value:profiles){const auto profile=value.toObject();bool isDefault=true;if(doc.contains("captureDefaults")){const auto capture=doc["captureDefaults"].toObject();isDefault=capture["destination"]=="upload"&&capture["profileId"]==profile["id"];}else for(const auto& action:Settings::actionNames())if(actions[action].toObject()["profileId"]!=profile["id"]||actions[action].toObject()["destination"]!="upload")isDefault=false;const auto s=profile["settings"].toObject();const bool proton=profile["provider"]=="proton-drive";const bool gdriveProfile=profile["provider"]==gdrive::providerId;const bool dropboxProfile=profile["provider"]==dropbox::providerId;const bool uguuProfile=UguuPanel::handles(profile["provider"].toString());const bool catboxProfile=CatboxPanel::handles(profile["provider"].toString());const bool imgurProfile=ImgurPanel::handles(profile["provider"].toString());const bool davProfile=dav::isDav(profile["provider"].toString());const bool needsCredentials=credentialAvailability_.contains(profile["id"].toString())&&!credentialAvailability_.value(profile["id"].toString());
  // The state's tone is set as the state is chosen (setup, credentials, checked), so the row's style and its Add
  // credentials button never read the state's words.
  enum class Tone{Ready,Setup,Credentials};Tone tone=Tone::Ready;
  const auto setup=[&](const QString& text){tone=Tone::Setup;return text;};
  const auto credentials=[&]{tone=Tone::Credentials;return putgd::strings::settings::settings_window::state::needs_credentials();};
  const auto checked=[&](const QString& passed,const QString& testFailed,const QString& uploadFailed,const QString& untested){if(checkState(profile)=="failed")tone=Tone::Setup;return checkText(profile,passed,testFailed,uploadFailed,untested);};
  QString state=davProfile?(profile["provider"]==dav::nextcloudId?(s["server"].toString().isEmpty()?setup(putgd::strings::settings::settings_window::state::needs_server()):s["accountName"].toString().isEmpty()?setup(putgd::strings::settings::settings_window::state::signed_out()):needsCredentials?credentials():checked(putgd::strings::settings::settings_window::state::connected(),putgd::strings::settings::settings_window::state::test_failed(),putgd::strings::settings::settings_window::state::needs_testing(),putgd::strings::settings::settings_window::state::ready_to_test())):(s["address"].toString().isEmpty()?setup(putgd::strings::settings::settings_window::state::needs_folder_address()):needsCredentials?credentials():checked(putgd::strings::settings::settings_window::state::connected(),putgd::strings::settings::settings_window::state::test_failed(),putgd::strings::settings::settings_window::state::needs_testing(),putgd::strings::settings::settings_window::state::ready_to_test()))):gdriveProfile?(s["accountId"].toString().isEmpty()&&s["accountName"].toString().isEmpty()?setup(putgd::strings::settings::settings_window::state::signed_out()):s["folderId"].toString().isEmpty()?setup(putgd::strings::settings::settings_window::state::choose_folder()):needsCredentials?credentials():checked(putgd::strings::settings::settings_window::state::connected(),putgd::strings::settings::settings_window::state::test_failed(),putgd::strings::settings::settings_window::state::needs_testing(),putgd::strings::settings::settings_window::state::ready_to_test())):dropboxProfile?(s["accountId"].toString().isEmpty()&&s["accountName"].toString().isEmpty()?setup(putgd::strings::settings::settings_window::state::signed_out()):needsCredentials?credentials():checked(putgd::strings::settings::settings_window::state::connected(),putgd::strings::settings::settings_window::state::test_failed(),putgd::strings::settings::settings_window::state::needs_testing(),putgd::strings::settings::settings_window::state::ready_to_test())):catboxProfile?(catbox::usesUserhash(profile["provider"].toString(),s)&&needsCredentials?credentials():checked(putgd::strings::settings::settings_window::state::connected(),putgd::strings::settings::settings_window::state::test_failed(),putgd::strings::settings::settings_window::state::needs_testing(),putgd::strings::settings::settings_window::state::ready_to_test())):uguuProfile?(s["server"].toString().isEmpty()?setup(putgd::strings::settings::settings_window::state::needs_server()):checked(putgd::strings::settings::settings_window::state::connected(),putgd::strings::settings::settings_window::state::test_failed(),putgd::strings::settings::settings_window::state::needs_testing(),putgd::strings::settings::settings_window::state::ready_to_test())):imgurProfile?checked(putgd::strings::settings::settings_window::state::connected(),putgd::strings::settings::settings_window::state::test_failed(),putgd::strings::settings::settings_window::state::needs_testing(),putgd::strings::settings::settings_window::state::ready_to_test()):proton?(s["accountRootUid"].toString().isEmpty()?setup(putgd::strings::settings::settings_window::state::signed_out()):s["folderUid"].toString().isEmpty()?setup(putgd::strings::settings::settings_window::state::choose_folder()):checked(putgd::strings::settings::settings_window::state::account_folder_checked(),putgd::strings::settings::settings_window::state::check_failed(),putgd::strings::settings::settings_window::state::needs_checking(),putgd::strings::settings::settings_window::state::configured())):profile["provider"]==CustomUploaderPanel::provider()?(s["requestUrl"].toString().isEmpty()?setup(putgd::strings::settings::settings_window::state::needs_request_url()):(profile["id"]==profileId_->text()&&uploader_&&(!uploader_->typedSecrets().isEmpty()||!uploader_->missingSecrets().isEmpty()))||(credentialAvailability_.contains(profile["id"].toString())&&!credentialAvailability_.value(profile["id"].toString()))?credentials():checked(putgd::strings::settings::settings_window::state::connected(),putgd::strings::settings::settings_window::state::test_failed(),putgd::strings::settings::settings_window::state::needs_testing(),putgd::strings::settings::settings_window::state::ready_to_test())):profile["provider"]==SftpPanel::provider()?(s["server"].toString().isEmpty()?setup(putgd::strings::settings::settings_window::state::needs_server()):checked(putgd::strings::settings::settings_window::state::connected(),putgd::strings::settings::settings_window::state::test_failed(),putgd::strings::settings::settings_window::state::needs_testing(),putgd::strings::settings::settings_window::state::ready_to_test())):(s["bucket"].toString().isEmpty()?setup(putgd::strings::settings::settings_window::state::needs_bucket()):credentialAvailability_.contains(profile["id"].toString())&&!credentialAvailability_.value(profile["id"].toString())?credentials():checked(putgd::strings::settings::settings_window::state::connected(),putgd::strings::settings::settings_window::state::test_failed(),putgd::strings::settings::settings_window::state::needs_testing(),putgd::strings::settings::settings_window::state::ready_to_test()));if(isDefault)state=putgd::strings::settings::settings_window::state::default_state(state);auto* item=row<destinationList_->count()?destinationList_->item(row):new QListWidgetItem(destinationList_);++row;item->setIcon(Ui::icon(proton?"proton":profile["provider"]==CustomUploaderPanel::provider()||profile["provider"]==SftpPanel::provider()||davProfile||gdriveProfile||dropboxProfile||uguuProfile||catboxProfile?"upload":imgurProfile?"image":"bucket"));{const auto chip=OtherUploadsCard::takesOnlySomeTypes(profile)?putgd::strings::settings::settings_window::images_only_chip():QString();item->setData(DestinationChipRole,chip);item->setData(Qt::AccessibleDescriptionRole,chip);}item->setText(profile["label"].toString()+"\n"+state);item->setToolTip(profile["label"].toString()+"\n"+state);if(profile["id"]==profileId_->text()){selectedDefault=isDefault;
   {
    QString path=s["bucket"].toString();
    if(!path.isEmpty()&&!s["objectPrefix"].toString().isEmpty())path+="/"+s["objectPrefix"].toString();
    if(path.isEmpty())path=s["folderName"].toString();
    if(path.isEmpty())path=s["folder"].toString();
    const QString where=providerType_->currentText()+(path.isEmpty()?QString{}:QStringLiteral("  /  ")+path);
    auto* location=findControl<Ui::ElidedLabel*>("destinationLocation");
    location->setText(where);location->setToolTip(where);
    namespace labels=strings::core::command_text;
    auto* access=findControl<QLabel*>("destinationAccess");
    const auto mode=s["linkMode"].toString();
    const bool privateByDefault=(proton||gdriveProfile||dropboxProfile)&&!s["shareByDefault"].toBool(true);
    access->setText(privateByDefault?labels::private_upload():
      !commandtext::givesLinks(profile)?labels::upload_only():
      mode=="presigned"||mode=="signed"||mode=="authorized"?strings::settings::settings_window::expiring_access():
      labels::shared_link());
   }
   if(auto* status=findControl<QLabel*>("destinationProviderState")){status->setText(state);findControl<QPushButton*>("addDestinationCredentials")->setVisible(tone==Tone::Credentials);const bool needsSetup=tone!=Tone::Ready;Ui::role(status,needsSetup?"version":"secondary");}defaultButton_->setText(checkState(profile)=="passed"?putgd::strings::settings::settings_window::make():putgd::strings::settings::settings_window::make_default_action());}}
 destinationList_->setCurrentRow(profileIndex_);const bool has=profileIndex_>=0;if(moveUp_){moveUp_->setEnabled(profileIndex_>0);moveDown_->setEnabled(has&&profileIndex_<int(profiles.size())-1);}defaultButton_->setEnabled(has&&!selectedDefault&&!(providerType_->currentData()=="s3"&&s3_["bucket"]->text().isEmpty()));
 // The sidebar already identifies the default; only offer an action for others.
 defaultButton_->setVisible(has&&!selectedDefault);Ui::setLocked(defaultButton_,false);defaultButton_->setToolTip(selectedDefault?putgd::strings::settings::settings_window::default_destination_tip():putgd::strings::settings::settings_window::use_by_default_tip());
 fitRails();
}
QJsonObject SettingsWindow::profileEditorState()const{
 QJsonObject s3{{"linkMode",b2LinkMode_->currentData().toString()},{"linkValidityDays",QString::number(b2LinkDays_->value())}};for(auto it=s3_.begin();it!=s3_.end();++it)s3[it.key()]=it.value()->text();
 if(providerType_->currentData()==gcs::providerId)s3["storageClass"]=gcsStorageClass_->currentData().toString();
 QJsonArray folders;for(int i=0;i<protonFolder_->count();++i)folders.append(QJsonObject{{"uid",protonFolder_->itemData(i).toString()},{"name",protonFolder_->itemData(i,protonFolderNameRole).toString()},{"label",protonFolder_->itemText(i)}});
 const QJsonObject proton{{"accountRootUid",protonAccountUid_},{"accountEmail",protonAccountEmail_},{"folders",folders},{"folderIndex",protonFolder_->currentIndex()},{"share",protonShare_->isChecked()},{"expiration",protonExpiration_->findChild<QLineEdit*>()->text()},{"timeout",protonTimeout_->findChild<QLineEdit*>()->text()}};
 return {{"proton",proton},{"r2",QJsonObject{{"accountId",r2AccountId_->text()},{"jurisdiction",r2Jurisdiction_->currentData().toString()}}},{"id",profileId_->text()},{"label",profileLabel_->text()},{"credentialMode",credentialMode_->currentData().toString()},{"reference",reference_->text()},{"acl",acl_->currentData().toString()},{"addressing",addressing_->currentData().toString()},{"s3",s3},{"providerJson",providerJson_->toPlainText()}};
}
void SettingsWindow::applyProfileEditor(const QJsonObject& state){
 profileId_->setText(state["id"].toString());profileLabel_->setText(state["label"].toString());credentialMode_->setCurrentIndex(credentialMode_->findData(state["credentialMode"].toString()));reference_->setText(state["reference"].toString());acl_->setCurrentIndex(acl_->findData(state["acl"].toString()));addressing_->setCurrentIndex(addressing_->findData(state["addressing"].toString()));const auto s3=state["s3"].toObject();if(s3.contains("linkMode"))b2LinkMode_->setCurrentIndex(qMax(0,b2LinkMode_->findData(s3["linkMode"].toString())));if(s3.contains("linkValidityDays"))b2LinkDays_->setValue(s3["linkValidityDays"].toString().toInt());if(providerType_->currentData()==gcs::providerId&&s3.contains("storageClass"))gcsStorageClass_->setCurrentIndex(qMax(0,gcsStorageClass_->findData(s3["storageClass"].toString())));for(auto it=s3_.begin();it!=s3_.end();++it)it.value()->setText(s3[it.key()].toString());s3_["region"]->setProperty("previousRegion",s3_["region"]->text());if(state.contains("r2")){const auto r2=state["r2"].toObject();r2AccountId_->setText(r2["accountId"].toString());r2Jurisdiction_->setCurrentIndex(qMax(0,r2Jurisdiction_->findData(r2["jurisdiction"].toString())));}providerJson_->setPlainText(state["providerJson"].toString());
 if(state.contains("proton")){
  const auto proton=state["proton"].toObject();protonAccountUid_=proton["accountRootUid"].toString();protonAccountEmail_=proton["accountEmail"].toString();protonFolder_->clear();
  const auto folders=proton["folders"].toArray();const int selected=proton["folderIndex"].toInt(-1);int selectedIndex=-1;
  for(int i=0;i<folders.size();++i){const auto folder=folders[i].toObject();if(folder["uid"]=="__refresh__")continue;if(i==selected)selectedIndex=protonFolder_->count();protonFolder_->addItem(folder["label"].toString(),folder["uid"].toString());protonFolder_->setItemData(protonFolder_->count()-1,folder["name"].toString(),protonFolderNameRole);}
  protonFolder_->setCurrentIndex(selectedIndex);protonShare_->setChecked(proton["share"].toBool());
  protonExpiration_->findChild<QLineEdit*>()->setText(proton["expiration"].toString());protonTimeout_->findChild<QLineEdit*>()->setText(proton["timeout"].toString());
 }
 updateProtonAccountDisplay();
}
QJsonObject SettingsWindow::saveViewState()const{
 if(saving_||setupAccepting_||resetting_)return {{"stateError","request_awaiting_acceptance"}};
 QJsonObject numbers;for(auto it=numbers_.begin();it!=numbers_.end();++it)numbers[it.key()]=showsForever(it.value())?(it.key()=="failedArtifactDays"?QString("0"):QString{}):it.value()->text();
 auto editors=profileEditors_;const auto count=draft_["profiles"].toArray().size();while(editors.size()<count)editors.append(QJsonValue::Null);if(profileIndex_>=0&&profileIndex_<count)editors[profileIndex_]=retainedProfileEditor();
 QJsonObject state{{"draft",candidate()},{"numbers",numbers},{"profileEditors",editors},{"baseRevision",baseRevision_},{"observedRevision",observed_},{"dirty",dirty_},{"autosaveBlocked",autosaveBlocked_},{"conflict",conflict_},{"initialProfile",initialProfile_},{"profileIndex",profile_->currentIndex()},{"section",currentPage()},{"advanced",findControl<QToolButton*>("advancedSettings")->isChecked()},{"resourceLimits",resourceLimitsToggle_->isChecked()},{"desktopSupportDetails",findChild<QToolButton*>("desktopSupportDetailsToggle")->isChecked()},{"geometry",QJsonArray{x(),y(),width(),height()}},{"setupJobs",setupJobs_},{"provisionalProfile",provisionalProfile_},{"captureRouting",captureRoutingState()}};
 // The configuration the draft was based on, when it is known (#1704).
 if(const auto base=restoredDraft_?restoredBase_:baseDocument_.isEmpty()?acceptedDocument():baseDocument_;!base.isEmpty())state["baseDocument"]=base;
 // Do not even export unclassified provider text to the resident. A content-free
 // rejection keeps the actual draft in this window until the user corrects it.
 if(auto error=validateUiState({{"schemaVersion",1},{"settings",state}}))return {{"stateError",error.code}};
 return state;
}
bool SettingsWindow::restoreViewState(const QJsonObject& state){
 if(validateUiState({{"schemaVersion",1},{"settings",state}}))return false;
 QSignalBlocker stateSignals(this);protonBrowserOpened_=false;pendingProtonUrl_.clear();pendingProtonSetup_.clear();protonBrowserOpening_=false;protonBrowserRetry_->hide();clearCredentialInputs();loading_=true;draft_=state["draft"].toObject();profileEditors_=state["profileEditors"].toArray();provisionalProfile_=state["provisionalProfile"].toObject();baseRevision_=state["baseRevision"].toString();observed_=state["observedRevision"].toString();initialProfile_=state["initialProfile"].toBool();
 populate();loading_=true;profile_->setCurrentIndex(state["profileIndex"].toInt(-1));loadProfile();const auto numbers=state["numbers"].toObject();for(auto it=numbers_.begin();it!=numbers_.end();++it)it.value()->setText(numbers[it.key()].toString());
 findChild<QToolButton*>("desktopSupportDetailsToggle")->setChecked(state["desktopSupportDetails"].toBool());resourceLimitsToggle_->setChecked(state["resourceLimits"].toBool());findControl<QToolButton*>("advancedSettings")->setChecked(state["advanced"].toBool());// #2151: the page by key; a view saved before the split names its page by index, in the old
 // order General, Capture, Shortcuts, Advanced, Errors.
 if(state["section"].isString())showPage(state["section"].toString());else showPage(QStringList{"General","Capture","Shortcuts","Advanced","Errors"}.value(state["section"].toInt(),"General"));const auto box=state["geometry"].toArray();setGeometry(box[0].toInt(),box[1].toInt(),box[2].toInt(),box[3].toInt());
 dirty_=state["dirty"].toBool();restoredDraft_=dirty_;restoredBase_=state.contains("baseDocument")?state["baseDocument"].toObject():baseRevision_==settings_.revision()?settings_.document():QJsonObject{};autosaveBlocked_=state["autosaveBlocked"].toBool();for(auto* button:std::as_const(retryAutosave_))button->setVisible(autosaveBlocked_||state["conflict"].toBool());conflict_=state["conflict"].toBool();baseDocument_=settings_.document();showConflictActions();loading_=false;updateResourceLimits();setupJobs_=state["setupJobs"].toArray();updateSetupButton();if(!setupJobs_.isEmpty()){setupTimer_->start();pollSetup();}
 // A kept destination order isn't restored: the list shows the file's, and the draft's other
 // edits replay on Retry saving (#1716). A checkpoint that held only a move then holds nothing,
 // so it isn't kept as unsaved.
 if(restoredDraft_){showFileOrder();
  if(candidate()==settings_.document()&&saveQueue_.isEmpty()&&notSaved_.isEmpty()){restoredDraft_=false;dirty_=false;autosaveBlocked_=false;conflict_=false;for(auto* button:std::as_const(retryAutosave_))button->hide();}}
 configurationChanged();stateSignals.unblock();emit viewStateChanged();
 // What the closed window held back was refused, not stopped: it is asked about again, so its message
 // is back beside the value that isn't saved (#3105).
 if(restoredDraft_&&!conflict_&&!autosaveBlocked_&&!restoredBase_.isEmpty()&&replayRestoredDraft())drainSaves();
 return true;
}

void SettingsWindow::switchProvider(){
 if(loading_)return;
 const auto selected=providerType_->currentData().toString();
 storeProfile();
 auto profiles=draft_["profiles"].toArray();
 if(profileIndex_<0||profileIndex_>=profiles.size())return;
 auto profile=profiles[profileIndex_].toObject();
 const auto providers=profileEditors_[profileIndex_].toObject()["providers"].toObject();
 const auto retained=providers[selected].toObject();
 profile["provider"]=selected;
 if(retained.isEmpty()){
  const auto defaults=destinationDefaults(selected,profile["id"].toString());profile["settings"]=defaults["settings"];profile["credentials"]=defaults["credentials"];
 }else{
  profile["settings"]=retained["settings"];profile["credentials"]=retained["credentials"];
 }
 // ID and name belong to the destination; raw provider fields belong to its service.
 auto editor=retained["editor"].toObject();
 if(!editor.isEmpty()){editor["id"]=profile["id"];editor["label"]=profile["label"];}
 editor["providers"]=providers;profileEditors_[profileIndex_]=editor;
 profiles[profileIndex_]=profile;draft_["profiles"]=profiles;serviceSwitched_[profile["id"].toString()]=selected;
 // What wasn't saved belonged to the old service's fields: the new service's are checked afresh.
 for(auto it=notSaved_.begin();it!=notSaved_.end();)if(it.key().startsWith(profile["id"].toString()+"|"))it=notSaved_.erase(it);else ++it;
 loadProfile();dirty();queueEdit(providerType_,"/profiles/{profile}");
}
QJsonObject SettingsWindow::retainedProfileEditor()const{
 auto editor=profileEditorState();
 auto providers=profileIndex_>=0&&profileIndex_<profileEditors_.size()?profileEditors_[profileIndex_].toObject()["providers"].toObject():QJsonObject{};
 const auto profile=editedProfile();
 providers[profile["provider"].toString()]=QJsonObject{{"settings",profile["settings"]},{"credentials",profile["credentials"]},{"editor",editor}};
 editor["providers"]=providers;return editor;
}
void SettingsWindow::resetCredentialSecretDisplay(){
 ++secretRevealSerial_;
 if(savedSecretShown_){savedSecretShown_=false;secret_->setText(QString{});}
 if(secret_){secret_->setReadOnly(false);secret_->setEchoMode(QLineEdit::Password);}
 if(showSecret_){showSecret_->setChecked(false);showSecret_->setText(putgd::strings::settings::settings_window::show());showSecret_->setAccessibleName(revealName(secret_,false));}
}
void SettingsWindow::toggleCredentialSecret(bool shown){
 if(!shown){resetCredentialSecretDisplay();return;}
 showSecret_->setText(putgd::strings::settings::settings_window::hide_secret_action());showSecret_->setAccessibleName(revealName(secret_,true));
 if(!secret_->text().isEmpty()){secret_->setEchoMode(QLineEdit::Normal);return;}
 // Amazon S3 and Cloudflare R2 (#1699) keep a secret key the resident can show.
 const auto reveals=[this]{return providerType_->currentData()=="s3"||providerType_->currentData()==r2::providerId;};
 if(!reveals()||selectedDestinationChanged()||saving_||conflict_||initialProfile_){
  resetCredentialSecretDisplay();status({"save_first",putgd::strings::settings::settings_window::save_before_showing(),{}});return;
 }
 const auto serial=++secretRevealSerial_;const auto id=profileId_->text(),revision=settings_.revision();
 secret_->setReadOnly(true);
 settings_.request("setup.revealCredentialSecret",{{"profileId",id},{"expectedRevision",revision}},this,
  [this,serial,id,revision,reveals](Error error,QJsonObject value){
   if(serial!=secretRevealSerial_)return;
   if(profileId_->text()!=id||settings_.revision()!=revision||!reveals()||selectedDestinationChanged()){
    resetCredentialSecretDisplay();return;
   }
   if(error){resetCredentialSecretDisplay();status(error);return;}
   savedSecretShown_=true;secret_->setEchoMode(QLineEdit::Normal);secret_->setText(value["secretKey"].toString());
  });
}
void SettingsWindow::rememberCredentialInputs(){
 resetCredentialSecretDisplay();
 const auto profiles=draft_["profiles"].toArray();
 if(profileIndex_<0||profileIndex_>=profiles.size())return;
 credentialDrafts_.resize(profiles.size());
 const auto prov=profiles[profileIndex_].toObject()["provider"].toString();
 credentialDrafts_[profileIndex_][prov]={access_->text(),secret_->text(),token_->text(),protonPassword_->text(),prov==SftpPanel::provider()?sftpPanel_->typedSecrets():prov==gcs::providerId?gcsPanel_->typedSecrets():prov==gdrive::providerId?gdrivePanel_->typedSecrets():prov==dropbox::providerId?dropboxPanel_->typedSecrets():CatboxPanel::handles(prov)?catboxPanel_->typedSecrets():uploader_->typedSecrets()};
}
void SettingsWindow::restoreCredentialInputs(){
 resetCredentialSecretDisplay();
 const auto profiles=draft_["profiles"].toArray();
 CredentialInputs inputs;
 if(profileIndex_>=0&&profileIndex_<profiles.size()&&profileIndex_<credentialDrafts_.size())
  inputs=credentialDrafts_[profileIndex_].value(profiles[profileIndex_].toObject()["provider"].toString());
 const auto prov=profileIndex_>=0&&profileIndex_<profiles.size()?profiles[profileIndex_].toObject()["provider"].toString():QString();
 access_->setText(inputs.access);secret_->setText(inputs.secret);token_->setText(inputs.token);protonPassword_->setText(inputs.password);
 if(prov==SftpPanel::provider()){catboxPanel_->clearTypedSecrets();uploader_->clearTypedSecrets();gcsPanel_->clearTypedSecrets();gdrivePanel_->clearTypedSecrets();dropboxPanel_->clearTypedSecrets();sftpPanel_->setTypedSecrets(inputs.values);}
 else if(prov==gcs::providerId){catboxPanel_->clearTypedSecrets();uploader_->clearTypedSecrets();sftpPanel_->clearTypedSecrets();gdrivePanel_->clearTypedSecrets();dropboxPanel_->clearTypedSecrets();gcsPanel_->setTypedSecrets(inputs.values);}
 else if(prov==gdrive::providerId){catboxPanel_->clearTypedSecrets();uploader_->clearTypedSecrets();sftpPanel_->clearTypedSecrets();gcsPanel_->clearTypedSecrets();dropboxPanel_->clearTypedSecrets();gdrivePanel_->setTypedSecrets(inputs.values);}
 else if(prov==dropbox::providerId){catboxPanel_->clearTypedSecrets();uploader_->clearTypedSecrets();sftpPanel_->clearTypedSecrets();gcsPanel_->clearTypedSecrets();gdrivePanel_->clearTypedSecrets();dropboxPanel_->setTypedSecrets(inputs.values);}
 else if(CatboxPanel::handles(prov)){uploader_->clearTypedSecrets();sftpPanel_->clearTypedSecrets();gcsPanel_->clearTypedSecrets();gdrivePanel_->clearTypedSecrets();dropboxPanel_->clearTypedSecrets();catboxPanel_->setTypedSecrets(inputs.values);}
 else{catboxPanel_->clearTypedSecrets();sftpPanel_->clearTypedSecrets();gcsPanel_->clearTypedSecrets();gdrivePanel_->clearTypedSecrets();dropboxPanel_->clearTypedSecrets();uploader_->setTypedSecrets(inputs.values);}
}
void SettingsWindow::clearCurrentCredentialInputs(){
 resetCredentialSecretDisplay();
 const auto profiles=draft_["profiles"].toArray();
 if(profileIndex_>=0&&profileIndex_<profiles.size()&&profileIndex_<credentialDrafts_.size())
  credentialDrafts_[profileIndex_].remove(profiles[profileIndex_].toObject()["provider"].toString());
 access_->clear();secret_->clear();token_->clear();protonPassword_->clear();uploader_->clearTypedSecrets();sftpPanel_->clearTypedSecrets();gcsPanel_->clearTypedSecrets();gdrivePanel_->clearTypedSecrets();dropboxPanel_->clearTypedSecrets();catboxPanel_->clearTypedSecrets();
}
void SettingsWindow::importDevelopmentProfile(){
 if(initialProfile_&&s3_["bucket"]->text().isEmpty()){
  draft_["profiles"]=QJsonArray{};profileEditors_={};credentialDrafts_.clear();profileIndex_=-1;for(auto* combo:std::as_const(actionProfiles_))combo->setCurrentIndex(0);
 }else storeProfile();
 draft_=candidate();auto profiles=draft_["profiles"].toArray();const auto development=Settings::developmentTemplate()["profiles"].toArray().first();
 int index=-1;for(int i=0;i<profiles.size();++i)if(profiles[i].toObject()["id"]=="development-s3")index=i;
 if(index<0){index=profiles.size();profiles.append(development);}else profiles[index]=development;
 while(profileEditors_.size()<profiles.size())profileEditors_.append(QJsonValue::Null);
 profileEditors_[index]=QJsonValue::Null;credentialDrafts_.resize(profiles.size());credentialDrafts_[index].clear();
 draft_["profiles"]=profiles;initialProfile_=false;rebuildProfiles(index,"development-s3");dirty();queueWholeDestination("development-s3",defaultButton_);queueRouting(defaultButton_);refreshDestinationList();
}

void SettingsWindow::clearCredentialInputs(){
 resetCredentialSecretDisplay();
 credentialDrafts_.clear();provisionalCredentials_.clear();
 if(protonPassword_)protonPassword_->clear();
 access_->clear();secret_->clear();token_->clear();if(uploader_)uploader_->clearTypedSecrets();if(sftpPanel_)sftpPanel_->clearTypedSecrets();if(gcsPanel_)gcsPanel_->clearTypedSecrets();if(gdrivePanel_)gdrivePanel_->clearTypedSecrets();if(dropboxPanel_)dropboxPanel_->clearTypedSecrets();if(catboxPanel_)catboxPanel_->clearTypedSecrets();
 // #2079: a typed Encrypted links passphrase goes with the other typed secrets.
 if(encryptPanel_)encryptPanel_->clearPassphrase();
}
void SettingsWindow::closeEvent(QCloseEvent* event){clearCredentialInputs();RetainedWindow::closeEvent(event);}
Error SettingsWindow::actionSaveError()const{
 if(!conflict_&&!autosaveBlocked_&&!dirty_)return {};
 // A failed save or a conflict has already said why; otherwise the draft just isn't saved yet.
 const auto message=status_->property("feedbackTone")=="error"&&!status_->text().isEmpty()?status_->text():putgd::strings::settings::settings_window::some_changes_aren_t_saved();
 return {"settings_not_saved",message,{}};
}
bool SettingsWindow::hasCredentialInputs()const{
 if(!access_->text().isEmpty()||(!savedSecretShown_&&!secret_->text().isEmpty())||!token_->text().isEmpty()||!protonPassword_->text().isEmpty()||(uploader_&&!uploader_->typedSecrets().isEmpty())||(sftpPanel_&&sftpPanel_->hasTypedSecrets())||(gcsPanel_&&gcsPanel_->hasTypedSecrets())||(gdrivePanel_&&gdrivePanel_->hasTypedSecrets())||(dropboxPanel_&&dropboxPanel_->hasTypedSecrets())||(catboxPanel_&&catboxPanel_->hasTypedSecrets()))return true;
 for(int index=0;index<credentialDrafts_.size();++index){
  const auto& destination=credentialDrafts_[index];
  for(auto it=destination.cbegin();it!=destination.cend();++it){
   if(index==profileIndex_&&it.key()==providerType_->currentData().toString())continue;
   const auto& inputs=it.value();
   if(!inputs.empty())return true;
  }
 }
 for(const auto& inputs:provisionalCredentials_)
  if(!inputs.empty())return true;
 return false;
}
bool SettingsWindow::hasRetainedDrafts()const{
 if(!provisionalProfile_.isEmpty()||hasCredentialInputs())return true;
 for(const auto& editor:profileEditors_)if(editor.toObject()["providers"].toObject().size()>1)return true;
 return false;
}
bool SettingsWindow::hasUnsavedEdits()const{
 if(dirty_||conflict_||autosaveBlocked_||savePending()||!notSaved_.isEmpty()||typingControl_!=nullptr||
    hasRetainedDrafts()||setupAccepting_>0||!setupJobs_.isEmpty()||
    (encryptPanel_&&encryptPanel_->hasTypedPassphrase()))return true;
 const auto baseline=settings_.document().isEmpty()?baseDocument_:settings_.document();
 return !baseline.isEmpty()&&candidate()!=baseline;
}
void SettingsWindow::configurationChanged(){
 if(baseRevision_!=settings_.revision()||observed_!=settings_.metadata()["observedRevision"].toString())resetCredentialSecretDisplay();
 // #1871: a saved SFTP address may resolve to another host, user or key.
 QTimer::singleShot(0,this,[this]{inspectSftp();});
 refreshMetadata();
 showFileError();
 if(saving_||resetting_)return;
 if(conflict_||((dirty_||hasRetainedDrafts())&&(baseRevision_!=settings_.revision()||observed_!=settings_.metadata()["observedRevision"].toString()))){
  // Keep a conflict message that is already shown, such as a restored destination order.
  // A move not saved yet goes back, as when a save's answer is the conflict (autosaveFailure).
  const bool reordered=!conflict_&&reorderPending_;
  const bool shown=conflict_&&!status_->text().isEmpty();
  // Already in a conflict, with no move waiting: the list shows the order the file has now, which a
  // rollback at the conflict's answer could only take from what the window knew then.
  if(conflict_&&!reorderPending_)showFileOrder();
  conflict_=true;if(reordered)restoreReorderBaseline();
  if(!shown)status({"config_conflict",reordered?strings::settings::notice::followed_by(conflictMessage(),strings::settings::settings_window::order_restored()):conflictMessage(),{}});for(auto* button:std::as_const(retryAutosave_))button->show();showConflictActions();settleSaveWaiters(actionSaveError());emit viewStateChanged();return;}
 if(!dirty_&&(baseRevision_!=settings_.revision()||observed_!=settings_.metadata()["observedRevision"].toString()))refresh();
 auto error=settings_.metadata()["validation"].toObject()["error"].toObject();if(error["code"].toString()=="config_missing")status({error["code"].toString(),error["message"].toString(),error["details"].toObject()});
}
QString SettingsWindow::checkState(const QJsonObject& profile)const{
 const auto record=settings_.destinationStatus()[profile["id"].toString()].toObject();
 const auto state=record["state"].toString();
 if((state!="passed"&&state!="failed")||record["fingerprint"].toString()!=destinationcheck::fingerprint(profile))return QStringLiteral("untested");
 return state;
}
QString SettingsWindow::checkText(const QJsonObject& profile,const QString& passed,const QString& testFailed,const QString& uploadFailed,const QString& untested)const{
 const auto state=checkState(profile);
 if(state=="passed")return passed;
 if(state=="failed")return settings_.destinationStatus()[profile["id"].toString()].toObject()["source"]=="upload"?uploadFailed:testFailed;
 return untested;
}
void SettingsWindow::updateProtonAccountDisplay(){
 const bool connected=!protonAccountUid_.isEmpty();const bool tested=checkState(editedProfile())=="passed";
 PreferenceRows::sectionFor(findControl<QWidget*>("protonFolderSection")->findChild<QFormLayout*>())->setVisible(connected);findControl<QWidget*>("protonFolderPrerequisite")->setVisible(!connected);
 protonAccount_->setText(tested?putgd::strings::settings::settings_window::proton_checked_not_uploaded():connected?(protonAccountEmail_.isEmpty()?putgd::strings::settings::settings_window::proton_account_configured():protonAccountEmail_):putgd::strings::settings::settings_window::proton_not_connected());
 findControl<QPushButton*>("connectProtonAccount")->setText(connected?putgd::strings::settings::settings_window::reconnect_account():putgd::strings::settings::settings_window::connect_proton_drive());sizeProtonAccountButtons();updateProtonLoading();
}
// Proton's account buttons share the widest visible label; both Connect labels count, so reconnecting never resizes them.
void SettingsWindow::sizeProtonAccountButtons(){
 auto* connect=findControl<QPushButton*>("connectProtonAccount");auto* test=findControl<QPushButton*>("testDestination");const bool proton=providerType_->currentData()=="proton-drive";
 for(auto* button:{connect,protonBrowserRetry_,test}){button->setMinimumWidth(0);button->setMaximumWidth(QWIDGETSIZE_MAX);button->ensurePolished();}
 if(!proton)return;
 const auto shown=connect->text();int width=qMax(test->sizeHint().width(),protonBrowserRetry_->isHidden()?0:protonBrowserRetry_->sizeHint().width());for(const auto& text:{putgd::strings::settings::settings_window::connect_proton_drive(),putgd::strings::settings::settings_window::reconnect_account()}){connect->setText(text);width=qMax(width,connect->sizeHint().width());}connect->setText(shown);
 for(auto* button:{connect,protonBrowserRetry_,test})button->setFixedWidth(width);
}
// An explicit Proton action (connect) writes what it found; the passive check when Destinations
// opens only refreshes the folder list and never changes or saves the destination.
bool SettingsWindow::applyProtonAccountResult(const QString& id,const QJsonObject& result,bool write){
 auto profiles=draft_["profiles"].toArray();int index=-1;for(int i=0;i<profiles.size();++i)if(profiles[i].toObject()["id"]==id){index=i;break;}
 if(index<0||profiles[index].toObject()["provider"]!="proton-drive"||result["accountRootUid"].toString().isEmpty())return false;
 storeProfile();profiles=draft_["profiles"].toArray();auto profile=profiles[index].toObject();auto settings=profile["settings"].toObject();
 if(index>=profileEditors_.size()||!profileEditors_[index].toObject().contains("id"))return false;
 auto editor=profileEditors_[index].toObject();const auto previous=editor["proton"].toObject();const auto root=result["accountRootUid"].toString();
 static const QRegularExpression controlCharacter("[\\x00-\\x1f\\x7f]");
 auto email=result["accountEmail"].toString();if(email.size()>320||email.contains(controlCharacter))email.clear();
 if(email.isEmpty()&&previous["accountRootUid"]==root)email=previous["accountEmail"].toString();
 // The passive check never changes the account: one that differs is reported as changed.
 if(!write&&settings["accountRootUid"].toString()!=root)return false;
 if(settings["accountRootUid"]!=root){settings["folderUid"]="";settings.remove("folderName");}
 settings["accountRootUid"]=root;const auto selected=settings["folderUid"].toString();QJsonArray folders;int selectedIndex=0;
 folders.append(QJsonObject{{"uid",""},{"name",""},{"label",putgd::strings::settings::settings_window::choose_folder_placeholder()}});
 for(const auto& value:result["folders"].toArray()){
  const auto folder=value.toObject();const auto uid=folder["uid"].toString(),name=folder["name"].toString();if(uid.isEmpty())continue;
  if(uid==selected){selectedIndex=folders.size();if(write)settings["folderName"]=name;else{const auto saved=settings.value("folderName").toString();folders.append(QJsonObject{{"uid",uid},{"name",saved},{"label",saved.isEmpty()?putgd::strings::settings::settings_window::saved_proton_folder():saved}});continue;}}
  folders.append(QJsonObject{{"uid",uid},{"name",name},{"label",name.isEmpty()?putgd::strings::settings::settings_window::saved_proton_folder():name}});
 }
 if(!selected.isEmpty()&&selectedIndex==0){selectedIndex=folders.size();const auto name=settings.value("folderName").toString();folders.append(QJsonObject{{"uid",selected},{"name",name},{"label",name.isEmpty()?putgd::strings::settings::settings_window::saved_proton_folder():name}});}
 auto proton=previous;proton["accountRootUid"]=root;proton["accountEmail"]=email;proton["folders"]=folders;proton["folderIndex"]=selectedIndex;editor["proton"]=proton;
 auto providers=editor["providers"].toObject();auto retained=providers["proton-drive"].toObject();auto providerEditor=retained["editor"].toObject();providerEditor["proton"]=proton;retained["editor"]=providerEditor;retained["settings"]=settings;providers["proton-drive"]=retained;editor["providers"]=providers;profileEditors_[index]=editor;
 profile["settings"]=settings;profiles[index]=profile;draft_["profiles"]=profiles;
 if(index==profileIndex_){const bool previousLoading=loading_;loading_=true;applyProfileEditor(editor);loading_=previousLoading;}
 // Only the settings go, matched to the destination by ID.
 if(write){QJsonObject saved;for(const auto& value:settings_.document()["profiles"].toArray())if(value.toObject()["id"]==id)saved=value.toObject();
  if(saved.isEmpty()||saved["settings"]!=settings){
   SaveOperation op;op.kind=SaveOperation::Kind::Fields;op.key="destination:"+id;op.id=id;op.adding=!acceptedHas(id);
   for(const auto& queuedOp:std::as_const(saveQueue_))if(queuedOp.key==op.key)op=queuedOp;
   SaveOperation edit;edit.kind=op.kind;edit.profile=profile;edit.values["settings"]=settings;edit.controls["settings"]=protonFolder_;
   op=merged(std::move(op),edit);enqueue(std::move(op));dirty();drainSaves();
  }}
 refreshDestinationList();return true;
}
void SettingsWindow::activateDestinations(bool forceRefresh){refreshUploadedCount();
 if(loading_||selectedDestinationChanged()||saving_||conflict_||initialProfile_||setupAccepting_||!setupJobs_.isEmpty())return;
 if(providerType_->currentData()!="proton-drive"||protonAccountUid_.isEmpty())return;
 if(!settings_.diagnostics()["capabilities"].toObject()["providers"].toObject().contains("proton-drive"))return;
 const auto key=profileId_->text()+"/"+protonAccountUid_;
 if(!forceRefresh&&requestedFolders_.contains(key))return;
 requestedFolders_.insert(key);beginSetup("inspectAccount");
}
// All destination editors expose the same feedback shown in the work area.
// Prefer an active error or progress line over an earlier successful test.
static QString destinationFeedback(const QLabel* status,const QLabel* receipt){
 if(status&&!status->text().isEmpty())return status->text();
 return receipt&&!receipt->isHidden()?receipt->text():QString{};
}
bool SettingsWindow::selectedLoginInKeychain()const{
 for(const auto& value:acceptedDocument()["profiles"].toArray())if(value.toObject()["id"]==profileId_->text())return value.toObject()["credentials"].toObject()["mode"]=="keychain";
 return false;
}
bool SettingsWindow::removalWaitsForKeychain(const QJsonObject& job){
 const auto error=job["error"].toObject();
 if(error["code"]!="credential_access_denied"||!error["details"].toObject()["locked"].toBool())return false;
 refreshCredentialHint();     // the login isn't loaded any more, so Unlock has to show
 setupFeedback(putgd::strings::settings::settings_window::not_removed_keychain_locked());
 return true;
}
QString SettingsWindow::withLoginLeft(const QString& message,bool inKeychain,const QJsonObject& job){
 if(!inKeychain||job["state"]=="completed")return message;
 return putgd::strings::storage::common::two_sentences(message,putgd::strings::settings::settings_window::login_may_be_in_keychain());
}
static QJsonObject profileOf(const QJsonObject& document,const QString& id){
 for(const auto& value:document["profiles"].toArray())if(value.toObject()["id"]==id)return value.toObject();
 return {};
}
bool SettingsWindow::loginToForget(const QString& profileId)const{
 const auto profile=profileOf(acceptedDocument(),profileId);
 // The first three sign out instead; Imgur keeps its login another way.
 if(QStringList{dav::nextcloudId,gdrive::providerId,dropbox::providerId,imgur::providerId}.contains(profile["provider"].toString()))return false;
 return settings_.destinationStatus()[profileId].toObject()["savedLogin"].toBool()&&!loginShared(profileId);
}
bool SettingsWindow::loginShared(const QString& profileId)const{
 const auto login=profileOf(acceptedDocument(),profileId)["credentials"].toObject();if(login["mode"]!="keychain")return false;
 // As it is in this window: a destination removed here doesn't use it any more, even before that is saved.
 for(const auto& value:candidate()["profiles"].toArray())if(value.toObject()["id"]!=profileId&&value.toObject()["credentials"].toObject()==login)return true;
 return false;
}
void SettingsWindow::forgetLoginBeforeRemoving(const QString& profileId){
 loginForgetting_=profileId;updateSetupButton();
 const auto proceed=[guard=QPointer<SettingsWindow>(this),profileId](const QJsonObject& job){
  if(!guard)return;
  guard->loginForgetting_.clear();guard->updateSetupButton();
  const int index=guard->profile_->findData(profileId);if(index<0)return;
  if(guard->profile_->currentIndex()!=index)guard->profile_->setCurrentIndex(index);
  if(guard->profileId_->text()!=profileId||guard->removalWaitsForKeychain(job))return;
  guard->loginRemoving_=profileId;guard->removeShown_();guard->loginRemoving_.clear();
  if(job["state"]!="completed")guard->sayOnceRemoved(profileId,putgd::strings::settings::settings_window::login_may_be_in_keychain());
  else if(job["result"].toObject()["revoked"]==QJsonValue(false))guard->sayOnceRemoved(profileId,putgd::strings::settings::settings_window::couldnt_confirm_proton_signed_out());
 };
 const auto ask=[this,profileId,proceed]{
  // The removal can't be saved now, so the login stays with it.
  if(conflict_||autosaveBlocked_){proceed({});return;}
  // Proton's helper signs out there first, which takes a moment (#3151).
  if(profileOf(acceptedDocument(),profileId)["provider"]=="proton-drive")setupFeedback(putgd::strings::settings::settings_window::signing_out_of_proton());
  settings_.request("setup.forgetCredentials",{{"profileId",profileId},{"expectedRevision",settings_.revision()}},this,[this,proceed](Error e,QJsonObject data){
   if(e){proceed({});return;}
   const auto id=data["setupId"].toString();
   QPointer<QTimer> timer=new QTimer(this);auto polls=std::make_shared<int>(0);auto inFlight=std::make_shared<bool>(false);
   connect(timer,&QTimer::timeout,this,[this,timer,id,polls,inFlight,proceed]{
    if(*inFlight||!timer)return;
    if(++*polls>1200){timer->stop();timer->deleteLater();proceed({});return;}
    *inFlight=true;
    settings_.request("setup.inspect",{{"id",id}},this,[timer,inFlight,proceed](Error e,QJsonObject job){
     *inFlight=false;if(!timer||!timer->isActive()||(!e&&job["state"]=="running"))return;
     timer->stop();timer->deleteLater();proceed(e?QJsonObject{}:job);
    });
   });
   timer->start(100);
  });
 };
 // A save under way changes the revision the request has to name.
 drainSaves();if(saving_)saveWaiters_.append([ask](const Error&){ask();});else ask();
}
void SettingsWindow::sayOnceRemoved(const QString& profileId,const QString& message){
 const auto say=[this,profileId,message](const Error& error){
  if(error||acceptedHas(profileId))return;
  setupFeedback(message);
 };
 if(savePending())saveWaiters_.append(say);else say({});
}
void SettingsWindow::setupFeedback(const QString& message,bool success){
 for(auto* label:{status_,destinationStatus_}){
  plain(label);
  if(settingsReceipt_){
   auto* receipt=label==status_?settingsReceipt_:destinationReceipt_;
   Ui::success(receipt,success?message:QString{});
   if(success){Ui::feedback(label,{});continue;}
  }
  if(success)Ui::success(label,message);else{Ui::feedback(label,message);label->setProperty("setupProgress",true);}
 }
}
QString SettingsWindow::setupBlockedReason()const{
 if(conflict_)return putgd::strings::settings::settings_window::resolve_conflict_first();
 if(autosaveBlocked_)return putgd::strings::settings::settings_window::select_retry_saving_before_saving();
 if(savePending())return putgd::strings::settings::settings_window::wait_for_saving();
 if(initialProfile_||profile_->currentIndex()<0||selectedDestinationChanged())return putgd::strings::settings::settings_window::finish_valid_edits();
 if(setupAccepting_||!setupJobs_.isEmpty())return putgd::strings::settings::destination::setup_pending();
 return {};
}
bool SettingsWindow::admitSetup(){
 const auto reason=setupBlockedReason();if(reason.isEmpty())return true;
 updateSetupButton();status({"save_first",reason,{}});return false;
}
QJsonObject SettingsWindow::typedTestCredentials()const{
 const auto prov=providerType_->currentData().toString();
 if(prov=="s3"||prov==r2::providerId||prov=="backblaze-b2"||dav::isDav(prov)){
  QJsonObject out;
  if(!access_->text().isEmpty())out["accessKey"]=access_->text();
  if(!savedSecretShown_&&!secret_->text().isEmpty())out["secretKey"]=secret_->text();
  if(prov=="s3"&&!token_->text().isEmpty())out["sessionToken"]=token_->text();
  return out;
 }
 QMap<QString,QString> typed;
 if(prov==SftpPanel::provider())typed=sftpPanel_->typedSecrets();
 else if(prov==gcs::providerId)typed=gcsPanel_->typedSecrets();
 else if(prov==CustomUploaderPanel::provider())typed=uploader_->typedSecrets();
 else if(prov==catbox::catboxId&&catboxPanel_->usesUserhash())typed=catboxPanel_->typedSecrets();
 else if(prov==dropbox::providerId)typed=dropboxPanel_->typedSecrets();
 else if(prov==gdrive::providerId)typed=gdrivePanel_->typedSecrets();
 if(typed.isEmpty())return {};
 QJsonObject values;for(auto it=typed.cbegin();it!=typed.cend();++it)values[it.key()]=it.value();
 return {{"values",values}};
}
void SettingsWindow::beginSetup(const QString& kind,const QJsonObject& input){
 if(selectedDestinationChanged()||saving_||conflict_||initialProfile_||profile_->currentIndex()<0){status({"save_first",putgd::strings::settings::settings_window::finish_edits_before_connecting(),{}});return;}
 const auto profileId=profileId_->text(),revision=settings_.revision();QJsonObject params{{"profileId",profileId},{"expectedRevision",revision}};if(kind=="storeCredentials"||(kind=="testDestination"&&!input.isEmpty()))params["credentials"]=input;else if(kind=="createFolder"||kind=="storeSharePassword"||kind=="trustHostKey"||kind=="storeEncryptPassphrase"||(kind=="signOut"&&!input.isEmpty()))params["input"]=input;
 const auto testMessage=providerType_->currentData()=="proton-drive"?putgd::strings::settings::settings_window::checking_proton():providerType_->currentData()==SftpPanel::provider()?putgd::strings::settings::settings_window::connecting_testing_upload():UguuPanel::handles(providerType_->currentData().toString())?putgd::strings::settings::settings_window::checking_uguu():ImgurPanel::handles(providerType_->currentData().toString())?putgd::strings::settings::settings_window::uploading_a_test_image_to():CatboxPanel::handles(providerType_->currentData().toString())?putgd::strings::settings::settings_window::checking_service(catbox::serviceName(providerType_->currentData().toString())):putgd::strings::settings::settings_window::testing_upload_link_cleanup();
 if(kind=="testDestination"){testAccepting_=true;setupFeedback(testMessage);}
 updateSetupButton();
 setupAsked_.insert(profileId,kind);
 ++setupAccepting_;updateSetupButton();emit viewStateChanged();
 const bool sftpClear=kind=="storeCredentials"&&std::exchange(sftpClearPending_,false);
 // #1892: what an SFTP address check was asked about, so a late answer for another key is dropped.
 const auto sftpInspect=kind=="inspectAccount"&&providerType_->currentData()==SftpPanel::provider()?sftpInspectKey():QString();
 // #2118: the connection as it is now, when the request goes out, not when its answer arrives.
 const auto fingerprint=destinationcheck::fingerprint(editedProfile());
 settings_.request("setup."+kind,params,this,[this,kind,profileId,revision,testMessage,sftpClear,sftpInspect,fingerprint](Error e,QJsonObject data){
  if(auto asked=setupAsked_.find(profileId,kind);asked!=setupAsked_.end())setupAsked_.erase(asked);--setupAccepting_;if(kind=="testDestination")testAccepting_=false;
  // #2118: ui.encryptedLinks test answers once the resident took or refused the test.
  // It describes the destination it was asked for, even when another is shown by then.
  const auto answerTest=[this,kind](const Error& error){if(kind!="testDestination")return;if(auto reply=std::exchange(encryptTestReply_,{})){const auto asked=std::exchange(encryptTestFor_,{});
   if(error)reply(error,{});else if(asked==profileId_->text())reply({},encryptState());else reply({},{{"profileId",asked},{"testing",true},{"shown",false}});}};
  if(e){updateSetupButton();status(e);answerTest(e);if(profileId==profileId_->text())imgurPanel_->setBusy(ImgurPanel::Busy::None);if(kind=="connectAccount"&&profileId==profileId_->text()){protonAccount_->setText(putgd::strings::settings::settings_window::connection_failed(e.message));dav_->setSignIn(DavDestinationPanel::SignIn::Idle);davCancelPending_=false;gdrivePanel_->setSignIn(GDrivePanel::SignIn::Idle);gdriveCancelPending_=false;dropboxPanel_->setSignIn(DropboxPanel::SignIn::Idle);dropboxCancelPending_=false;}emit viewStateChanged();return;}
  if(kind=="connectAccount"&&dav::isDav(providerType_->currentData().toString())&&profileId==profileId_->text()){davSignInSetup_=data["setupId"].toString();
   // Cancel was pressed before the sign-in was accepted: it is cancelled now, and no browser opens.
   if(davCancelPending_){davCancelPending_=false;davAdoptedSetup_=davSignInSetup_;cancelDavSignIn();}}
  else if(kind=="connectAccount"&&providerType_->currentData()==gdrive::providerId&&profileId==profileId_->text()){gdriveSignInSetup_=data["setupId"].toString();
   if(gdriveCancelPending_){gdriveCancelPending_=false;gdriveAdoptedSetup_=gdriveSignInSetup_;cancelGDriveSignIn();}}
  else if(kind=="connectAccount"&&providerType_->currentData()==dropbox::providerId&&profileId==profileId_->text()){dropboxSignInSetup_=data["setupId"].toString();
   if(dropboxCancelPending_){dropboxCancelPending_=false;dropboxAdoptedSetup_=dropboxSignInSetup_;cancelDropboxSignIn();}}
  else if(kind=="connectAccount"){davCancelPending_=false;gdriveCancelPending_=false;dropboxCancelPending_=false;}
  // Only an admitted request consumes typed secrets; a refusal preserves them.
  if(profileId==profileId_->text()){
   // A custom uploader's values often come from an imported file: they are kept until the store has succeeded.
   if(kind=="storeCredentials"&&providerType_->currentData()!=CustomUploaderPanel::provider()&&!sftpClear)clearCurrentCredentialInputs();
   else if(kind=="storeSharePassword"){protonPassword_->clear();rememberCredentialInputs();}
   else if(kind=="storeEncryptPassphrase"&&encryptPanel_)encryptPanel_->clearPassphrase();
  }
  for(int i=setupJobs_.size()-1;i>=0;--i){const auto old=setupJobs_[i].toObject();if(old["kind"]==kind&&old["profileId"]==profileId)setupJobs_.removeAt(i);}
  // #1871: a Clear is marked on its own job record; its completion keeps the other typed secret.
  QJsonObject record{{"setupId",data["setupId"]},{"kind",kind},{"profileId",profileId},{"revision",revision},{"fingerprint",fingerprint}};
  if(sftpClear)record["sftpClear"]=QStringLiteral("true");  // the saved view state keeps string fields only
  if(!sftpInspect.isEmpty())record["sftpInspect"]=sftpInspect;
  setupJobs_.append(record);
  // Say what is happening; the confirmed result replaces it. Folder loading is
  // shown beside the folder, so the page status doesn't repeat it.
  static const QHash<QString,QString> progress{{"connectAccount",putgd::strings::settings::settings_window::connecting_account()},{"storeCredentials",putgd::strings::settings::settings_window::storing_credentials()},{"unlockCredentials",putgd::strings::settings::settings_window::unlocking_saved_credentials()},{"createFolder",putgd::strings::settings::settings_window::creating_folder()},{"storeSharePassword",putgd::strings::settings::settings_window::storing_link_password()},{"signOut",putgd::strings::settings::settings_window::signing_out()}};
  updateSetupButton();if(kind=="inspectAccount"){if(sftpInspect.isEmpty())Ui::feedback(plain(destinationStatus_),{});}   // SFTP's runs by itself
  else setupFeedback(kind=="testDestination"?testMessage:progress.value(kind,putgd::strings::settings::settings_window::working()));
  if(kind=="connectAccount"&&profileId==profileId_->text())protonAccount_->setText(putgd::strings::settings::settings_window::connecting_to_proton());
  emit viewStateChanged();setupTimer_->start();pollSetup();answerTest({});
 });
}
// ui.customUploader (#1361): the open Custom uploader form, driven as a user drives it.
// The reply is the form's state: fields and which secret values are typed or stored,
// never a value.
void SettingsWindow::uploaderCommand(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply){
 const auto action=params["action"].toString();
 const auto requested=params["profileId"].toString();
 if(!requested.isEmpty()&&requested!=profileId_->text()){const int index=profile_->findData(requested);if(index<0){reply({"profile_not_found",putgd::strings::settings::destination::unknown_id(),{}},{});return;}profile_->setCurrentIndex(index);}
 if(profileIndex_<0||providerType_->currentData()!=CustomUploaderPanel::provider()){reply({"uploader_not_selected",putgd::strings::settings::settings_window::select_custom_uploader_first(),{}},{});return;}
 const auto answer=[this,reply](Error error){
  auto state=uploader_->state();state["profileId"]=profileId_->text();state["label"]=profileLabel_->text();
  state["storeEnabled"]=findControl<QPushButton*>("storeCredentials")->isEnabled();state["storeBlocked"]=setupBlockedReason();
  state["saved"]=!selectedDestinationChanged()&&!savePending();state["status"]=destinationFeedback(destinationStatus_,destinationReceipt_);
  state["storedHint"]=credentialHint_->text();
  reply(error,state);
 };
 if(action=="inspect"){answer({});return;}
 if(action=="import"){answer(uploader_->importFile(params["path"].toString()));return;}
 if(action=="openImport"){uploader_->openImport();answer({});return;}
 if(action=="closeImport"){if(auto* dialog=uploader_->findChild<QDialog*>("importSxcuDialog"))dialog->reject();answer({});return;}
 if(action=="store"||action=="test"){
  auto* button=findControl<QPushButton*>(action=="store"?"storeCredentials":"testDestination");
  if(!button->isEnabled()||!button->isVisible()){answer({"setup_busy",action=="store"&&!setupBlockedReason().isEmpty()?setupBlockedReason():putgd::strings::settings::settings_window::action_not_available(),{}});return;}
  button->click();answer({});return;
 }
 reply({"invalid_request",putgd::strings::settings::settings_window::unknown_custom_uploader_action(),{}},{});
}
// #1871: reads what ssh resolves the shown SFTP destination to, once per saved address.
QString SettingsWindow::sftpInspectKey()const{const auto settings=editedProfile()["settings"].toObject();return profileId_->text()+"|"+settings["server"].toString()+"|"+settings["user"].toString()+"|"+settings.value("keyFile").toString();}
void SettingsWindow::inspectSftp(){
 if(!sftpPanel_||providerType_->currentData()!=SftpPanel::provider()||profileIndex_<0||initialProfile_||conflict_||saving_||savePending()||selectedDestinationChanged())return;
 const auto settings=editedProfile()["settings"].toObject();
 if(settings["server"].toString().isEmpty()){sftpPanel_->setResolved({});return;}
 const auto key=sftpInspectKey();
 if(key==sftpInspected_||setupAccepting_||!setupJobs_.isEmpty())return;
 sftpInspected_=key;beginSetup("inspectAccount");
}
// ui.sftpDestination (#1871): the SFTP form as a person uses it. Settings values only: a password or
// passphrase goes through setup.storeCredentials, never through this command.
// ui.uguuDestination: the Uguu form as a person uses it: its server address typed in, Allow plain
// HTTP switched and the connection tested. Uguu takes no credentials, so none travels here.
void SettingsWindow::uguuCommand(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply){
 const auto action=params["action"].toString();
 const auto shown=[this](QWidget* widget){return widget&&widget->isVisibleTo(destinationPage_);};
 const auto usable=[&shown](QWidget* widget){return shown(widget)&&widget->isEnabled();};
 const Error unavailable{"control_unavailable",putgd::strings::settings::destination::control_unavailable(),{}};
 if(!destinationPage_||!destinationPage_->isVisible()){reply({"ui_view_closed",putgd::strings::settings::destination::open_first(),{}},{});return;}
 if(QApplication::activeModalWidget()){reply(unavailable,{});return;}
 if(action=="add"){
  if(!usable(addDestination_)){reply(unavailable,{});return;}
  const auto count=profile_->count();addS3Profile(uguu::serviceName(),params["label"].toString(),uguu::providerId);
  if(profile_->count()==count){reply({"profile_limit",putgd::strings::settings::destination::add_failed(),{}},{});return;}
  queueEdit(profileLabel_);
 }else{
  const auto requested=params["profileId"].toString();
  if(!requested.isEmpty()&&requested!=profileId_->text()){const int index=profile_->findData(requested);if(index<0){reply({"profile_not_found",putgd::strings::settings::destination::unknown_id(),{}},{});return;}if(!usable(destinationList_)){reply(unavailable,{});return;}profile_->setCurrentIndex(index);}
 }
 if(profileIndex_<0||!UguuPanel::handles(providerType_->currentData().toString())){reply({"uguu_not_selected",putgd::strings::settings::settings_window::select_uguu_first(),{}},{});return;}
 if(action=="set"){
  const auto field=params["field"].toString(),value=params["value"].toString();
  if(field=="server"){
   auto* edit=uguuPanel_->findChild<QLineEdit*>("uguuServer");if(!usable(edit)){reply(unavailable,{});return;}
   edit->setFocus();edit->setText(value);edit->setModified(true);emit edit->editingFinished();
  }else if(field=="allowInsecureHttp"){
   if(value!="true"&&value!="false"){reply({"invalid_request",putgd::strings::settings::settings_window::allowinsecurehttp_is(),{}},{});return;}
   auto* box=uguuPanel_->findChild<QCheckBox*>("uguuAllowHttp");if(!usable(box)){reply(unavailable,{});return;}
   if(box->isChecked()!=(value=="true"))box->click();
  }else{reply({"invalid_request",putgd::strings::settings::settings_window::field_is_server_allowinsecurehttp(),{}},{});return;}
 }else if(action=="test"){
  auto* button=findControl<QPushButton*>("testDestination");if(!usable(button)){reply(unavailable,{});return;}button->click();
 }else if(action!="inspect"&&action!="add"){reply({"invalid_request",putgd::strings::settings::destination::unknown_action(),{}},{});return;}
 auto state=uguuPanel_->state();
 state["profileId"]=profileId_->text();state["label"]=profileLabel_->text();
 state["credentialsShown"]=shown(credentialForm_?credentialForm_->parentWidget():nullptr);
 state["testShown"]=usable(findControl<QPushButton*>("testDestination"));
 state["saved"]=!selectedDestinationChanged()&&!savePending();state["setupRunning"]=setupAccepting_>0||!setupJobs_.isEmpty();
 state["status"]=destinationFeedback(destinationStatus_,destinationReceipt_);
 reply({},state);
}
void SettingsWindow::sftpCommand(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply){
 const auto action=params["action"].toString();
 const auto shown=[this](QWidget* widget){return widget&&widget->isVisibleTo(destinationPage_);};
 const auto usable=[&shown](QWidget* widget){return shown(widget)&&widget->isEnabled();};
 const Error unavailable{"control_unavailable",putgd::strings::settings::destination::control_unavailable(),{}};
 if(!destinationPage_||!destinationPage_->isVisible()){reply({"ui_view_closed",putgd::strings::settings::destination::open_first(),{}},{});return;}
 if(QApplication::activeModalWidget()){reply(unavailable,{});return;}
 if(action=="add"){
  if(!usable(addDestination_)){reply(unavailable,{});return;}
  const auto count=profile_->count();addS3Profile("SFTP",params["label"].toString(),SftpPanel::provider());
  if(profile_->count()==count){reply({"profile_limit",putgd::strings::settings::destination::add_failed(),{}},{});return;}
  queueEdit(profileLabel_);
 }else{
  const auto requested=params["profileId"].toString();
  if(!requested.isEmpty()&&requested!=profileId_->text()){const int index=profile_->findData(requested);if(index<0){reply({"profile_not_found",putgd::strings::settings::destination::unknown_id(),{}},{});return;}if(!usable(destinationList_)){reply(unavailable,{});return;}profile_->setCurrentIndex(index);}
 }
 if(profileIndex_<0||providerType_->currentData()!=SftpPanel::provider()){reply({"sftp_not_selected",putgd::strings::settings::settings_window::select_sftp_first(),{}},{});return;}
 static const QHash<QString,QString> controls{{"server","sftpServer"},{"user","sftpUser"},{"folder","sftpFolder"},{"publicUrlBase","sftpPublicUrlBase"},{"keyFile","sftpKeyFile"}};
 if(action=="set"){
  // SSH key, Password and Key passphrase sit in the Sign-in card, outside the panel (#1892).
  auto* edit=findControl<QLineEdit*>(controls.value(params["field"].toString()));
  if(!usable(edit)){reply(unavailable,{});return;}
  edit->setFocus();edit->setText(params["value"].toString());edit->setModified(true);emit edit->editingFinished();
 }else if(action=="paste"){
  auto* edit=sftpPanel_->findChild<QLineEdit*>("sftpServer");if(!usable(edit)){reply(unavailable,{});return;}
  edit->setFocus();const auto before=edit->text();if(!sftpPanel_->applyAddress(params["text"].toString(),&before)){edit->setText(params["text"].toString());emit edit->editingFinished();}
 }else if(action=="trust"){
  auto* button=sftpPanel_->findChild<QPushButton*>("sftpTrustKey");if(!usable(button)){reply(unavailable,{});return;}
  // An agent trusts only the key it was shown: the exact fingerprint the offer names.
  if(params["fingerprint"].toString()!=sftpPanel_->offeredFingerprint()){reply({"ssh_host_key_mismatch",putgd::strings::settings::settings_window::fingerprint_mismatch(),{}},{});return;}
  button->click();
 }else if(action=="createFolder"){
  auto* button=sftpPanel_->findChild<QPushButton*>("sftpCreateFolder");if(!usable(button)){reply(unavailable,{});return;}button->click();
 }else if(action=="test"){
  auto* button=findControl<QPushButton*>("testDestination");if(!usable(button)){reply(unavailable,{});return;}button->click();
 }else if(action=="store"){
  // Store what a person typed into Password or Key passphrase; no value travels through here.
  auto* button=findControl<QPushButton*>("storeCredentials");if(!usable(button)||!sftpPanel_->hasTypedSecrets()){reply(unavailable,{});return;}button->click();
 }else if(action=="clear"){
  auto* button=findControl<QPushButton*>(params["field"]=="passphrase"?"sftpPassphraseClear":"sftpPasswordClear");if(!usable(button)){reply(unavailable,{});return;}button->click();
 }
 auto state=sftpPanel_->state();
 state["profileId"]=profileId_->text();state["label"]=profileLabel_->text();state["provider"]=providerType_->currentData().toString();
 state["saved"]=!selectedDestinationChanged()&&!savePending();state["setupRunning"]=setupAccepting_>0||!setupJobs_.isEmpty();
 state["status"]=destinationFeedback(destinationStatus_,destinationReceipt_);
 reply({},state);
}
// ui.gcsDestination (#2339): the Google Cloud Storage form as a person uses it.
// Settings values only; Service Account JSON never travels through this command.
void SettingsWindow::gcsCommand(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply){
 const auto action=params["action"].toString();
 const auto shown=[this](QWidget* widget){return widget&&widget->isVisibleTo(destinationPage_);};
 const auto usable=[&shown](QWidget* widget){return shown(widget)&&widget->isEnabled();};
 const Error unavailable{"control_unavailable",putgd::strings::settings::destination::control_unavailable(),{}};
 if(!destinationPage_||!destinationPage_->isVisible()){reply({"ui_view_closed",putgd::strings::settings::destination::open_first(),{}},{});return;}
 if(QApplication::activeModalWidget()){reply(unavailable,{});return;}
 if(action=="add"){
  if(!usable(addDestination_)){reply(unavailable,{});return;}
  const auto count=profile_->count();addS3Profile("Google Cloud Storage",params["label"].toString(),gcs::providerId);
  if(profile_->count()==count){reply({"profile_limit",putgd::strings::settings::destination::add_failed(),{}},{});return;}
  queueEdit(profileLabel_);
 }else{
  const auto requested=params["profileId"].toString();
  if(!requested.isEmpty()&&requested!=profileId_->text()){const int index=profile_->findData(requested);if(index<0){reply({"profile_not_found",putgd::strings::settings::destination::unknown_id(),{}},{});return;}if(!usable(destinationList_)){reply(unavailable,{});return;}profile_->setCurrentIndex(index);}
 }
 if(profileIndex_<0||providerType_->currentData()!=gcs::providerId){reply({"gcs_not_selected",putgd::strings::settings::settings_window::select_gcs_first(),{}},{});return;}
 if(action=="set"){
  const auto field=params["field"].toString(),value=params["value"].toString();
  auto* advanced=findControl<QToolButton*>("advancedSettings");
  if(field=="advanced"){if(!usable(advanced)){reply(unavailable,{});return;}if(advanced->isChecked()!=(value=="open"))advanced->click();}
  else if(field=="linkMode"||field=="storageClass"){
   auto* box=field=="storageClass"?gcsStorageClass_:b2LinkMode_;const int index=box->findData(value);
   if(index<0){reply({"invalid_request",field=="storageClass"?putgd::strings::settings::settings_window::storage_class_values():putgd::strings::settings::settings_window::who_can_open_files_is(),{}},{});return;}
   if(!usable(box)){reply(unavailable,{});return;}box->setCurrentIndex(index);emit box->activated(index);
  }else if(field=="linkValidityDays"){
   bool number=false;const int days=value.toInt(&number);
   if(!number||days<b2LinkDays_->minimum()||days>b2LinkDays_->maximum()){reply({"invalid_request",putgd::strings::settings::settings_window::link_duration_range(),{}},{});return;}
   if(!usable(b2LinkDays_)){reply(unavailable,{});return;}b2LinkDays_->setValue(days);emit b2LinkDays_->editingFinished();
  }else{
   auto* edit=s3_.value(field);
   if(!usable(edit)){reply(unavailable,{});return;}
   edit->setFocus();edit->setText(value);edit->setModified(true);emit edit->editingFinished();
  }
 }else if(action=="test"){
  auto* button=findControl<QPushButton*>("testDestination");if(!usable(button)){reply(unavailable,{});return;}button->click();
 }else if(action=="store"){
  auto* button=findControl<QPushButton*>("storeCredentials");if(!usable(button)||!gcsPanel_->hasTypedSecrets()){reply(unavailable,{});return;}button->click();
 }
 auto state=gcsPanel_->state();
 const auto settings=editedProfile()["settings"].toObject();
 state["profileId"]=profileId_->text();state["label"]=profileLabel_->text();state["provider"]=providerType_->currentData().toString();
 for(const auto& key:QStringList{"bucket","objectPrefix","linkMode","linkValidityDays","publicUrlBase","storageClass"})state[key]=settings[key];
 for(const auto& key:QStringList{"connectTimeoutMs","requestTimeoutMs"})state[key]=s3_[key]->text();
 state["advancedOpen"]=findControl<QToolButton*>("advancedSettings")->isChecked();
 state["exampleLink"]=linkExample_?linkExample_->text():QString();
 state["saved"]=!selectedDestinationChanged()&&!savePending();state["setupRunning"]=setupAccepting_>0||!setupJobs_.isEmpty();
 state["status"]=destinationFeedback(destinationStatus_,destinationReceipt_);
 reply({},state);
}
// ui.catboxDestination: the Catbox and Litterbox form as a person uses it. Settings values and
// buttons only: a userhash is typed in the window and never travels through this command.
void SettingsWindow::catboxCommand(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply){
 const auto action=params["action"].toString();
 const auto shown=[this](QWidget* widget){return widget&&widget->isVisibleTo(destinationPage_);};
 const auto usable=[&shown](QWidget* widget){return shown(widget)&&widget->isEnabled();};
 const Error unavailable{"control_unavailable",putgd::strings::settings::destination::control_unavailable(),{}};
 if(!destinationPage_||!destinationPage_->isVisible()){reply({"ui_view_closed",putgd::strings::settings::destination::open_first(),{}},{});return;}
 if(QApplication::activeModalWidget()){reply(unavailable,{});return;}
 if(action=="add"){
  const auto type=params["provider"].toString(catbox::catboxId);
  if(!CatboxPanel::handles(type)){reply({"invalid_request",putgd::strings::settings::settings_window::provider_is_catbox_litterbox(),{}},{});return;}
  if(!usable(addDestination_)){reply(unavailable,{});return;}
  const auto count=profile_->count();addS3Profile(catbox::serviceName(type),params["label"].toString(),type);
  if(profile_->count()==count){reply({"profile_limit",putgd::strings::settings::destination::add_failed(),{}},{});return;}
  queueEdit(profileLabel_);
 }else{
  const auto requested=params["profileId"].toString();
  if(!requested.isEmpty()&&requested!=profileId_->text()){const int index=profile_->findData(requested);if(index<0){reply({"profile_not_found",putgd::strings::settings::destination::unknown_id(),{}},{});return;}if(!usable(destinationList_)){reply(unavailable,{});return;}profile_->setCurrentIndex(index);}
 }
 if(profileIndex_<0||!CatboxPanel::handles(providerType_->currentData().toString())){reply({"catbox_not_selected",putgd::strings::settings::settings_window::select_catbox_first(),{}},{});return;}
 const bool litter=providerType_->currentData()==catbox::litterboxId;
 if(action=="set"){
  const auto field=params["field"].toString(),value=params["value"].toString();
  if(field=="uploads"&&!litter){
   if(value!="anonymous"&&value!="userhash"){reply({"invalid_request",putgd::strings::settings::settings_window::uploads_anonymous_or_userhash(),{}},{});return;}
   auto* radio=findControl<QRadioButton*>(value=="userhash"?"catboxUseUserhash":"catboxAnonymous");if(!usable(radio)){reply(unavailable,{});return;}radio->click();
  }else if(field=="expiry"&&litter){
   if(!catbox::expiries().contains(value)){reply({"invalid_request",putgd::strings::settings::settings_window::expiry_is_1h_12h_24h(),{}},{});return;}
   auto* box=findControl<QComboBox*>("litterboxExpiry");const int index=box?box->findData(value):-1;if(index<0||!usable(box)){reply(unavailable,{});return;}box->setCurrentIndex(index);emit box->activated(index);
  }else{reply({"invalid_request",litter?putgd::strings::settings::settings_window::litterbox_expiry_only():putgd::strings::settings::settings_window::catbox_uploads_only(),{}},{});return;}
 }else if(action=="test"){
  auto* button=findControl<QPushButton*>("testDestination");if(!usable(button)){reply(unavailable,{});return;}button->click();
 }else if(action=="store"){
  auto* button=findControl<QPushButton*>("storeCredentials");if(!usable(button)||!catboxPanel_->hasTypedSecrets()){reply(unavailable,{});return;}button->click();
 }else if(action=="clearUserhash"){
  auto* button=findControl<QPushButton*>("catboxClearUserhash");if(!usable(button)){reply(unavailable,{});return;}button->click();
 }else if(action=="unlock"){
  auto* button=findControl<QPushButton*>("unlockCredentials");if(!usable(button)){reply(unavailable,{});return;}button->click();
 }else if(action!="inspect"&&action!="add"){reply({"invalid_request",putgd::strings::settings::destination::unknown_action(),{}},{});return;}
 auto state=catboxPanel_->state();
 state["profileId"]=profileId_->text();state["label"]=profileLabel_->text();
 state["credentialsShown"]=shown(credentialForm_?credentialForm_->parentWidget():nullptr);
 state["saved"]=!selectedDestinationChanged()&&!savePending();state["setupRunning"]=setupAccepting_>0||!setupJobs_.isEmpty();
 state["status"]=destinationFeedback(destinationStatus_,destinationReceipt_);
 reply({},state);
}
// ui.protonDestination (#2149): the Proton page as shown. Reading it changes nothing on screen.
void SettingsWindow::protonCommand(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply){
 if(params["action"]!="inspect"){reply({"invalid_request",putgd::strings::settings::settings_window::unknown_proton_action(),{}},{});return;}
 if(!destinationPage_||!destinationPage_->isVisible()){reply({"ui_view_closed",putgd::strings::settings::destination::open_first(),{}},{});return;}
 const bool proton=providerType_->currentData()=="proton-drive";
 QJsonObject loading=protonLoading_->state();loading["kind"]=protonLoadingKind_.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(protonLoadingKind_);
 reply({},{{"profileId",profileId_->text()},{"label",profileLabel_->text()},{"provider",providerType_->currentData().toString()},{"shown",proton&&protonPanel_->isVisible()},
  {"connected",proton&&!protonAccountUid_.isEmpty()},{"account",proton?protonAccount_->text():QString()},{"folder",proton?protonFolder_->currentText():QString()},
  {"loading",loading},{"setupRunning",setupAccepting_>0||!setupJobs_.isEmpty()},{"status",destinationFeedback(destinationStatus_,destinationReceipt_)}});
}
void SettingsWindow::r2Command(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply){
 const auto action=params["action"].toString();
 const auto shown=[this](QWidget* widget){return widget&&widget->isVisibleTo(destinationPage_);};
 // A person can only act on a control they can see and use; neither can an agent.
 const auto usable=[this,&shown](QWidget* widget){return shown(widget)&&widget->isEnabled();};
 const Error unavailable{"control_unavailable",putgd::strings::settings::destination::control_unavailable(),{}};
 // Destinations as a person sees it: open, and not behind a dialog that blocks its controls.
 if(!destinationPage_||!destinationPage_->isVisible()){reply({"ui_view_closed",putgd::strings::settings::destination::open_first(),{}},{});return;}
 if(QApplication::activeModalWidget()){reply(unavailable,{});return;}
 if(action=="add"){
  // Add destination → Cloudflare R2, named as the dialog would be.
  // The Add button as a person finds it: shown and usable, or the agent can't use it either.
  if(!usable(addDestination_)){reply(unavailable,{});return;}
  const auto count=profile_->count();addS3Profile("Cloudflare R2",params["label"].toString(),r2::providerId);
  if(profile_->count()==count){reply({"profile_limit",putgd::strings::settings::destination::add_failed(),{}},{});return;}
  providerType_->setCurrentIndex(providerType_->findData(r2::providerId));queueEdit(profileLabel_);
 }else{
  // Another destination is picked in the destination list, as a person picks it: only while the list
  // is shown and usable (#1699).
  const auto requested=params["profileId"].toString();
  if(!requested.isEmpty()&&requested!=profileId_->text()){const int index=profile_->findData(requested);if(index<0){reply({"profile_not_found",putgd::strings::settings::destination::unknown_id(),{}},{});return;}if(!usable(destinationList_)){reply(unavailable,{});return;}profile_->setCurrentIndex(index);}
 }
 const auto provider=providerType_->currentData().toString();
 // Move to Cloudflare R2 that isn't offered for the selected destination, whatever its service, is an
 // unavailable control.
 if(action=="move"){auto* move=findControl<QPushButton*>("moveToCloudflareR2");if(profileIndex_<0||provider!="s3"||!usable(move)){reply(unavailable,{});return;}if(const auto error=moveToCloudflareR2()){reply(error,{});return;}}
 // After a Move the destination is Cloudflare R2: what is selected now decides the rest.
 if(const auto now=providerType_->currentData().toString();profileIndex_<0||(now!=r2::providerId&&!(now=="s3"&&action=="inspect"))){reply({"r2_not_selected",putgd::strings::settings::settings_window::select_r2_first(),{}},{});return;}
 // What a person does: type a value and leave the field, pick an item, step a number or open a section.
 if(action=="set"){
  const auto field=params["field"].toString(),value=params["value"].toString();
  auto* advanced=findControl<QToolButton*>("advancedSettings");
  if(field=="advanced"){if(!usable(advanced)){reply(unavailable,{});return;}if(advanced->isChecked()!=(value=="open"))advanced->click();}
  else if(field=="jurisdiction"||field=="linkMode"){
   auto* box=field=="jurisdiction"?r2Jurisdiction_:b2LinkMode_;const int index=box->findData(value);
   if(index<0){reply({"invalid_request",field=="jurisdiction"?putgd::strings::settings::settings_window::jurisdiction_values():putgd::strings::settings::settings_window::sharing_choices(),{}},{});return;}
   if(!usable(box)){reply(unavailable,{});return;}box->setCurrentIndex(index);emit box->activated(index);
  }else if(field=="linkValidityDays"){
   bool number=false;const int days=value.toInt(&number);
   if(!number||days<b2LinkDays_->minimum()||days>b2LinkDays_->maximum()){reply({"invalid_request",putgd::strings::settings::settings_window::link_duration_range(),{}},{});return;}
   if(!usable(b2LinkDays_)){reply(unavailable,{});return;}b2LinkDays_->setValue(days);emit b2LinkDays_->editingFinished();
  }else{
   auto* edit=field=="accountId"?r2AccountId_:s3_.value(field);
   if(!usable(edit)){reply(unavailable,{});return;}
   edit->setFocus();edit->setText(value);edit->setModified(true);emit edit->editingFinished();
  }
 }
 // A paste into Account ID, as Ctrl+V does: marked as a paste, so the S3 API address is read and the
 // three fields are queued as one group.
 if(action=="paste"){if(!usable(r2AccountId_)){reply(unavailable,{});return;}const QScopedValueRollback paste(pasting_,QPointer<QWidget>(r2AccountId_));r2AccountId_->setText(params["text"].toString());}
 const auto message=[this,&shown](QWidget* control){auto* label=errors_.value(control);return shown(label)?label->text():QString();};
 auto* warning=findControl<QLabel*>("r2LinkDomainWarning");auto* hint=findControl<QLabel*>("s3BucketHint");
 const bool r2=providerType_->currentData()==r2::providerId;
 const auto settings=editedProfile()["settings"].toObject();
 QJsonObject state{{"profileId",profileId_->text()},{"label",profileLabel_->text()},{"provider",providerType_->currentData().toString()},
  {"saved",!selectedDestinationChanged()&&!savePending()},{"moveAvailable",usable(findControl<QPushButton*>("moveToCloudflareR2"))}};
 if(r2){
  for(const auto& key:QStringList{"accountId","jurisdiction","bucket","objectPrefix","linkMode","linkValidityDays","publicUrlBase"})state[key]=settings[key];
  // Advanced connection settings as shown, in seconds and KB/s.
  for(const auto& key:QStringList{"connectTimeoutMs","requestTimeoutMs","lowSpeedBytesPerSecond","lowSpeedTimeSeconds"})state[key]=s3_[key]->text();
  state["advancedOpen"]=findControl<QToolButton*>("advancedSettings")->isChecked();
  // The endpoint requests go to, as Advanced connection settings shows it, and each field's message.
  state["endpoint"]=r2::endpoint(r2AccountId_->text(),r2Jurisdiction_->currentData().toString());
  state["bucketHint"]=hint?hint->text():QString();state["linkDomainWarning"]=shown(warning)?QJsonValue(warning->text()):QJsonValue();
  state["unitStatus"]=shown(r2UnitStatus_)?QJsonValue(r2UnitStatus_->text()):QJsonValue();
  state["errors"]=QJsonObject{{"accountId",message(r2AccountId_)},{"jurisdiction",message(r2Jurisdiction_)},{"bucket",message(s3_["bucket"])},{"publicUrlBase",message(s3_["publicUrlBase"])}};
 }
 reply({},state);
}
void SettingsWindow::allowControl(QWidget* control,bool allowed){control->setProperty("providerEnabled",allowed);control->setEnabled(allowed&&!setupBusy_);}
void SettingsWindow::updateSetupButton(){
 const auto id=profileId_->text();
 updateProtonLoading();
 const bool busy=setupAccepting_||!setupJobs_.isEmpty()||!loginForgetting_.isEmpty();
 // While setup runs only its actionable controls are disabled: names, account
 // identity, loading text and help stay readable.
 setupBusy_=busy;
 for(auto* container:{findControl<QWidget*>("destinationEditor"),findControl<QWidget*>("credentialsEditor"),linksPanel_,connectionPanel_,static_cast<QWidget*>(protonPanel_),static_cast<QWidget*>(uploader_),static_cast<QWidget*>(dav_),static_cast<QWidget*>(gdrivePanel_),static_cast<QWidget*>(dropboxPanel_),findControl<QWidget*>("protonAdvancedSettings")})
  for(auto* control:container->findChildren<QWidget*>()){
   const bool editor=qobject_cast<QAbstractButton*>(control)||qobject_cast<QComboBox*>(control)||qobject_cast<QAbstractSpinBox*>(control)||qobject_cast<QPlainTextEdit*>(control)||(qobject_cast<QLineEdit*>(control)&&!qobject_cast<QComboBox*>(control->parentWidget())&&!qobject_cast<QAbstractSpinBox*>(control->parentWidget()));
   if(editor&&!control->property("settingHelpFor").isValid()){const auto allowed=control->property("providerEnabled");const bool applies=!allowed.isValid()||allowed.toBool();control->setEnabled(!busy&&applies);
    // A value held while setup runs stays readable; its actions are unavailable.
    Ui::setLocked(control,busy&&applies&&!qobject_cast<QPushButton*>(control)&&!qobject_cast<QToolButton*>(control));}
  }
 protonBrowserRetry_->setEnabled(!pendingProtonUrl_.isEmpty()&&!protonBrowserOpening_);
 // A Nextcloud, Google Drive or Dropbox sign-in keeps its Cancel and browser buttons while it waits.
 if(dav_)dav_->setBusy(busy);
 if(gdrivePanel_)gdrivePanel_->setBusy(busy);
 if(dropboxPanel_)dropboxPanel_->setBusy(busy);
 allowControl(findControl<QPushButton*>("inspectProtonAccount"),!protonAccountUid_.isEmpty());
 if(!busy&&typingPause_&&(!saveQueue_.isEmpty()||!saveWaiters_.isEmpty())&&!conflict_&&!resetting_)drainSaves();
 profile_->setEnabled(!busy);findControl<QPushButton*>("addS3Destination")->setEnabled(!busy);findControl<QPushButton*>("removeDestination")->setEnabled(!busy);findControl<QPushButton*>("importDevelopmentS3")->setEnabled(!busy);
 updateStoreButtons();
 const bool pending=std::any_of(setupJobs_.cbegin(),setupJobs_.cend(),[](const QJsonValue& value){return value.toObject()["kind"]=="testDestination";});
 findControl<QPushButton*>("testDestination")->setEnabled(!testAccepting_&&!pending);
 if(encryptPanel_){const bool testingHere=std::any_of(setupJobs_.cbegin(),setupJobs_.cend(),[&id](const QJsonValue& value){const auto job=value.toObject();return job["kind"]=="testDestination"&&job["profileId"]==id;});
  encryptPanel_->setTesting(testAccepting_||testingHere,!testAccepting_&&!pending&&!busy);}
}
// #2149: what the Proton helper is doing for the shown destination, from the steps asked and the
// jobs running for it. The strip starts with the request and stops when its answer arrives,
// fails or is lost; another destination shown stops it at once.
void SettingsWindow::updateProtonLoading(){
 const auto id=profileId_->text();QSet<QString> kinds;
 for(auto it=setupAsked_.constFind(id);it!=setupAsked_.cend()&&it.key()==id;++it)kinds.insert(it.value());
 for(const auto& value:std::as_const(setupJobs_)){const auto job=value.toObject();if(job["profileId"]==id)kinds.insert(job["kind"].toString());}
 QString kind;if(providerType_->currentData()=="proton-drive")for(const auto* step:{"connectAccount","createFolder","testDestination","inspectAccount"})if(kinds.contains(step)){kind=step;break;}
 // Another destination shown: the strip it had goes at once, without closing over this one.
 const bool otherDestination=id!=protonLoadingFor_;protonLoadingKind_=kind;protonLoadingFor_=id;
 if(kind.isEmpty()){protonLoading_->stop(otherDestination);return;}
 if(otherDestination)protonLoading_->stop(true);
 const auto text=kind=="connectAccount"?(pendingProtonUrl_.isEmpty()?putgd::strings::settings::settings_window::connecting_to_proton():putgd::strings::settings::settings_window::waiting_proton_sign_in()):kind=="createFolder"?putgd::strings::settings::settings_window::creating_proton_folder():kind=="testDestination"?putgd::strings::settings::settings_window::checking_your_proton():putgd::strings::settings::settings_window::loading_proton();
 protonLoading_->start(text);
}
void SettingsWindow::updateStoreButtons(){
 const auto reason=setupBlockedReason();
 for(auto* button:{findControl<QPushButton*>("storeCredentials"),findControl<QPushButton*>("storeProtonPassword")})button->setEnabled(reason.isEmpty());
 for(auto* label:{credentialStoreReason_,passwordStoreReason_}){label->setText(reason);label->setVisible(!reason.isEmpty());}
}
void SettingsWindow::retryProtonBrowser(){
 if(pendingProtonUrl_.isEmpty()||protonBrowserOpening_)return;
 const auto id=pendingProtonSetup_;protonBrowserOpening_=true;protonBrowserRetry_->setEnabled(false);protonAccount_->setText(putgd::strings::settings::settings_window::finish_proton_sign_in());
 Ui::openLink(pendingProtonUrl_,[guard=QPointer<SettingsWindow>(this),id](const QJsonObject& result){if(guard)guard->protonBrowserFinished(id,result);});
}
void SettingsWindow::protonBrowserFinished(const QString& id,const QJsonObject& result){
 if(pendingProtonSetup_.isEmpty()||pendingProtonSetup_!=id)return;
 protonBrowserOpening_=false;const bool failed=!result["opened"].toBool();protonBrowserRetry_->setEnabled(true);protonBrowserRetry_->setVisible(failed);sizeProtonAccountButtons();if(failed)protonAccount_->setText(putgd::strings::settings::settings_window::browser_failed_proton());
}
void SettingsWindow::pollSetup(){
 if(setupPollActive_||setupJobs_.isEmpty()){if(setupJobs_.isEmpty())setupTimer_->stop();return;}
 setupPollActive_=true;const auto id=setupJobs_.first().toObject()["setupId"].toString();
 settings_.request("setup.inspect",{{"id",id}},this,[this,id](Error e,QJsonObject data){
  setupPollActive_=false;
  int index=0;while(index<setupJobs_.size()&&setupJobs_[index].toObject()["setupId"]!=id)++index;
  if(index==setupJobs_.size())return;
  const auto job=setupJobs_[index].toObject();const auto event=data["event"].toObject();
  if(!e&&data["state"]=="running"){
   const QUrl signInUrl(event["event"]=="signIn"?event["url"].toString():QString());
   davSignInEvent(id,signInUrl);
   gdriveSignInEvent(id,signInUrl);
   dropboxSignInEvent(id,signInUrl);
  }
  // #1871: what a running test needs from the user now, such as a security key touch.
  if(!e&&event["event"]=="notice"&&data["state"]=="running")setupFeedback(event["message"].toString());
  if(!e&&event["event"]=="auth"&&!protonBrowserOpened_){const QUrl url(event["url"].toString());if(url.scheme()=="https"&&url.host()=="account.proton.me"){protonBrowserOpened_=true;pendingProtonUrl_=url;pendingProtonSetup_=id;retryProtonBrowser();updateSetupButton();}}
  if(e.code=="setup_not_found"||(!e&&data["state"]!="running")){
   // The resident recorded what the test found (#1692); its snapshot brings the row's state.
   if(job["kind"]=="testDestination")settings_.refreshSnapshot();
   if(pendingProtonSetup_==id){pendingProtonUrl_.clear();pendingProtonSetup_.clear();protonBrowserOpening_=false;protonBrowserRetry_->hide();sizeProtonAccountButtons();}
   const bool sftpClearDone=job["sftpClear"].toString()=="true";
   setupJobs_.removeAt(index);updateSetupButton();if(setupJobs_.isEmpty())setupTimer_->stop();
   if(e)e.message=putgd::strings::settings::settings_window::setup_result_gone();
   else{const auto error=data["error"].toObject();e={error["code"].toString(),error["message"].toString(),error["details"].toObject()};}
   // A test is for the shown destination while its connection is the one tested, the rule
   // its row follows: a rename or a reorder during the test keeps it current (#1692).
   const bool currentTest=job["profileId"]==profileId_->text()&&job["fingerprint"]==destinationcheck::fingerprint(editedProfile());
   // #1872: Nextcloud and WebDAV sign-in, sign-out, account and folder steps; a test's warnings.
   if(davSetupFinished(job,data,e,currentTest)){emit viewStateChanged();return;}
   // #2346: Google Drive sign-in, sign-out, folder list/create and account-change guard.
   if(gdriveSetupFinished(job,data,e,currentTest)){emit viewStateChanged();return;}
   // #2359: Dropbox sign-in, sign-out, folder list/create and account-change guard.
   if(dropboxSetupFinished(job,data,e,currentTest)){emit viewStateChanged();return;}
    // Imgur: Check browser, Sign in and Sign out; its test ends with the shared ones below.
    if(imgurSetupFinished(job,data,e,currentTest)){emit viewStateChanged();return;}
   // #1871: what ssh resolves goes on its own line; a test that met a host key or a missing folder offers its fix.
   const bool sftpShown=data["profileId"]==profileId_->text()&&providerType_->currentData()==SftpPanel::provider();
   // #1892: an answer for an address or key the form no longer holds is dropped and asked again.
   // It is also dropped when another destination is shown now, which is checked afresh (that
   // check waited for this one); its error never reaches the other destination's status.
   if(job["kind"]=="inspectAccount"&&!job["sftpInspect"].toString().isEmpty()&&(job["profileId"]!=profileId_->text()||providerType_->currentData()!=SftpPanel::provider()||sftpInspectKey()!=job["sftpInspect"].toString())){sftpInspected_.clear();QTimer::singleShot(0,this,[this]{inspectSftp();});emit viewStateChanged();return;}
   if(e&&sftpShown&&data["kind"]=="inspectAccount"){if(e.details.value("field").toString()=="keyFile"){sftpPanel_->setResolved({});sftpPanel_->setKeyProblem(e.message);}else sftpPanel_->setResolved(e.message,true);emit viewStateChanged();return;}
   if(e&&sftpShown&&data["kind"]=="testDestination"&&currentTest){sftpPanel_->showTestError(e.code,e.message,e.details);
    // #1892: the host key box shows the fingerprint; the status line only says where to look.
    if(!sftpPanel_->offeredFingerprint().isEmpty())e.message=e.code=="ssh_trusted_key_changed"?putgd::strings::settings::settings_window::the_servers_host_key_changed():putgd::strings::settings::settings_window::put_gd_doesnt_know_servers();}
   // #2118: how the last Test of each destination ended, for ui.encryptedLinks inspect.
   if(job["kind"]=="testDestination"){QJsonObject outcome{{"state",e?"failed":"passed"},{"fingerprint",job["fingerprint"]}};if(e){outcome["code"]=e.code;outcome["message"]=e.message;}else if(data["result"].toObject().contains("encrypt"))outcome["encrypt"]=data["result"].toObject()["encrypt"].toObject()["state"];testOutcomes_.insert(job["profileId"].toString(),outcome);}
   if(e){if(job["kind"]=="testDestination"&&!currentTest)e.message=putgd::strings::settings::settings_window::original_test_failed(e.message);
    // A custom uploader's test shows the start of a reply it could not read, so the Response fields can be fixed.
    if(const auto excerpt=data["result"].toObject()["replyExcerpt"].toString();!excerpt.isEmpty())e.message=strings::settings::notice::followed_by(e.message,putgd::strings::settings::settings_window::reply_began(excerpt));
    status(e);if(data["kind"]=="connectAccount"&&data["profileId"]==profileId_->text())protonAccount_->setText(putgd::strings::settings::settings_window::connection_failed(e.message));}else {
    if(data["kind"]=="storeCredentials"&&data["profileId"]==profileId_->text()&&providerType_->currentData()==CustomUploaderPanel::provider()){clearCurrentCredentialInputs();uploader_->setNotice({});}
    if(data["kind"]=="storeCredentials"&&data["profileId"]==profileId_->text()&&providerType_->currentData()==SftpPanel::provider()&&!sftpClearDone)clearCurrentCredentialInputs();
    if(data["kind"]=="storeCredentials"&&data["profileId"]==profileId_->text()&&providerType_->currentData()==gcs::providerId)clearCurrentCredentialInputs();
    if(data["kind"]=="storeCredentials"&&data["profileId"]==profileId_->text()&&providerType_->currentData()==gdrive::providerId)clearCurrentCredentialInputs();
    if(data["kind"]=="storeCredentials"&&data["profileId"]==profileId_->text()&&providerType_->currentData()==dropbox::providerId)clearCurrentCredentialInputs();
    if(data["kind"]=="storeCredentials"||data["kind"]=="unlockCredentials"||data["kind"]=="storeEncryptPassphrase"||data["kind"]=="unlockEncryptPassphrase")refreshCredentialHint();
    const auto result=data["result"].toObject();const auto kind=data["kind"].toString();
    // #1871: SFTP's own setup steps, for the destination they were asked about.
    const bool sftpJob=[&]{for(const auto& v:settings_.document()["profiles"].toArray())if(v.toObject()["id"]==data["profileId"])return v.toObject()["provider"]==SftpPanel::provider();return false;}();
    if(sftpJob){
     const bool shown=data["profileId"]==profileId_->text()&&providerType_->currentData()==SftpPanel::provider();
     if(kind=="inspectAccount"){if(shown)sftpPanel_->setResolved(result["line"].toString());emit viewStateChanged();return;}
     // The resident recorded the key in the destination; the reloaded form shows it.
     if(kind=="trustHostKey"){if(shown)sftpPanel_->clearOffers();setupFeedback(putgd::strings::settings::settings_window::host_key_trusted(result["fingerprint"].toString()),true);emit viewStateChanged();return;}
     if(kind=="createFolder"){if(shown)sftpPanel_->clearOffers();setupFeedback(putgd::strings::settings::settings_window::sftp_folder_created(result["path"].toString()),true);emit viewStateChanged();return;}
     const auto withEphemeralNote=[&](const QString& text){
      return currentTest&&result["ephemeralCredentials"].toBool()&&credentialStoreButton_
       ?putgd::strings::settings::settings_window::test_credentials_not_saved(text,credentialStoreButton_->text())
       :text;
     };
     if(kind=="testDestination"&&shown)sftpPanel_->clearOffers();
     if(kind=="testDestination"&&!result["summary"].toString().isEmpty()){setupFeedback(currentTest?withEphemeralNote(result["summary"].toString()):putgd::strings::settings::settings_window::original_test_succeeded(),true);emit viewStateChanged();return;}
    }
    if(kind=="connectAccount"||kind=="inspectAccount"){
     const auto revision=job["revision"].toString();
     if(conflict_||(!revision.isEmpty()&&revision!=settings_.revision())||!applyProtonAccountResult(data["profileId"].toString(),result,kind=="connectAccount")){Ui::feedback(plain(status_),putgd::strings::settings::settings_window::account_changed_while_loading(),true);emit viewStateChanged();return;}
     requestedFolders_.insert(data["profileId"].toString()+"/"+result["accountRootUid"].toString());
     if(kind=="connectAccount")setupFeedback(putgd::strings::settings::settings_window::account_connected_folders(),true);else{Ui::success(plain(status_),putgd::strings::settings::settings_window::folders_loaded());Ui::feedback(plain(destinationStatus_),{});}emit viewStateChanged();
     if(data["profileId"]!=profileId_->text()&&destinationPage_->isVisible())activateDestinations();
     return;
    }
    if(QStringList{"createFolder","storeSharePassword"}.contains(kind)&&(data["profileId"]!=profileId_->text()||providerType_->currentData()!="proton-drive"||conflict_)){Ui::feedback(plain(status_),putgd::strings::settings::settings_window::setup_for_original(),true);emit viewStateChanged();return;}

    if(kind=="createFolder"){protonAccountUid_=result["accountRootUid"].toString();addProtonFolder(protonFolder_,result["uid"].toString(),result["name"].toString());protonFolder_->setCurrentIndex(protonFolder_->count()-1);dirty();queueEdit(protonFolder_);}
    else if(kind=="storeSharePassword"){auto profiles=draft_["profiles"].toArray();if(profileIndex_>=0&&profileIndex_<profiles.size()){auto p=profiles[profileIndex_].toObject();auto s=p["settings"].toObject();s["sharePasswordReference"]=result["reference"];p["settings"]=s;profiles[profileIndex_]=p;draft_["profiles"]=profiles;dirty();queueEdit(protonFolder_);}}
    const QString testText=kind!="testDestination"?QString{}:currentTest?(result["service"]=="Imgur"||(result.contains("linkAfterDelete")&&result.contains("browser"))?putgd::strings::settings::settings_window::test_imgur(ImgurPanel::browserLabel(result["browser"].toObject())):result["service"]=="Uguu"&&result["uguu"].toBool()?putgd::strings::settings::settings_window::test_uguu():(result["service"]=="Catbox"||result["service"]=="Litterbox")&&result.contains("uploaded")&&!result["uploaded"].toBool()?(result["userhash"]=="format_ok"?putgd::strings::settings::settings_window::test_catbox_userhash(result["service"].toString()):putgd::strings::settings::settings_window::test_catbox(result["service"].toString())):result["testScope"]=="account-folder"?putgd::strings::settings::settings_window::test_account_folder():result["cleanupStatus"]=="unsupported"?(result["deletionLeftOut"].toString().isEmpty()?putgd::strings::settings::settings_window::test_no_deletion_url():result["deletionLeftOut"]=="other_host"?putgd::strings::settings::settings_window::test_deletion_other_host():putgd::strings::settings::settings_window::test_deletion_unusable()):(result.contains("shareTested")&&!result["shareTested"].toBool())?putgd::strings::settings::settings_window::test_upload_cleanup():putgd::strings::settings::settings_window::test_upload_link_cleanup()):putgd::strings::settings::settings_window::original_test_succeeded();
    const QString shownTestText=currentTest&&result["ephemeralCredentials"].toBool()&&credentialStoreButton_?putgd::strings::settings::settings_window::test_credentials_not_saved(testText,credentialStoreButton_->text()):testText;
    if(kind=="testDestination")setupFeedback(shownTestText,true);
    // #2079: what the encrypted-page check found, after the test's own result.
    if(kind=="testDestination"&&currentTest&&result.contains("encrypt")){const auto encrypt=result["encrypt"].toObject();
     const auto note=encrypt["state"]=="passed"?putgd::strings::settings::settings_window::encrypted_links_work_here():putgd::strings::settings::settings_window::encrypted_unavailable(encrypt["reason"].toString());
     plain(destinationStatus_);setupFeedback(testText+QLatin1Char(' ')+note,true);loadEncryptPanel(true);}
    else if(kind=="testDestination"){}
    else{static const QHash<QString,QString> results{{"storeCredentials",putgd::strings::settings::settings_window::credentials_stored()},{"unlockCredentials",putgd::strings::settings::settings_window::saved_credentials_unlocked()},{"createFolder",putgd::strings::settings::settings_window::folder_created()},{"storeSharePassword",putgd::strings::settings::settings_window::link_password_stored()},{"storeEncryptPassphrase",putgd::strings::settings::settings_window::encrypted_links_passphrase_saved()},{"unlockEncryptPassphrase",putgd::strings::settings::settings_window::encrypted_links_passphrase_unlocked()}};const auto resultText=results.value(kind,strings::settings::settings_window::done());
     setupFeedback(QStringList{"createFolder","storeSharePassword"}.contains(kind)&&dirty_
      ?strings::settings::notice::followed_by(resultText,strings::settings::settings_window::changes_save_automatically()):resultText,true);}
   }
   emit viewStateChanged();
  }else{
   if(e)status(e);
   // Retry only the read-only inspection. Keep other accepted jobs moving too.
   if(setupJobs_.size()>1){const QJsonValue pending=setupJobs_[index];setupJobs_.removeAt(index);setupJobs_.append(pending);}
  }
 });
}
void SettingsWindow::showConflictActions(){placeConflictBanners();if(captureOutputBlock_)updateCaptureInheritance();}
QString SettingsWindow::conflictMessage(){return putgd::strings::settings::settings_window::settings_changed_elsewhere_select_retry();}
// The banner says what the status line would; the line keeps its words for agents and other errors.
void SettingsWindow::placeConflictBanners(){
 for(int i=0;i<conflictBanners_.size();++i){auto* label=i?destinationStatus_:status_;if(!label)continue;const bool reported=label->property("errorCode").toString()=="config_conflict"&&!label->text().isEmpty();
  // The line comes back before the banner goes: the row shows while either part does.
  if(conflict_)conflictBanners_[i]->setText(reported?label->text():conflictMessage());label->parentWidget()->setVisible(!conflict_||!reported);reloadConflict_[i]->setVisible(conflict_);conflictBanners_[i]->setVisible(conflict_);if(conflict_)conflictBanners_[i]->announce();}
}
// #2151: the one table of which Settings page shows each setting, by its configuration path.
QString SettingsWindow::settingPage(const QString& path){
 const auto group=path.section('/',1,1),key=path.section('/',2,2);
 if(path=="/retention/keepHistoryThumbnails"||path=="/preferences/historyPreviewQuality")return "Capture";
 if(group=="limits"||group=="retention"||path.startsWith("/preferences/diagnostics")||path=="/preferences/unhingedMode"||(group=="preferences"&&key=="annotationDefaults"))return "Advanced";
 if(group=="actions")return path.section('/',3,3)=="shortcut"?QStringLiteral("Shortcuts"):QStringLiteral("Output");
 if(group=="archive"||group=="naming"||group=="captureDefaults"||path=="/preferences/uploadClipboardBehavior"||path=="/preferences/linkFormat")return "Output";
 if(group=="preferences"&&QStringList{"textRecognitionEngine","textRecognitionLanguages","quickRedactTerms","quickRedactPatterns","sensitiveTextCheck"}.contains(key))return "Text";
 if(group=="preferences"&&(QStringList{"mainCaptureAction","regionSelectionMode","captureDelaySeconds","captureDelayShortcuts","recordingFrameRate","recordingMicrophoneDevice","recordingClickHighlights","captureStyle"}.contains(key)||key.startsWith("scrollCapture")))return "Capture";
 return "General";
}
// What a reload discards, in the words of the page that shows it.
QStringList SettingsWindow::draftEdits()const{
 QStringList edits;const auto add=[&edits](const QString& text){if(!edits.contains(text))edits.append(text);};
 const auto draft=candidate();auto base=baseDocument_.isEmpty()?settings_.document():baseDocument_;if(base.isEmpty())base=Settings::defaults();
 // Settings controls by their bound path; their accessible names are the visible labels.
 QHash<QString,QString> names;QList<QWidget*> controls=findChildren<QWidget*>();if(destinationPage_)controls+=destinationPage_->findChildren<QWidget*>();
 for(auto* control:std::as_const(controls)){const auto path=control->property("configPath").toString();if(path.isEmpty()||path.contains("{profile}")||names.contains(path)||(qobject_cast<QLineEdit*>(control)&&qobject_cast<QComboBox*>(control->parentWidget())))continue;auto name=control->property("settingName").toString();if(name.isEmpty())name=qobject_cast<QAbstractButton*>(control)?qobject_cast<QAbstractButton*>(control)->text():control->accessibleName();if(!name.isEmpty())names.insert(path,name);}
 const auto describe=[&](const QString& path)->QString{
  const auto parts=path.split('/',Qt::SkipEmptyParts);const auto group=parts.value(0);
  if(group=="actions"&&parts.size()>2&&parts[2]=="shortcut")return putgd::strings::settings::settings_window::path_hotkey(actionLabel(parts[1]));
  if(group=="actions")return putgd::strings::settings::settings_window::path_action_output(pageName(settingPage(path)),actionLabel(parts.value(1)));
  if(group=="captureDefaults")return putgd::strings::settings::settings_window::path_capture_output(pageName(settingPage(path)));
  for(auto prefix=path;!prefix.isEmpty();prefix=prefix.left(qMax(0,int(prefix.lastIndexOf('/'))))){
   if(names.contains(prefix))return putgd::strings::settings::settings_window::path_setting(pageName(settingPage(path)),names.value(prefix));
  }
  return putgd::strings::settings::settings_window::path_raw(parts.join(" › "));
 };
 // Leaf differences, outside the destination list.
 std::function<void(const QJsonValue&,const QJsonValue&,const QString&)> compare=[&](const QJsonValue& now,const QJsonValue& before,const QString& path){
  if(now==before)return;
  if(now.isObject()&&before.isObject()){const auto a=now.toObject(),b=before.toObject();auto keys=a.keys();for(const auto& key:b.keys())if(!a.contains(key))keys.append(key);for(const auto& key:std::as_const(keys))compare(a.value(key),b.value(key),path+"/"+key);return;}
  add(describe(path));
 };
 for(const auto& key:draft.keys())if(key!="profiles")compare(draft.value(key),base.value(key),"/"+key);
 for(const auto& key:base.keys())if(key!="profiles"&&!draft.contains(key))compare({},base.value(key),"/"+key);
 // Destinations by name: new, changed, removed, reordered.
 const auto now=draft["profiles"].toArray(),before=base["profiles"].toArray();QStringList nowIds,beforeIds;QHash<QString,QJsonObject> previous;
 for(const auto& value:before){const auto profile=value.toObject();beforeIds.append(profile["id"].toString());previous.insert(profile["id"].toString(),profile);}
 for(const auto& value:now){const auto profile=value.toObject();const auto id=profile["id"].toString();nowIds.append(id);if(!previous.contains(id))add(putgd::strings::settings::settings_window::destination_entry_new(profile["label"].toString()));else if(previous.value(id)!=profile)add(putgd::strings::settings::settings_window::destination_entry(profile["label"].toString()));}
 for(const auto& id:beforeIds)if(!nowIds.contains(id))add(putgd::strings::settings::settings_window::destination_entry_removed(previous.value(id)["label"].toString()));
 QStringList kept;for(const auto& id:nowIds)if(beforeIds.contains(id))kept.append(id);QStringList was;for(const auto& id:beforeIds)if(nowIds.contains(id))was.append(id);if(kept!=was)add(putgd::strings::settings::settings_window::destinations_order());
 if(hasCredentialInputs())add(putgd::strings::settings::settings_window::credentials_typed_but_not_stored());
 return edits;
}
void SettingsWindow::reloadFromFile(){
 const auto edits=draftEdits();
 const QString text=edits.isEmpty()?putgd::strings::settings::settings_window::reload_confirmation():putgd::strings::settings::settings_window::reload_discards("• "+edits.join("\n• "));
 if(!Ui::confirm(this,putgd::strings::settings::settings_window::reload_settings_from_file_topic(),text,putgd::strings::settings::settings_window::reload_action(),!edits.isEmpty()))return;
 resetDraft(true);
}
void SettingsWindow::fitRails(){
 const int width=Ui::railWidth();
 // Row heights depend on whether a name wraps at the rail's width: measure them again once it is set.
 if(settingsRail_){if(settingsRail_->width()!=width||settingsRail_->minimumWidth()!=width){settingsRail_->setFixedWidth(width);if(settingsNavigation_)QTimer::singleShot(0,settingsNavigation_,[nav=settingsNavigation_]{nav->doItemsLayout();});}}
 if(destinationRail_){
  const bool narrow=destinationPage_&&destinationPage_->width()>0&&destinationPage_->width()<Ui::scaled(800);
  int target=width;
  if(!narrow){
   int widest=0;const QFontMetrics name(Ui::labelFont(true)),state(Ui::font(Ui::Type::metadata));
   for(int row=0;row<destinationList_->count();++row){const auto lines=destinationList_->item(row)->text().split('\n');widest=qMax(widest,qMax(name.horizontalAdvance(lines.value(0)),state.horizontalAdvance(lines.value(1))));}
   const int natural=widest+2*space(Space::l)+28+Ui::scaled(Ui::Metric::icon)+10;
   target=qBound(width,natural,width+2*space(Space::xl));
  }
  if(destinationRail_->width()!=target||destinationRail_->minimumWidth()!=target)destinationRail_->setFixedWidth(target);
 }
}
// How many History items went to the destination shown, for Remove destination's confirmation (#1759).
void SettingsWindow::refreshUploadedCount(){
 if(!destinationList_)return;const auto profiles=candidate()["profiles"].toArray();const int index=destinationList_->currentRow();if(index<0||index>=profiles.size())return;
 const auto id=profiles[index].toObject()["id"].toString();
 // Each destination keeps its own latest request, so a reply isn't dropped for another's.
 // Until it answers, the confirmation uses its unknown-count wording, not an older count.
 const auto ticket=++countSerial_;countRequests_[id]=ticket;uploadedCounts_.remove(id);
 settings_.request("history.counts",{{"profileId",id},{"uploadStatus","uploaded"}},this,[g=QPointer<SettingsWindow>(this),id,ticket](Error e,QJsonObject counts){if(g&&!e&&ticket==g->countRequests_.value(id))g->uploadedCounts_[id]=counts["total"].toInt();});
}
void SettingsWindow::showErrorLog(const QJsonObject& target){
 tabs_->setCurrentWidget(errorLogPage_);
 errorLogPage_->showEntry(target);
}
// #2151: ui.settingsPage. show selects a page as its rail row does; inspect reads a page (the one
// shown unless page names another) without changing anything: its cards, and each visible row's
// label, control, kind, value, enabled state, visible notes and buttons, as a user sees them. Rows
// opened inside a card (a disclosure's rows, an action's own output) name the panel they are in.
// The redaction boxes report how many lines they hold, never their text.
void SettingsWindow::settingsPageCommand(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply){
 const auto action=params["action"].toString(),key=params.contains("page")?params["page"].toString():currentPage();
 if(!pageKeys().contains(key)||(action!="inspect"&&action!="show")||(action=="show"&&!params.contains("page"))){reply({"invalid_request",putgd::strings::settings::settings_window::action_is_inspect_show_page(),{}},{});return;}
 if(action=="show")showPage(key);
 QJsonArray pages;for(const auto& page:pageKeys())pages.append(QJsonObject{{"page",page},{"name",pageName(page)},{"current",page==currentPage()}});
 QJsonArray cards;auto* scroll=qobject_cast<QScrollArea*>(tabs_->widget(pageIndex(key)));
 const auto text=[](QWidget* widget){if(auto* label=qobject_cast<QLabel*>(widget))return label->text();for(auto* label:widget->findChildren<QLabel*>())if(!label->text().isEmpty())return label->text();return QString();};
 // One visible row: its own label, the control it holds and what that control shows.
 const auto describeRow=[&](QWidget* row,const QString& in)->QJsonObject{
  QWidget* control=nullptr;QString kind;
  for(auto* candidate:row->findChildren<QWidget*>()){if(!candidate->isVisibleTo(scroll))continue;
   if(qobject_cast<QComboBox*>(candidate))kind="choice";else if(qobject_cast<QAbstractSpinBox*>(candidate))kind="number";else if(qobject_cast<QPlainTextEdit*>(candidate))kind="lines";
   else if(auto* button=qobject_cast<QPushButton*>(candidate);button&&button->objectName().startsWith("record")&&button->objectName().endsWith("Shortcut"))kind="text";
   else if(qobject_cast<QLineEdit*>(candidate)&&!qobject_cast<QComboBox*>(candidate->parentWidget())&&!qobject_cast<QAbstractSpinBox*>(candidate->parentWidget()))kind="text";
   else if(qobject_cast<QCheckBox*>(candidate))kind="check";
   else if(auto* tool=qobject_cast<QToolButton*>(candidate);tool&&tool->property("uiDisclosure").toBool())kind="disclosure";
   else if(auto* tool=qobject_cast<QToolButton*>(candidate);tool&&tool->menu())kind="menu";else continue;
   control=candidate;break;}
  // The cards present the same choice. Keep its automation ID and current value across layouts.
  if(row->objectName()=="appearanceChoices"){control=appearance_;kind="choice";}
  if(!control&&qobject_cast<QToolButton*>(row)&&row->property("uiDisclosure").toBool()){control=row;kind="disclosure";}
  QJsonObject shown{{"kind",kind.isEmpty()?QStringLiteral("note"):kind}};if(!in.isEmpty())shown["in"]=in;
  QString label=row->property("preferenceCaption").toString();
  if(control==appearance_&&label.isEmpty())label=row->accessibleName();
  if(kind=="check")label=static_cast<QCheckBox*>(control)->text();else if(kind=="disclosure"&&control==row)label=static_cast<QToolButton*>(row)->text();
  else if(auto* caption=qobject_cast<QWidget*>(row->property("preferenceLabel").value<QObject*>());caption&&(label.isEmpty()||kind=="disclosure"))label=text(caption);
  if(control){shown["control"]=control->objectName();shown["enabled"]=control->isEnabled();if(label.isEmpty())label=control->accessibleName();}
  shown["label"]=label;
  if(auto* combo=qobject_cast<QComboBox*>(control))shown["value"]=combo->currentText();
  else if(auto* spin=qobject_cast<QAbstractSpinBox*>(control))shown["value"]=spin->text();
  else if(auto* lines=qobject_cast<QPlainTextEdit*>(control))shown["lines"]=int(lines->toPlainText().split('\n',Qt::SkipEmptyParts).size());
  else if(auto* button=qobject_cast<QPushButton*>(control))shown["value"]=button->text();
  else if(auto* line=qobject_cast<QLineEdit*>(control)){if(line->echoMode()==QLineEdit::Normal)shown["value"]=line->text();}
  else if(auto* check=qobject_cast<QCheckBox*>(control))shown["checked"]=check->isChecked();
  else if(auto* tool=qobject_cast<QToolButton*>(control);tool&&kind=="disclosure")shown["open"]=tool->isChecked();
  // A row that is itself a line of text (a status line) is its own note.
  auto labels=row->findChildren<QLabel*>();if(auto* own=qobject_cast<QLabel*>(row))labels.prepend(own);
  QJsonArray notes;for(auto* note:std::as_const(labels)){if(!note->isVisibleTo(scroll)&&note!=row)continue;if(note->text().isEmpty()||note->text()==label||qobject_cast<QComboBox*>(note->parentWidget())||note->property("visualRole")=="unitSuffix")continue;bool inControl=false;for(auto* up=note->parentWidget();up&&up!=row&&note!=row;up=up->parentWidget())inControl|=qobject_cast<QAbstractButton*>(up)!=nullptr;if(inControl)continue;QJsonObject n{{"text",note->text()}};const auto tone=note->property("visualRole").toString();if(tone=="warning"||tone=="error")n["tone"]=tone;if(!note->objectName().isEmpty())n["name"]=note->objectName();notes.append(n);}
  if(!notes.isEmpty())shown["notes"]=notes;
  QJsonArray buttons;for(auto* button:row->findChildren<QPushButton*>())if(button->isVisibleTo(scroll))buttons.append(QJsonObject{{"name",button->objectName()},{"text",button->text()},{"enabled",button->isEnabled()}});
  if(!buttons.isEmpty())shown["buttons"]=buttons;
  return shown;
 };
 // A form's visible rows in order; a row holding forms of its own (an opened panel) gives their rows.
 std::function<void(QFormLayout*,const QString&,QJsonArray&)> readForm=[&](QFormLayout* form,const QString& in,QJsonArray& rows){
  for(int i=0;i<form->rowCount();++i){
   auto* item=form->itemAt(i,QFormLayout::SpanningRole);if(!item)item=form->itemAt(i,QFormLayout::FieldRole);auto* row=item?item->widget():nullptr;
   if(!row||!row->isVisibleTo(scroll))continue;
   if(row==annotations_){
    auto* fields=annotations_->findChild<QFormLayout*>();
    for(int n=0;n<fields->rowCount();++n){
     auto* field=fields->itemAt(n,QFormLayout::FieldRole)->widget();
     if(!field->isVisibleTo(scroll)||qobject_cast<QLabel*>(field))continue;
     const auto label=text(fields->labelForField(field));
     const auto* combo=qobject_cast<QComboBox*>(field);
     const auto* spin=qobject_cast<QSpinBox*>(field);
     const auto* button=qobject_cast<QPushButton*>(field);
     if(!combo&&!spin&&!button)continue;
     const auto value=combo?combo->currentText():spin?spin->text():button->text();
     rows.append(QJsonObject{{"label",label},{"control",field->objectName()},{"enabled",field->isEnabled()},
                             {"kind",combo?"choice":spin?"number":"text"},{"value",value}});
    }
    QJsonArray buttons;
    for(const auto& button:describeRow(row,in)["buttons"].toArray())
     if(button.toObject()["name"]!="annotationColor")buttons.append(button);
    rows.append(QJsonObject{{"kind","note"},{"label",row->accessibleName()},{"buttons",buttons}});
    continue;
   }
   if(row->findChild<QFormLayout*>()){for(auto* nested:row->findChildren<QFormLayout*>())if(nested->parentWidget()&&nested->parentWidget()->isVisibleTo(scroll))readForm(nested,nested->parentWidget()->objectName(),rows);continue;}
   // Spacers (Hotkeys' group gaps) have nothing to read.
   const auto shown=describeRow(row,in);if(shown["kind"]=="note"&&shown["label"].toString().isEmpty()&&!shown.contains("notes")&&!shown.contains("buttons"))continue;
   rows.append(shown);
  }
 };
 if(scroll)for(auto* section:scroll->widget()->findChildren<QWidget*>()){
  if(!section->property("preferenceSection").toBool()||!section->isVisibleTo(scroll))continue;
  QWidget* card=nullptr;for(auto* child:section->findChildren<QWidget*>(Qt::FindDirectChildrenOnly))if(child->property("preferenceCard").toBool())card=child;
  QFormLayout* form=nullptr;if(card)for(int i=0;card->layout()&&i<card->layout()->count()&&!form;++i)form=qobject_cast<QFormLayout*>(card->layout()->itemAt(i)->layout());
  auto* box=section->layout();QJsonObject entry{{"title",box&&box->count()?text(box->itemAt(0)->widget()):QString()}};
  if(box&&box->count()>1)if(auto* caption=qobject_cast<QLabel*>(box->itemAt(1)->widget()))entry["description"]=caption->text();
  QJsonArray rows;if(form)readForm(form,{},rows);
  // Each action with its own output (Different output for some actions): its header (the action,
  // the output it gets and Remove), then its own small form.
  for(auto* exception:section->findChildren<QWidget*>())if(exception->property("preferenceCard").toBool()&&exception->objectName().startsWith("captureException")&&exception->isVisibleTo(scroll)&&exception->layout()&&exception->layout()->count()>1){
   auto header=describeRow(exception->layout()->itemAt(0)->widget(),exception->objectName());if(auto* name=exception->findChild<QLabel*>(exception->objectName().replace("captureException","captureRowName")))header["label"]=name->text();rows.append(header);
   if(auto* editor=exception->layout()->itemAt(1)->widget();editor&&editor->isVisibleTo(scroll))if(auto* fields=qobject_cast<QFormLayout*>(editor->layout()))readForm(fields,editor->objectName(),rows);}
  entry["rows"]=rows;cards.append(entry);
 }
 // The responsive layout this page has at the window's current width (visual-language.md).
 // Only a form page on screen has a placed layout to report; another page's geometry would be stale.
 QJsonObject answer{{"page",key},{"name",pageName(key)},{"current",key==currentPage()},{"pages",pages},{"cards",cards}};
 if(scroll&&key==currentPage()&&scroll->isVisible()){int columns=1,contentWidth=0;for(auto* widget:scroll->widget()->findChildren<QWidget*>()){if(widget->objectName().endsWith("PreferenceColumn"))contentWidth=widget->width();auto* flow=dynamic_cast<Ui::CardColumns*>(widget->layout());if(flow&&(widget->objectName()=="shortcutGroups"||widget->objectName().endsWith("PreferenceSections")))columns=qMax(columns,flow->columns());}answer["columns"]=columns;answer["contentWidth"]=contentWidth;}
 reply({},answer);
}
void SettingsWindow::hotkeysCommand(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply){
 if(!shortcuts_){reply({"ui_unavailable",putgd::strings::settings::settings_window::hotkeys_page_isnt_available(),{}},{});return;}
 const auto action=params["action"].toString();
 if(action=="inspect"){reply({},shortcuts_->inspectState());return;}
 if(action=="check"){
  shortcuts_->checkFromAgent([g=QPointer<SettingsWindow>(this),reply=std::move(reply)](Error error)mutable{
   if(!g){reply({"ui_view_closed",putgd::strings::settings::settings_window::settings_closed_before_checking_hotkeys(),{}},{});return;}
   reply(error,g->shortcuts_->inspectState());
  });
  return;
 }
 const auto hotkeyAction=params["hotkeyAction"].toString();
 if(action=="restore"){
  shortcuts_->restoreHotkeyFromAgent(hotkeyAction,[g=QPointer<SettingsWindow>(this),reply=std::move(reply)](Error error)mutable{
   if(!g){reply({"ui_view_closed",putgd::strings::settings::settings_window::settings_closed_before_restoring_the(),{}},{});return;}
   reply(error,g->shortcuts_->inspectState());
  });
  return;
 }
 if(action=="set"||action=="clear"){
  if(autosaveBlocked_||conflict_){reply(actionSaveError(),shortcuts_->inspectState());return;}
  const QString expectedShortcut=action=="clear"?QString{}:QKeySequence::fromString(params["shortcut"].toString(),QKeySequence::PortableText).toString(QKeySequence::PortableText);
  settings_.whenCurrent([g=QPointer<SettingsWindow>(this),action,hotkeyAction,shortcut=params["shortcut"].toString(),expectedShortcut,reply=std::move(reply)](Error error)mutable{
   if(!g){reply({"ui_view_closed",putgd::strings::settings::settings_window::open_settings_before_driving_hotkeys(),{}},{});return;}
   if(error){reply({"settings_not_saved",putgd::strings::settings::settings_window::hotkey_not_changed(error.message),{}},{});return;}
   if(g->autosaveBlocked_||g->conflict_){reply(g->actionSaveError(),g->shortcuts_->inspectState());return;}
   auto afterEdit=[g,hotkeyAction,expectedShortcut,reply=std::move(reply)](Error editError,bool needsSave)mutable{
    if(!g){reply({"ui_view_closed",putgd::strings::settings::hotkey::settings_closed(),{}},{});return;}
    if(editError){reply(editError,g->shortcuts_->inspectState());return;}
    const QString hotkeyPath="/actions/"+hotkeyAction+"/shortcut";
    const auto hotkeySavePending=[&]{
     const auto accepted=g->acceptedDocument();
     return g->saving_||std::any_of(g->saveQueue_.cbegin(),g->saveQueue_.cend(),[&](const SaveOperation& op){
      return !g->waitsForDestination(op,accepted)||op.values.contains(hotkeyPath);
     });
    };
    const QString currentAccepted=g->settings_.document()["actions"].toObject()[hotkeyAction].toObject()["shortcut"].toString();
    const bool alreadySaved=!needsSave&&currentAccepted==expectedShortcut&&!hotkeySavePending()&&!g->autosaveBlocked_&&!g->conflict_;
    if(alreadySaved){
     g->settings_.refreshSnapshotAfter([g,reply=std::move(reply)](Error snapError)mutable{
      if(!g){reply({"ui_view_closed",putgd::strings::settings::hotkey::settings_closed(),{}},{});return;}
      reply(snapError,g->shortcuts_->inspectState());
     });
     return;
    }
    auto afterSave=[g,hotkeyAction,expectedShortcut,reply=std::move(reply)](Error saveError)mutable{
     if(!g){reply({"ui_view_closed",putgd::strings::settings::settings_window::settings_closed_saving_the_hotkey(),{}},{});return;}
     if(saveError){reply(saveError,g->shortcuts_->inspectState());return;}
     if(g->autosaveBlocked_||g->conflict_){reply(g->actionSaveError(),g->shortcuts_->inspectState());return;}
     const QString accepted=g->settings_.document()["actions"].toObject()[hotkeyAction].toObject()["shortcut"].toString();
     if(accepted!=expectedShortcut){reply({"settings_not_saved",putgd::strings::settings::settings_window::hotkey_wasnt_saved(),{}},g->shortcuts_->inspectState());return;}
     g->settings_.refreshSnapshotAfter([g,reply=std::move(reply)](Error snapError)mutable{
      if(!g){reply({"ui_view_closed",putgd::strings::settings::settings_window::settings_closed_saving_the_hotkey(),{}},{});return;}
      reply(snapError,g->shortcuts_->inspectState());
     });
    };
    g->flushAutosave();
    if(g->autosaveBlocked_||g->conflict_){afterSave(g->actionSaveError());return;}
    if(hotkeySavePending()){g->saveWaiters_.append(std::move(afterSave));return;}
    afterSave({});
   };
   if(action=="set")g->shortcuts_->setHotkeyFromAgent(hotkeyAction,shortcut,std::move(afterEdit));
   else g->shortcuts_->clearHotkeyFromAgent(hotkeyAction,std::move(afterEdit));
  });
  return;
 }
 reply({"invalid_request",putgd::strings::settings::settings_window::action_is_inspect_set_clear(),{}},{});
}
void SettingsWindow::errorLogCommand(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply){
 if(params["action"]!="inspect")tabs_->setCurrentWidget(errorLogPage_);
 errorLogPage_->command(params,std::move(reply));
}
bool SettingsWindow::selectDestination(const QString& profileId){
 if(!destinationList_||profileId.isEmpty())return false;
 const auto profiles=candidate()["profiles"].toArray();
 for(int row=0;row<profiles.size()&&row<destinationList_->count();++row)if(profiles[row].toObject()["id"]==profileId){destinationList_->setCurrentRow(row);return true;}
 return false;
}
void SettingsWindow::loadEncryptPanel(bool edited){
 if(!encryptPanel_||profileIndex_<0)return;
 const auto profiles=draft_["profiles"].toArray();if(profileIndex_>=profiles.size())return;
 const auto profile=edited?editedProfile():profiles[profileIndex_].toObject();
 const bool previous=loading_;loading_=true;
 auto status=settings_.destinationStatus().value(profile["id"].toString()).toObject();
 // A check of the saved connection says nothing about an edited one: until it is tested, On isn't
 // offered, and the card says the destination changed after its check (#2118).
 const auto check=status["encrypt"].toObject();
 if(check.contains("fingerprint")&&check["fingerprint"].toString()!=destinationcheck::fingerprint(profile))status["encrypt"]=QJsonObject{{"state","changed"}};
 // The connection's own check, likewise, so "Uploads work here" is said only of the connection shown.
 status["state"]=checkState(profile);
 encryptPanel_->setProviderCapabilities(settings_.diagnostics().value("capabilities").toObject().value("providers").toObject());
 encryptPanel_->load(profile,status,false,edited);
 // #2145: no card where the destination can never encrypt; on SFTP it comes and goes with the Link address.
 if(encryptSection_)encryptSection_->setVisible(encryptPanel_->shown());
 if(shortener_){
  const QSignalBlocker block(shortener_);
  shortenerSection_->setVisible(shorteners::eligible(profile));
  shortener_->clear();shortener_->addItem(strings::settings::shorteners::none(),QString{});
  for(const auto& value:draft_.value("shorteners").toArray()){
   const auto def=value.toObject();shortener_->addItem(def["label"].toString(),def["id"].toString());
  }
  shortener_->setEnabled(shortener_->count()>1);
  shortener_->setCurrentIndex(qMax(0,shortener_->findData(profile["shortener"].toString())));
  if(auto* hint=findControl<QLabel*>("destinationShortenerHint"))hint->setText(shortener_->count()>1?strings::settings::shorteners::hint():strings::settings::shorteners::empty());
 }
 loading_=previous;
}
// ui.encryptedLinks (#2079): inspect the Encrypted links card, change its mode or unlock its passphrase.
void SettingsWindow::encryptedLinksCommand(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply){
 // #2131: another client's change the resident has announced is read first. Driven from the stale
 // copy, a mode change would be saved against the old revision and refused as a conflict.
 // The destination shown now is the one meant, even if reading the change selects another.
 auto command=params;
 if(command["profileId"].toString().isEmpty()&&destinationPage_&&destinationPage_->isVisible()){if(profileIndex_<0){reply({"profile_not_found",putgd::strings::settings::settings_window::select_destination_first(),{}},{});return;}command["profileId"]=profileId_->text();}
 // The whole command, the wait included, answers within the resident's 10 s deadline
 // (UiProcessController): an answer after it would fail the window as ui_protocol, so a later one is
 // dropped and the resident answers with its own timeout.
 QElapsedTimer started;started.start();auto pending=std::make_shared<std::function<void(Error,QJsonObject)>>([reply=std::move(reply),started](Error e,QJsonObject state){if(started.elapsed()<9500)reply(e,state);});
 const Error unread{"settings_not_saved",putgd::strings::settings::settings_window::encrypted_links_wasnt_changed_settings(),{}};
 QTimer::singleShot(8000,this,[pending,unread]{if(auto late=std::exchange(*pending,{}))late(unread,{});});
 settings_.whenCurrent([g=QPointer<SettingsWindow>(this),command,pending,started,unread](Error error){
  auto reply=std::exchange(*pending,{});if(!reply)return;
  if(started.elapsed()>=8000){reply(unread,{});return;}
  // The change couldn't be read: nothing is driven from the stale copy.
  if(error){reply({"settings_not_saved",putgd::strings::settings::settings_window::encrypted_not_changed(error.message),{}},{});return;}
  if(!g){reply({"ui_view_closed",putgd::strings::settings::destination::open_first(),{}},{});return;}
  g->driveEncryptedLinks(command,std::move(reply),int(8000-started.elapsed()));
 });
}
void SettingsWindow::driveEncryptedLinks(const QJsonObject& params,std::function<void(Error,QJsonObject)> reply,int budgetMs){
 if(!destinationPage_||!destinationPage_->isVisible()){reply({"ui_view_closed",putgd::strings::settings::destination::open_first(),{}},{});return;}
 if(QApplication::activeModalWidget()){reply({"control_unavailable",putgd::strings::settings::destination::control_unavailable(),{}},{});return;}
 const auto requested=params["profileId"].toString();
 if(!requested.isEmpty()&&requested!=profileId_->text()){const int index=profile_->findData(requested);if(index<0){reply({"profile_not_found",putgd::strings::settings::destination::unknown_id(),{}},{});return;}profile_->setCurrentIndex(index);}
 if(profileIndex_<0||!encryptPanel_){reply({"profile_not_found",putgd::strings::settings::settings_window::select_destination_first(),{}},{});return;}
 const auto action=params["action"].toString();
 // #2118: test answers once the resident took or refused it (beginSetup's request).
 if(action=="test"){if(encryptTestReply_){reply({"setup_busy",putgd::strings::settings::settings_window::test_upload_link_is_already(),{}},{});return;}encryptTestReply_=reply;encryptTestFor_=profileId_->text();}
 if(action!="inspect"){QString refusal;if(!encryptPanel_->drive(params,&refusal)){if(action=="test")encryptTestReply_={};reply({action=="test"?"control_unavailable":"encrypt_unavailable",refusal,{}},{});return;}}
 // A test Settings refused before asking the resident (an edit still saving, say) is answered with what Settings shows.
 if(action=="test"){if(!testAccepting_)if(auto pending=std::exchange(encryptTestReply_,{})){const auto shown=status_->text();pending({"setup_busy",shown.isEmpty()?putgd::strings::settings::settings_window::test_upload_link_couldnt_start():shown,{}},{});}return;}
 if(action!="mode"){reply({},encryptState());return;}
 // #2103: a mode change answers once the file has it, never while it is only queued: an agent's
 // next call, such as setup.storeEncryptPassphrase, reads the saved mode.
 const auto serial=++encryptWaitSerial_;encryptWaits_.append({serial,profileId_->text(),encryptPanel_->mode(),std::move(reply)});
 // Within the resident's 10 s deadline for a window's answer (UiProcessController).
 QTimer::singleShot(budgetMs,this,[this,serial]{settleEncryptWaits(serial);});
 // The resident's own copy confirms it: a change made elsewhere that this window hasn't read yet
 // could otherwise make the change look already saved. Only a snapshot requested after this call
 // counts, and one asked for while a save is in flight is requested after it.
 settings_.refreshSnapshotAfter([g=QPointer<SettingsWindow>(this),serial](Error e){if(!g)return;for(auto& wait:g->encryptWaits_)if(wait.serial==serial){wait.confirmed=true;wait.confirmError=e;}g->settleEncryptWaits();});
 settleEncryptWaits();
}
QString SettingsWindow::savedEncryptMode(const QString& profileId)const{
 for(const auto& value:settings_.document()["profiles"].toArray())if(const auto profile=value.toObject();profile.value("id")==profileId)return profile.value("encrypt").toObject().value("mode").toString(QStringLiteral("off"));
 return {};
}
// saved: the file has the mode shown, with nothing for this destination still waiting to be sent.
QJsonObject SettingsWindow::encryptState()const{
 auto state=encryptPanel_->viewState();const auto id=profileId_->text();state["profileId"]=id;
 // #2118: how this destination's last Test upload and link ended, while this window watched it.
 // Only of the connection shown: an edited destination's earlier test says nothing about it.
 if(auto outcome=testOutcomes_.value(id);!outcome.isEmpty()&&outcome.take("fingerprint").toString()==destinationcheck::fingerprint(editedProfile()))state["lastTest"]=outcome;
 state["saved"]=savedEncryptMode(id)==encryptPanel_->mode()&&!queued("destination:"+id);return state;
}
// Each waiting mode change is answered once the file has it, or with settings_not_saved once it can't
// be: saving stopped (a conflict, a failure waiting for Retry saving), the edit was refused or replaced,
// or, at its deadline (expired), it is still queued, such as behind a destination setup.
void SettingsWindow::settleEncryptWaits(quint64 expired){
 QList<std::pair<EncryptWait,Error>> answered;
 for(int i=0;i<encryptWaits_.size();){
  const auto& wait=encryptWaits_[i];const bool pending=queued("destination:"+wait.profileId);
  Error error;bool done=true;
  const bool saved=savedEncryptMode(wait.profileId)==wait.mode&&!pending;
  if(saved&&wait.confirmed&&!wait.confirmError){}
  else if(saved&&!wait.confirmed&&wait.serial!=expired)done=false;
  else if(wait.confirmError)error={"settings_not_saved",putgd::strings::settings::settings_window::encrypted_not_confirmed(wait.confirmError.message),{}};
  else if(conflict_||autosaveBlocked_){const auto shown=status_->property("feedbackTone")=="error"?status_->text():QString();error={"settings_not_saved",shown.isEmpty()?putgd::strings::settings::settings_window::encrypted_links_wasnt_saved_settings():putgd::strings::settings::settings_window::encrypted_not_saved_shown(shown),{}};}
  else if(!pending&&!saved){QString reason;for(auto it=notSaved_.cbegin();it!=notSaved_.cend();++it)if(it.key().section('|',0,0)==wait.profileId)reason=it.value();
   error={"settings_not_saved",reason.isEmpty()?putgd::strings::settings::settings_window::encrypted_links_wasnt_saved_it():putgd::strings::settings::settings_window::encrypted_not_saved_reason(reason),{}};}
  else if(wait.serial==expired)error={"settings_not_saved",putgd::strings::settings::settings_window::encrypted_links_isnt_saved_yet(),{{"pending",true}}};
  else done=false;
  if(!done){++i;continue;}
  answered.append({encryptWaits_.takeAt(i),error});
 }
 // A success describes the change that was saved, whatever the panel shows by now.
 for(auto& [wait,error]:answered){if(error){wait.reply(error,{});continue;}auto state=encryptPanel_&&wait.profileId==profileId_->text()?encryptState():QJsonObject{{"profileId",wait.profileId}};state["mode"]=wait.mode;state["saved"]=true;wait.reply({},state);}
}
}
