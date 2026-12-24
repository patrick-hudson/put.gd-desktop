#include "EditorWindow.h"
#include "core/AnnotationDefaults.h"
#include "core/SaveFile.h"
#include <QSignalBlocker>
#include "core/StringsList.h"
#include "core/DestinationRules.h"
#include "FileDialog.h"
#include "Theme.h"
#include "ScreenFit.h"
#include "Ui.h"
#include "BlurRadius.h"
#include "QuickRedactRunner.h"
#include "core/TextJobProtocol.h"
#include "platform/HostOpen.h"
#include "ui/OpenLink.h"
#include <QAccessible>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QFileInfo>
#include <QGridLayout>
#include <QGuiApplication>
#include <QJsonArray>
#include <algorithm>
#include <cmath>
#include <QPainter>
#include <QScrollArea>
#include <QScrollBar>
#include "core/Settings.h"
#include <QButtonGroup>
#include <QCloseEvent>
#include <QCheckBox>
#include <QComboBox>
#include <QFontComboBox>
#include <QMap>
#include <QDeadlineTimer>
#include <QPointer>
#include <QAbstractSpinBox>
#include <QDateTime>
#include <QDir>
#include <QHBoxLayout>
#include <QLabel>
#include <QDialog>
#include <QMessageBox>
#include <QMenu>
#include <QActionGroup>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QThread>
#include <memory>
#include <QFileDialog>
#include <QScreen>
#include <QShortcut>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QStandardPaths>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include "putgd/strings/core.h"
#include "putgd/strings/editor.h"

namespace putgd {
using editor::Tool;
using Ui::Space;
namespace {
// The Quick redact menu's words for each category; a selected suggested mark names its category the same way.
QString quickRedactLabel(const QString& category){
 static const QHash<QString,QString> labels{{"email",putgd::strings::editor::editor_window::email_addresses()},{"phone",putgd::strings::editor::editor_window::phone_numbers()},{"ip",putgd::strings::editor::editor_window::ip_addresses()},{"card",putgd::strings::editor::editor_window::card_numbers()},{"key",putgd::strings::editor::editor_window::keys_tokens()},{"name",putgd::strings::editor::editor_window::my_username_name()},{"list",putgd::strings::editor::editor_window::my_redaction_list()}};
 return labels.value(category,category);
}
// Each mark with the union of the recognized words' boxes it was padded from (unpadded), one per visual row of the match
// (quickRedact::markBoxes): a match across two rows is two marks, never one box over the pixels between them.
QList<QPair<QRect,QRect>> markedWords(const QList<editor::RecognizedWord>& candidates,const editor::quickRedact::Match& match,const QRect& bounds,const QImage& image){
 QList<QPair<QRect,QRect>> out;
 for(const auto& box:editor::quickRedact::markBoxes(candidates,match,bounds,image))out.append({box.mark,box.words});
 return out;
}
QFrame* separator(QWidget* parent){auto* line=Ui::rule(parent,Qt::Vertical);line->setFixedHeight(Ui::scaled(22));return line;}
// A colour choice: its colour in a rounded square, a ring when chosen, the
// accent ring under keyboard focus. The custom picker stays neutral.
// The 32 px button is the hit target; the painted square stays 24 px. Its
// edge is the 3:1 control outline, on whole pixels, so white stays visible
// on the light panel and near-black on the dark one.
class Swatch final:public QToolButton {
public:
 Swatch(const QColor& color,QWidget* parent,bool custom=false):QToolButton(parent),color_(color),custom_(custom){setFixedSize(Ui::scaled(32),Ui::scaled(32));setFocusPolicy(Qt::StrongFocus);setCursor(Qt::PointingHandCursor);}
protected:
 void paintEvent(QPaintEvent*)override{
  QPainter p(this);p.setRenderHint(QPainter::Antialiasing);const auto& t=Theme::current();const qreal inset=(width()-Ui::scaled(24))/2.0;const QRectF box=QRectF(rect()).adjusted(inset,inset,-inset,-inset);
  Ui::paintRoundedBox(&p,box,custom_?t.surfaceRaised:color_,t.controlOutline,Ui::Metric::swatchRadius);
  if(custom_)Ui::icon("add",t.textSecondary).paint(&p,QRect(qRound(box.center().x()-Ui::scaled(14)/2.0),qRound(box.center().y()-Ui::scaled(14)/2.0),Ui::scaled(14),Ui::scaled(14)));
  if(isChecked())Ui::paintRoundedBox(&p,rect(),{},t.text,7,2);
  else if(underMouse())Ui::paintRoundedBox(&p,QRectF(rect()).adjusted(1,1,-1,-1),{},t.borderStrong,Ui::innerRadius(7,1));
  if(hasFocus()&&window()->testAttribute(Qt::WA_KeyboardFocusChange))Ui::paintRoundedBox(&p,rect(),{},t.accent,7,1.5);
 }
private:QColor color_;bool custom_;
};
class KeyboardHelp final:public QWidget {
public:
 explicit KeyboardHelp(QWidget* parent):QWidget(parent){grid_=new QGridLayout(this);grid_->setContentsMargins(0,0,0,0);grid_->setHorizontalSpacing(Ui::space(Space::s));grid_->setVerticalSpacing(Ui::space(Space::s));grid_->setColumnStretch(1,1);setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);}
 void addShortcut(QLabel* key,QLabel* meaning){auto* pair=new QWidget(this);auto* line=new QBoxLayout(QBoxLayout::LeftToRight,pair);line->setContentsMargins(0,0,0,0);line->addWidget(meaning);line->addWidget(key);rows_.append({pair,key,meaning});grid_->addWidget(pair,rows_.size()-1,0,1,2);reflow();}
protected:
 void resizeEvent(QResizeEvent* event)override{QWidget::resizeEvent(event);reflow();}
 void showEvent(QShowEvent* event)override{QWidget::showEvent(event);reflow();}
private:
 struct Pair{QWidget* widget;QLabel* key;QLabel* meaning;};QGridLayout* grid_;QList<Pair> rows_;
 void reflow(){const int room=contentsRect().width(),gap=Ui::space(Space::m);bool anyStacked=false;for(const auto& pair:rows_){Ui::role(pair.meaning,"body");Ui::role(pair.key,"secondary");Ui::setMono(pair.key,Ui::Type::technical);pair.key->setMinimumWidth(0);pair.key->setMaximumWidth(QWIDGETSIZE_MAX);const int keyWidth=pair.key->fontMetrics().horizontalAdvance(pair.key->text());const bool stacked=pair.meaning->fontMetrics().horizontalAdvance(pair.meaning->text())+gap+keyWidth>room;anyStacked|=stacked;auto* line=static_cast<QBoxLayout*>(pair.widget->layout());line->setDirection(stacked?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight);line->setSpacing(stacked?1:gap);line->setStretch(0,stacked?0:1);line->setStretch(1,0);if(!stacked)pair.key->setFixedWidth(keyWidth);pair.widget->setProperty("stacked",stacked);}setProperty("stacked",anyStacked);}
};
// On Linux a drop-down's accessible name is its chosen text, so its title reaches a screen reader only through
// this label's setBuddy, or as the description of a drop-down without a label (#2962).
QLabel* fieldLabel(const QString& text,QWidget* parent){auto* label=new QLabel(text,parent);Ui::role(label,"caption");return label;}
QWidget* column(QWidget* parent,QVBoxLayout*& layout){auto* widget=new QWidget(parent);layout=new QVBoxLayout(widget);layout->setContentsMargins(0,0,0,0);layout->setSpacing(Ui::space(Space::s));return widget;}
// Tool names in editor.view, in Tool order.
const QStringList toolNames{"select","redact","blur","crop","arrow","rectangle","highlight","text","step","pen","ellipse","line","copyText","style"};
QJsonValue rectValue(const std::optional<QRect>& r){if(!r)return QJsonValue();return QJsonArray{r->x(),r->y(),r->width(),r->height()};}
bool integerIn(const QJsonValue& value,double minimum,double maximum,int& out){
 if(!value.isDouble())return false;const double number=value.toDouble();
 if(!std::isfinite(number)||std::floor(number)!=number||number<minimum||number>maximum)return false;
 out=int(number);return true;
}
}

EditorWindow::EditorWindow(editor::EditDocument& doc,QWidget* parent):QWidget(parent),doc_(doc){
 Ui::styleWindow(*this);
 setObjectName("putgdWindow");setWindowTitle(putgd::strings::core::window::title(putgd::strings::editor::editor_window::edit_image_topic()));setWindowIcon(Ui::icon("brand"));
 setAttribute(Qt::WA_DeleteOnClose,false);
 chooser_=new FileDialog(this);
 text_=new EditorTextRecognition(doc_,this);
 auto* root=new QVBoxLayout(this);root->setContentsMargins(0,0,0,0);root->setSpacing(0);
 // The document header: the truthful draft state, not a claim about the source.
 header_=Ui::WindowHeader::install(this,root);header_->setDocument(putgd::strings::editor::editor_window::edit_image(),putgd::strings::editor::editor_window::not_uploaded());

 auto* toolbar=new Ui::Surface("bg",Qt::BottomEdge,this);toolbar->setObjectName("editorToolbar");toolbar->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);toolbar->installEventFilter(this);
 // Tools at the left, history and zoom at the right; when even folded tools
 // and no gaps cannot hold both on one row (large text, a narrow window),
 // history and zoom move to a second row instead of squeezing a label.
 toolbarGrid_=new QGridLayout(toolbar);toolbarGrid_->setContentsMargins(Ui::space(Space::m),Ui::space(Space::s),Ui::space(Space::m),Ui::space(Space::s));toolbarGrid_->setHorizontalSpacing(0);toolbarGrid_->setVerticalSpacing(Ui::space(Space::xs));
 auto* tools=new QHBoxLayout;tools->setContentsMargins(0,0,0,0);tools->setSpacing(Ui::space(Space::xs));toolsLayout_=tools;
 auto* history=new QHBoxLayout;history->setContentsMargins(0,0,0,0);history->setSpacing(Ui::space(Space::xs));actionsLayout_=history;
 toolbarGrid_->addLayout(tools,0,0);toolbarGrid_->setColumnStretch(1,1);toolbarGrid_->addLayout(history,0,2);
 tools_=new QButtonGroup(this);tools_->setExclusive(true);
 // The tool is Redact; the marks it makes are redactions.
 struct Entry{Tool tool;const char* icon;QString label;const char* key;QString detail;};
 const Entry entries[]={{Tool::Select,"select",putgd::strings::editor::editor_window::select_move(),"V",""},{Tool::Crop,"crop",putgd::strings::editor::editor_window::crop(),"C",""},
  // #1893: Style, beside Crop: like it, it changes the document, not a mark.
  {Tool::Style,"capture-style",putgd::strings::editor::editor_window::style(),"S",putgd::strings::editor::editor_window::padding_a_backdrop_rounded_corners()},
  {Tool::Arrow,"annotate-arrow",putgd::strings::editor::editor_window::arrow(),"A",""},{Tool::Line,"line",putgd::strings::editor::editor_window::line(),"L",""},{Tool::Rectangle,"rectangle",putgd::strings::editor::editor_window::rectangle(),"R",""},{Tool::Ellipse,"ellipse",putgd::strings::editor::editor_window::ellipse(),"E",""},
  {Tool::Pen,"pen",putgd::strings::editor::editor_window::pen(),"P",""},{Tool::Highlight,"highlight",putgd::strings::editor::editor_window::highlight(),"H",""},{Tool::Text,"text",putgd::strings::editor::editor_window::text_label(),"T",""},{Tool::Step,"step",putgd::strings::editor::editor_window::step_number(),"N",""},
  {Tool::Redact,"redact",putgd::strings::editor::editor_window::redact(),"X",putgd::strings::editor::editor_window::covers_with_an_opaque_redaction()},{Tool::Blur,"blur",putgd::strings::editor::editor_window::blur(),"B",putgd::strings::editor::editor_window::a_visual_effect_only()},
  // #1428: Copy text, after Blur behind its own separator.
  {Tool::CopyText,"copy-text",putgd::strings::editor::editor_window::copy_text(),"G",putgd::strings::editor::editor_window::reads_the_text_in_the()}};
 for(const auto& entry:entries){
  if(entry.tool==Tool::Redact||entry.tool==Tool::CopyText){tools->addSpacing(Ui::space(Space::xs));tools->addWidget(separator(toolbar));tools->addSpacing(Ui::space(Space::xs));}
  auto* button=new QToolButton(toolbar);button->setCheckable(true);button->setIcon(Ui::icon(entry.icon));button->setProperty("uiIconBase",QSize(20,20));button->setIconSize(QSize(Ui::scaled(20),Ui::scaled(20)));button->setFixedHeight(Ui::scaled(36));button->setFocusPolicy(Qt::StrongFocus);
  const auto& label=entry.label;const auto& detail=entry.detail;const auto key=QString::fromLatin1(entry.key);
  button->setText(entry.tool==Tool::Select?putgd::strings::editor::editor_window::select():label);button->setToolButtonStyle(Qt::ToolButtonIconOnly);button->setFixedWidth(Ui::scaled(36));
  button->setToolTip(detail.isEmpty()?putgd::strings::editor::editor_window::tool_key(label,key):putgd::strings::editor::editor_window::tool_key_detail(label,key,detail));button->setAccessibleName(label);button->setAccessibleDescription(detail);
  Ui::role(button,"quiet");tools_->addButton(button,int(entry.tool));toolButtons_.insert(int(entry.tool),button);tools->addWidget(button);
  auto* shortcut=new QShortcut(QKeySequence(QString::fromLatin1(entry.key)),this);shortcut->setContext(Qt::WindowShortcut);
  connect(shortcut,&QShortcut::activated,this,[this,tool=entry.tool]{if(!busy_&&!canvas_->editingText())selectTool(tool);});
 }
 history->addSpacing(Ui::space(Space::xs));actionsSeparator_=separator(toolbar);history->addWidget(actionsSeparator_);history->addSpacing(Ui::space(Space::xs));
 auto toolButton=[&](const char* icon,const QString& tip){auto* button=new QToolButton(toolbar);button->setIcon(Ui::icon(icon));button->setProperty("uiIconBase",QSize(20,20));button->setIconSize(QSize(Ui::scaled(20),Ui::scaled(20)));button->setFixedSize(Ui::scaled(36),Ui::scaled(36));button->setFocusPolicy(Qt::StrongFocus);button->setToolTip(tip);button->setAccessibleName(tip);Ui::role(button,"quiet");history->addWidget(button);return button;};
 undo_=toolButton("undo",putgd::strings::editor::editor_window::undo_ctrl_z());redo_=toolButton("redo",putgd::strings::editor::editor_window::redo_ctrl_shift_z());
 history->addSpacing(Ui::space(Space::xs));history->addWidget(separator(toolbar));history->addSpacing(Ui::space(Space::xs));
 // One zoom menu reports the live percentage; document size stays in the footer.
 status_=new QToolButton(toolbar);status_->setObjectName("editorZoom");status_->setAccessibleName(putgd::strings::editor::editor_window::zoom());status_->setToolButtonStyle(Qt::ToolButtonTextOnly);status_->setPopupMode(QToolButton::InstantPopup);status_->setFocusPolicy(Qt::StrongFocus);Ui::role(status_,"quiet");history->addWidget(status_);
 auto* zoomMenu=new QMenu(status_);auto* zoomChoices=new QActionGroup(zoomMenu);zoomChoices->setExclusive(true);
 for(const int percent:{0,50,100,200}){auto* action=zoomMenu->addAction(percent?QString("%1%").arg(percent):putgd::strings::editor::editor_window::fit());action->setCheckable(true);action->setData(percent);zoomChoices->addAction(action);connect(action,&QAction::triggered,this,[this,percent]{if(percent)canvas_->setZoom(percent/100.0);else canvas_->fit();});}
 zoomMenu->addSeparator();
 for(const bool in:{true,false}){auto* action=zoomMenu->addAction(in?putgd::strings::editor::editor_window::zoom_in():putgd::strings::editor::editor_window::zoom_out());auto keys=QKeySequence::keyBindings(in?QKeySequence::ZoomIn:QKeySequence::ZoomOut);if(in&&!keys.contains(QKeySequence("Ctrl+=")))keys.append(QKeySequence("Ctrl+="));action->setShortcuts(keys);connect(action,&QAction::triggered,this,[this,in]{canvas_->zoomBy(in?1.25:0.8);});}
 zoomMenu->actions()[0]->setShortcut(QKeySequence("Ctrl+0"));
 zoomMenu->actions()[2]->setShortcut(QKeySequence("Ctrl+1"));
 // Share each action between the menu and the editor window. A separate
 // WindowShortcut plus a menu WidgetShortcut becomes ambiguous when Qt
 // restores focus to the menu's tool button, even after the popup closes.
 for(auto* action:zoomMenu->actions())if(!action->shortcuts().isEmpty()){action->setShortcutContext(Qt::WindowShortcut);addAction(action);}
 status_->setMenu(zoomMenu);
 root->addWidget(toolbar);

 // The canvas owns the space; the properties panel beside it keeps one width
 // whatever the tool, so the canvas never moves under the pointer.
 splitter_=new QSplitter(Qt::Horizontal,this);splitter_->setObjectName("editorSplitter");splitter_->setChildrenCollapsible(false);splitter_->setHandleWidth(1);
 canvasViewport_=new QWidget(splitter_);canvasViewport_->setObjectName("editorCanvasViewport");auto* canvasLayout=new QVBoxLayout(canvasViewport_);canvasLayout->setContentsMargins(0,0,0,0);canvasLayout->setSpacing(0);
 canvas_=new editor::EditorCanvas(doc_,canvasViewport_);canvasLayout->addWidget(canvas_);splitter_->addWidget(canvasViewport_);canvas_->installEventFilter(this);canvas_->setTextLayer(&text_->layer());
 // Properties scroll independently; document metadata stays in the footer.
 auto* side=new Ui::Surface("surface",{},splitter_);side->setObjectName("editorSide");side->setMinimumWidth(std::max(240,Ui::scaled(180)));
 propertiesWidth_=std::max(240,Ui::scaled(180));
 side_=side;side->installEventFilter(this);
 auto* sideLayout=new QVBoxLayout(side);sideLayout->setContentsMargins(0,0,0,0);sideLayout->setSpacing(0);
 auto* panel=new Ui::Surface("surface",{},side);panel->setObjectName("editorOptions");
 auto* panelScroll=new QScrollArea(side);propertiesScroll_=panelScroll;panelScroll->setObjectName("editorPropertiesScroll");panelScroll->setWidgetResizable(true);panelScroll->setFocusPolicy(Qt::NoFocus);panelScroll->setFrameShape(QFrame::NoFrame);panelScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);panelScroll->setWidget(panel);sideLayout->addWidget(panelScroll,1);
 splitter_->addWidget(side);splitter_->setStretchFactor(0,1);splitter_->setStretchFactor(1,0);
 connect(splitter_,&QSplitter::splitterMoved,this,[this]{propertiesWidth_=side_->width();});
 auto* properties=new QVBoxLayout(panel);properties_=properties;properties->setContentsMargins(Ui::space(Space::l),Ui::space(Space::l),Ui::space(Space::l),Ui::space(Space::l));properties->setSpacing(Ui::space(Space::m));
 QVBoxLayout* headingLayout=nullptr;auto* heading=column(panel,headingLayout);properties->addWidget(heading);
 auto* titleRow=new QHBoxLayout;titleRow->setContentsMargins(0,0,0,0);titleRow->setSpacing(Ui::space(Space::s));headingLayout->addLayout(titleRow);
 toolTitle_=new Ui::ElidedLabel(heading);toolTitle_->setElideMode(Qt::ElideRight);toolTitle_->setObjectName("editorToolTitle");toolTitle_->setWordWrap(false);Ui::role(toolTitle_,"sectionTitle");titleRow->addWidget(toolTitle_,1);
 toolHelp_=new QLabel(heading);toolHelp_->setObjectName("editorToolHelp");toolHelp_->setMinimumWidth(0);toolHelp_->setWordWrap(true);Ui::role(toolHelp_,"muted");headingLayout->addWidget(toolHelp_);
 blurWarning_=Ui::blurWarning([this]{if(!busy_){selectTool(Tool::Redact);}},panel);
 blurWarning_->findChild<QLabel*>("blurWarningText")->setObjectName("editorToolWarning");properties->addWidget(blurWarning_);
 hint_=Ui::label({},"secondary",panel);hint_->setWordWrap(true);properties->addWidget(hint_);
 // A selected Quick redact mark says which kind of text suggested it (#1618).
 suggested_=Ui::label({},"secondary",panel);suggested_->setObjectName("editorSuggested");suggested_->setWordWrap(true);suggested_->hide();properties->addWidget(suggested_);
 // Without a pointer: the tool's mark in the middle of the image (Insert).
 placeRow_=new QWidget(panel);auto* placeLayout=new QHBoxLayout(placeRow_);placeLayout->setContentsMargins(0,0,0,0);placeLayout->setSpacing(Ui::space(Space::s));
 place_=new QPushButton(placeRow_);place_->setObjectName("placeMark");place_->setProperty("uiIconBase",QSize(20,20));place_->setIconSize(QSize(Ui::scaled(20),Ui::scaled(20)));placeLayout->addWidget(place_);placeLayout->addStretch(1);properties->addWidget(placeRow_);
 // Divides the tool's help from its options; hidden when it has none.
 optionsRule_=new QWidget(panel);optionsRule_->setObjectName("editorOptionsRule");auto* ruleLayout=new QVBoxLayout(optionsRule_);ruleLayout->setContentsMargins(0,0,0,Ui::space(Space::m));ruleLayout->setSpacing(0);ruleLayout->addWidget(Ui::rule(optionsRule_));properties->addWidget(optionsRule_);
 QVBoxLayout* layout=nullptr;
 colorRow_=column(panel,layout);layout->addWidget(fieldLabel(putgd::strings::editor::editor_window::color(),colorRow_));
 swatchGroup_=new QButtonGroup(this);
 auto* grid=new QGridLayout;grid->setContentsMargins(0,0,0,0);grid->setSpacing(Ui::space(Space::xs));int cell=0;
 const QStringList colorNames{putgd::strings::editor::editor_window::red(),putgd::strings::editor::editor_window::orange(),putgd::strings::editor::editor_window::yellow(),putgd::strings::editor::editor_window::green(),putgd::strings::editor::editor_window::blue(),putgd::strings::editor::editor_window::white(),putgd::strings::editor::editor_window::black()};
 for(const auto& color:editor::annotationPalette()){
  static const char* const colorIds[]{"Red","Orange","Yellow","Green","Blue","White","Black"};auto* swatch=makeSwatch(color);swatch->setObjectName(QStringLiteral("colorSwatch")+QLatin1String(colorIds[cell]));swatch->setAccessibleName(putgd::strings::editor::editor_window::color_named(colorNames[cell]));swatch->setAccessibleDescription(color.name());swatch->setToolTip(putgd::strings::editor::editor_window::color_name_hex(colorNames[cell],color.name()));swatches_.append(swatch);grid->addWidget(swatch,cell/4,cell%4);++cell;
 }
 // The custom picker follows the palette, making two even rows of four rather
 // than six and an orphaned pair; recent custom colours get their own row.
 customColor_=new Swatch({},colorRow_,true);customColor_->setObjectName("customColor");
 customColor_->setToolTip(putgd::strings::editor::editor_window::custom_color());customColor_->setAccessibleName(putgd::strings::editor::editor_window::custom_color());grid->addWidget(customColor_,cell/4,cell%4);
 grid->setColumnStretch(4,1);layout->addLayout(grid);
 connect(customColor_,&QToolButton::clicked,this,&EditorWindow::pickCustomColor);
 auto* recent=new QWidget(colorRow_);recentLayout_=new QHBoxLayout(recent);recentLayout_->setContentsMargins(0,0,0,0);recentLayout_->setSpacing(Ui::space(Space::xs));recentLayout_->addStretch(1);recent->setObjectName("recentColors");recent->setAccessibleName(putgd::strings::editor::editor_window::recent_custom_colors());layout->addWidget(recent);
 properties->addWidget(colorRow_);
 widthRow_=column(panel,layout);auto* widthLabel=fieldLabel(putgd::strings::editor::editor_window::line_width(),widthRow_);layout->addWidget(widthLabel);
 width_=Ui::choiceBox(widthRow_);widthLabel->setBuddy(width_);width_->setObjectName("lineWidth");width_->addItem(putgd::strings::editor::editor_window::thin_2_px(),2);width_->addItem(putgd::strings::editor::editor_window::medium_4_px(),4);width_->addItem(putgd::strings::editor::editor_window::thick_8_px(),8);width_->setCurrentIndex(1);width_->setAccessibleName(putgd::strings::editor::editor_window::line_width());layout->addWidget(width_);
 properties->addWidget(widthRow_);
 auto* blurRadius=new BlurRadius(editor::EditDocument::minimumBlur,editor::EditDocument::maximumBlur,12,false,panel);blurRow_=blurRadius;Ui::role(blurRadius->label(),"caption");blurRadius->layout()->setSpacing(Ui::space(Space::s));
 strength_=blurRadius->slider();strength_->setObjectName("blurStrength");strengthValue_=blurRadius->spinBox();strengthValue_->setObjectName("blurStrengthValue");
 // Blur or Pixelate: two looks of the same visual effect, neither a redaction.
 blurStyleRow_=column(panel,layout);blurStyleRow_->setObjectName("editorBlurStyle");layout->addWidget(fieldLabel(putgd::strings::editor::editor_window::style(),blurStyleRow_));
 {
  auto* track=new Ui::SegmentTrack(blurStyleRow_);track->setObjectName("blurStyleTrack");track->setAccessibleName(putgd::strings::editor::editor_window::blur_style());auto* group=new QButtonGroup(this);group->setExclusive(true);
  blurStyle_=new QToolButton(track);blurStyle_->setObjectName("blurStyleBlur");blurStyle_->setText(putgd::strings::editor::editor_window::blur());blurStyle_->setAccessibleName(putgd::strings::editor::editor_window::blur_style_blur());
  pixelateStyle_=new QToolButton(track);pixelateStyle_->setObjectName("blurStylePixelate");pixelateStyle_->setText(putgd::strings::editor::editor_window::pixelate());pixelateStyle_->setAccessibleName(putgd::strings::editor::editor_window::blur_style_pixelate());
  for(auto* button:{blurStyle_,pixelateStyle_}){button->setCheckable(true);button->setFocusPolicy(Qt::StrongFocus);group->addButton(button);track->addButton(button);}
  blurStyle_->setChecked(true);
  auto* row=new QHBoxLayout;row->setContentsMargins(0,0,0,0);row->addWidget(track);row->addStretch(1);layout->addLayout(row);
  connect(group,&QButtonGroup::buttonClicked,this,[this]{syncStyle(true);});
 }
 properties->addWidget(blurStyleRow_);
 properties->addWidget(blurRow_);
 // Step: the number the next click places, or the selected step's number.
 stepRow_=column(panel,layout);stepRow_->setObjectName("editorStep");stepLabel_=fieldLabel(putgd::strings::editor::editor_window::next_number(),stepRow_);layout->addWidget(stepLabel_);
 stepNumber_=Ui::wheelSafe<QSpinBox>(stepRow_);stepNumber_->setObjectName("stepNumber");stepNumber_->setRange(1,editor::maximumStepNumber);stepNumber_->setKeyboardTracking(false);stepNumber_->setAccessibleName(putgd::strings::editor::editor_window::next_step_number());stepLabel_->setBuddy(stepNumber_);
 {auto* row=new QHBoxLayout;row->setContentsMargins(0,0,0,0);row->addWidget(stepNumber_);row->addStretch(1);layout->addLayout(row);}
 properties->addWidget(stepRow_);
 connect(stepNumber_,&QSpinBox::valueChanged,this,[this](int value){
  if(syncingStep_||busy_)return;
  if(const auto* shape=doc_.find(canvas_->selected());shape&&shape->kind==editor::Shape::Kind::Step){auto next=*shape;next.number=value;if(doc_.replace(next)){canvas_->documentChanged();refresh();}return;}
  canvas_->setNextStepNumber(value);refresh();
 });
 textRow_=column(panel,layout);auto* fontLabel=fieldLabel(putgd::strings::editor::editor_window::font(),textRow_);layout->addWidget(fontLabel);
 font_=Ui::wheelSafe<QFontComboBox>(textRow_);fontLabel->setBuddy(font_);font_->setObjectName("textFont");font_->setAccessibleName(putgd::strings::editor::editor_window::font());font_->setCurrentFont(QFont());font_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);font_->setMinimumContentsLength(8);layout->addWidget(font_);
 layout->addWidget(fieldLabel(putgd::strings::editor::editor_window::size_in_image_pixels(),textRow_));
 // Image pixels; applied when typing finishes (Enter or leaving the field) or on each step.
 textSize_=Ui::wheelSafe<QSpinBox>(textRow_);textSize_->setObjectName("textSize");textSize_->setRange(editor::minimumFontPixels,editor::maximumFontPixels);textSize_->setValue(28);textSize_->setSuffix(QLatin1Char(' ')+putgd::strings::editor::editor_window::px_unit());
 textSize_->setKeyboardTracking(false);textSize_->setAccessibleName(putgd::strings::editor::editor_window::text_size_in_image_pixels());layout->addWidget(textSize_);
 properties->addWidget(textRow_);
 // Copy text (#1428): what recognition found, the two copies, what it reads, codes.
 copyTextRow_=column(panel,layout);copyTextRow_->setObjectName("editorCopyText");
 textState_=new QLabel(copyTextRow_);textState_->setObjectName("editorTextState");Ui::role(textState_,"body");textState_->setWordWrap(true);layout->addWidget(textState_);
 {
  // One above the other: side by side they are wider than the panel.
  auto* buttons=new QVBoxLayout;buttons->setContentsMargins(0,0,0,0);buttons->setSpacing(Ui::space(Space::xs));
  copySelection_=new QPushButton(putgd::strings::editor::editor_window::copy_selection(),copyTextRow_);copySelection_->setObjectName("editorCopySelection");copySelection_->setToolTip(putgd::strings::editor::editor_window::copy_selected_text_ctrl_c());Ui::role(copySelection_,"primary");
  copyAllText_=new QPushButton(putgd::strings::editor::editor_window::copy_all_text(),copyTextRow_);copyAllText_->setObjectName("editorCopyAllText");copyAllText_->setToolTip(putgd::strings::editor::editor_window::copy_all_recognized_text_qr());Ui::role(copyAllText_,"quiet");
  buttons->addWidget(copySelection_,0,Qt::AlignLeft);buttons->addWidget(copyAllText_,0,Qt::AlignLeft);layout->addLayout(buttons);
  connect(copySelection_,&QPushButton::clicked,this,[this]{copyRecognizedText(false);});connect(copyAllText_,&QPushButton::clicked,this,[this]{copyRecognizedText(true);});
 }
 textFeedback_=new QLabel(copyTextRow_);textFeedback_->setObjectName("editorTextFeedback");textFeedback_->setWordWrap(true);textFeedback_->hide();layout->addWidget(textFeedback_);
 textTruncated_=Ui::label(putgd::strings::editor::editor_window::the_text_was_cut_at(),"secondary",copyTextRow_);textTruncated_->setObjectName("editorTextTruncated");textTruncated_->setWordWrap(true);textTruncated_->hide();layout->addWidget(textTruncated_);
 {auto* note=Ui::label(putgd::strings::editor::editor_window::reads_the_original_image_marks(),"secondary",copyTextRow_);note->setObjectName("editorTextNote");note->setWordWrap(true);layout->addWidget(note);}
 codesTitle_=fieldLabel(putgd::strings::editor::editor_window::codes(),copyTextRow_);codesTitle_->setObjectName("editorCodesTitle");layout->addWidget(codesTitle_);
 codeList_=new QWidget(copyTextRow_);codeList_->setObjectName("editorCodes");codeLayout_=new QVBoxLayout(codeList_);codeLayout_->setContentsMargins(0,0,0,0);codeLayout_->setSpacing(Ui::space(Space::s));layout->addWidget(codeList_);
 properties->addWidget(copyTextRow_);
 // Quick redact (#1428) in the Redact tool's panel: suggestions, never a verdict.
 quickRedactRow_=column(panel,layout);quickRedactRow_->setObjectName("editorQuickRedact");
 {
  quickRedact_=new QToolButton(quickRedactRow_);quickRedact_->setObjectName("quickRedact");quickRedact_->setText(putgd::strings::editor::editor_window::quick_redact());quickRedact_->setIcon(Ui::icon("redact"));quickRedact_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  quickRedact_->setPopupMode(QToolButton::InstantPopup);quickRedact_->setAccessibleName(putgd::strings::editor::editor_window::quick_redact());quickRedact_->setToolTip(putgd::strings::editor::editor_window::add_suggested_redact_marks_by());Ui::role(quickRedact_,"quiet");
  auto* menu=new QMenu(quickRedact_);menu->setObjectName("quickRedactMenu");menu->setToolTipsVisible(true);
  for(const auto& category:editor::quickRedact::categories()){auto* action=menu->addAction(quickRedactLabel(category));action->setObjectName("quickRedact_"+category);if(category=="key")action->setToolTip(editor::quickRedact::keyShapes().join("\n"));if(category=="list")quickRedactList_=action;connect(action,&QAction::triggered,this,[this,category]{quickRedact({category});});}
  menu->addSeparator();auto* every=menu->addAction(putgd::strings::editor::editor_window::all_of_these());every->setObjectName("quickRedact_all");connect(every,&QAction::triggered,this,[this]{quickRedact(editor::quickRedact::categories());});
  // Takes back every suggestion still there (one undo step); marks you drew stay.
  menu->addSeparator();quickRedactRemove_=menu->addAction(putgd::strings::editor::editor_window::remove_suggestions());quickRedactRemove_->setObjectName("quickRedact_remove");quickRedactRemove_->setToolTip(putgd::strings::editor::editor_window::clear_quick_redact_suggestions_keeping());connect(quickRedactRemove_,&QAction::triggered,this,[this]{removeSuggestions();});
  setRedactList({},{});
  quickRedact_->setMenu(menu);
  // #2134: Not sensitive, in the editor the sensitive text check opened: saves a false-alarm report.
  falseAlarm_=new QPushButton(putgd::strings::editor::editor_window::not_sensitive(),quickRedactRow_);falseAlarm_->setObjectName("editorFalseAlarm");Ui::role(falseAlarm_,"quiet");falseAlarm_->setAutoDefault(false);
  falseAlarm_->setToolTip(putgd::strings::editor::editor_window::save_a_report_diagnostics_that());falseAlarm_->setAccessibleDescription(falseAlarm_->toolTip());falseAlarm_->hide();
  connect(falseAlarm_,&QPushButton::clicked,this,[this]{if(falseAlarmState_!="saving"&&falseAlarmState_!="saved")emit falseAlarmRequested();});
  // Side by side where the pane has room for both; stacked otherwise (placeDocument), so neither label clips.
  auto* row=new QBoxLayout(QBoxLayout::LeftToRight);row->setContentsMargins(0,0,0,0);row->addWidget(quickRedact_,0,Qt::AlignLeft);row->addWidget(falseAlarm_,0,Qt::AlignLeft);row->addStretch(1);layout->addLayout(row);quickRedactButtons_=row;
  auto* caution=Ui::label(putgd::strings::editor::editor_window::check_the_image_before_uploading(),"secondary",quickRedactRow_);caution->setObjectName("quickRedactCaution");caution->setWordWrap(true);layout->addWidget(caution);
  quickRedactResult_=new QLabel(quickRedactRow_);quickRedactResult_->setObjectName("quickRedactResult");quickRedactResult_->setWordWrap(true);Ui::role(quickRedactResult_,"body");quickRedactResult_->hide();layout->addWidget(quickRedactResult_);
  falseAlarmResult_=Ui::label({},"secondary",quickRedactRow_);falseAlarmResult_->setObjectName("editorFalseAlarmResult");falseAlarmResult_->setWordWrap(true);falseAlarmResult_->hide();layout->addWidget(falseAlarmResult_);
 }
 properties->addWidget(quickRedactRow_);
 connect(text_,&EditorTextRecognition::changed,this,[this]{canvas_->update();refresh();});
 connect(canvas_,&editor::EditorCanvas::textSelectionChanged,this,[this]{refresh();});
 connect(canvas_,&editor::EditorCanvas::textCopyRequested,this,[this]{copyRecognizedText(false);});
 // #1893: Style: on or off for this image, the look and the padding. Backdrop colours, corners and
 // shadow come from Settings → Capture → Capture style (Saved look) or a preset.
 styleRow_=column(panel,layout);styleRow_->setObjectName("editorStyle");
 {
  styleEnabled_=new QCheckBox(putgd::strings::editor::editor_window::style_image(),styleRow_);styleEnabled_->setObjectName("editorStyleEnabled");styleEnabled_->setAccessibleDescription(putgd::strings::editor::editor_window::add_a_backdrop_padding_rounded());layout->addWidget(styleEnabled_);
  auto* lookLabel=fieldLabel(putgd::strings::editor::editor_window::look(),styleRow_);layout->addWidget(lookLabel);
  styleLook_=Ui::choiceBox(styleRow_);lookLabel->setBuddy(styleLook_);styleLook_->setObjectName("editorStyleLook");styleLook_->setAccessibleName(putgd::strings::editor::editor_window::style_look());
  for(const auto& preset:CaptureStyle::presets())styleLook_->addItem(preset.label,preset.id);
  layout->addWidget(styleLook_);
  layout->addWidget(fieldLabel(putgd::strings::editor::editor_window::padding(),styleRow_));
  auto* track=new Ui::SegmentTrack(styleRow_);track->setObjectName("editorStylePaddingTrack");track->setAccessibleName(putgd::strings::editor::editor_window::style_padding());auto* group=new QButtonGroup(this);group->setExclusive(true);
  const QStringList labels{putgd::strings::editor::editor_window::small(),putgd::strings::editor::editor_window::medium(),putgd::strings::editor::editor_window::large()};
  for(int index=0;index<3;++index){auto* button=new QToolButton(track);static const char* const paddingIds[]{"Small","Medium","Large"};button->setObjectName(QStringLiteral("editorStylePadding")+QLatin1String(paddingIds[index]));button->setText(labels[index]);button->setAccessibleName(index==0?putgd::strings::editor::editor_window::padding_small():index==1?putgd::strings::editor::editor_window::padding_medium():putgd::strings::editor::editor_window::padding_large());button->setCheckable(true);button->setFocusPolicy(Qt::StrongFocus);group->addButton(button,index);track->addButton(button);stylePadding_[index]=button;}
  auto* row=new QHBoxLayout;row->setContentsMargins(0,0,0,0);row->addWidget(track);row->addStretch(1);layout->addLayout(row);
  styleSize_=Ui::label({},"secondary",styleRow_);styleSize_->setObjectName("editorStyleSize");styleSize_->setWordWrap(true);layout->addWidget(styleSize_);
  connect(styleEnabled_,&QCheckBox::toggled,this,[this](bool on){if(!syncingStyle_)changeCaptureStyle([on](CaptureStyle& style){style.enabled=on;});});
  connect(styleLook_,&QComboBox::activated,this,[this](int index){
   if(syncingStyle_)return;const auto id=styleLook_->itemData(index).toString();
   changeCaptureStyle([this,id](CaptureStyle& style){const auto padding=style.padding;style=id=="saved"?savedStyle_:CaptureStyle::preset(id);style.enabled=true;if(id!="saved"&&id!="clear")style.padding=padding;});
  });
  connect(group,&QButtonGroup::idClicked,this,[this](int index){if(!syncingStyle_)changeCaptureStyle([index](CaptureStyle& style){style.padding=CaptureStyle::paddingNames().value(index);style.enabled=true;});});
 }
 properties->addWidget(styleRow_);
 cropRow_=new QWidget(panel);auto* cropButtons=new QHBoxLayout(cropRow_);cropButtons->setContentsMargins(0,0,0,0);cropButtons->setSpacing(Ui::space(Space::s));
 auto* applyCrop=new QPushButton(putgd::strings::editor::editor_window::apply_crop(),cropRow_);applyCrop->setObjectName("applyCrop");applyCrop->setToolTip(putgd::strings::editor::editor_window::apply_crop_enter());Ui::role(applyCrop,"primary");cropButtons->addWidget(applyCrop);
 auto* cancelCrop=new QPushButton(putgd::strings::editor::editor_window::cancel_crop(),cropRow_);cancelCrop->setObjectName("cancelCrop");cancelCrop->setToolTip(putgd::strings::editor::editor_window::cancel_crop_esc());Ui::role(cancelCrop,"quiet");cropButtons->addWidget(cancelCrop);
 // Position and size of the selected mark or the pending crop, in image
 // pixels; each committed value is one undoable step.
 geometryRow_=column(panel,layout);geometryRow_->setObjectName("editorGeometry");
 geometryDisclosure_=new QToolButton(geometryRow_);geometryDisclosure_->setObjectName("editorGeometryDisclosure");geometryDisclosure_->setProperty("uiFlush",true);geometryDisclosure_->setText(putgd::strings::editor::editor_window::position_size());Ui::disclosure(geometryDisclosure_);layout->addWidget(geometryDisclosure_,0,Qt::AlignLeft);
 geometryTitle_=fieldLabel(putgd::strings::editor::editor_window::crop_area(),geometryRow_);layout->addWidget(geometryTitle_);
 geometryFields_=new QWidget(geometryRow_);geometryFields_->setObjectName("editorGeometryFields");
 auto* fields=new QGridLayout(geometryFields_);fields->setContentsMargins(0,0,0,0);fields->setHorizontalSpacing(Ui::space(Space::s));fields->setVerticalSpacing(Ui::space(Space::s));
 const char* names[4]={"geometryX","geometryY","geometryWidth","geometryHeight"};
 for(int i=0;i<4;++i){
  geometryLabels_[i]=fieldLabel({},geometryFields_);
  auto* box=Ui::wheelSafe<QSpinBox>(geometryFields_);box->setObjectName(names[i]);box->setSuffix(QLatin1Char(' ')+putgd::strings::editor::editor_window::px_unit());box->setKeyboardTracking(false);box->setMinimumWidth(Ui::scaled(64));
  geometryLabels_[i]->setBuddy(box);geometry_[i]=box;
  fields->addWidget(geometryLabels_[i],(i/2)*2,i%2);fields->addWidget(box,(i/2)*2+1,i%2);
  connect(box,&QSpinBox::valueChanged,this,&EditorWindow::applyGeometry);
 }
 layout->addWidget(geometryFields_);properties->addWidget(geometryRow_);properties->addWidget(cropRow_);
 connect(geometryDisclosure_,&QToolButton::toggled,this,[this]{syncGeometry();});
 remove_=new QPushButton(heading);remove_->setObjectName("removeMark");remove_->setAccessibleName(putgd::strings::editor::editor_window::remove_mark());remove_->setProperty("uiDensity","compact");remove_->setIcon(Ui::icon("remove"));remove_->setProperty("uiIconBase",QSize(20,20));remove_->setIconSize(QSize(Ui::scaled(20),Ui::scaled(20)));remove_->setFixedSize(Ui::scaled(28),Ui::scaled(28));remove_->setToolTip(putgd::strings::editor::editor_window::remove_selected_mark());Ui::role(remove_,"quiet");remove_->installEventFilter(this);titleRow->addWidget(remove_,0,Qt::AlignTop);
 auto* keyboardHelp=new QToolButton(panel);keyboardHelp->setObjectName("editorKeyboardHelp");keyboardHelp->setProperty("uiFlush",true);keyboardHelp->setText(putgd::strings::editor::editor_window::keyboard_help());keyboardHelp->setAccessibleName(putgd::strings::editor::editor_window::keyboard_help());Ui::disclosure(keyboardHelp);properties->addWidget(keyboardHelp,0,Qt::AlignLeft);
 auto* keyboardText=new KeyboardHelp(panel);keyboardText->setObjectName("editorKeyboardHelpText");
 const QList<QPair<QString,QString>> shortcuts{{putgd::strings::editor::editor_window::key_brackets(),putgd::strings::editor::editor_window::cycle_marks()},{putgd::strings::editor::editor_window::arrows(),putgd::strings::editor::editor_window::move()},{putgd::strings::editor::editor_window::key_shift_arrows(),putgd::strings::editor::editor_window::resize()},{putgd::strings::editor::editor_window::key_ctrl_arrows(),putgd::strings::editor::editor_window::move_10_px()},{putgd::strings::editor::editor_window::key_ctrl_shift_arrows(),putgd::strings::editor::editor_window::resize_10_px()},{putgd::strings::editor::editor_window::key_alt_arrows(),putgd::strings::editor::editor_window::pan_canvas()},{putgd::strings::editor::editor_window::key_alt_shift_arrows(),putgd::strings::editor::editor_window::pan_canvas_farther()},{putgd::strings::editor::editor_window::tab(),putgd::strings::editor::editor_window::focus_properties()},{putgd::strings::editor::editor_window::delete_key(),putgd::strings::editor::editor_window::remove_mark()},{putgd::strings::editor::editor_window::escape(),putgd::strings::editor::editor_window::deselect()},{putgd::strings::editor::editor_window::insert(),putgd::strings::editor::editor_window::place_mark()},{putgd::strings::editor::editor_window::key_shift_drag(),putgd::strings::editor::editor_window::square_circle_45_line()},{putgd::strings::editor::editor_window::key_ctrl_z(),putgd::strings::editor::editor_window::shortcut_undo()},{putgd::strings::editor::editor_window::key_ctrl_shift_z(),putgd::strings::editor::editor_window::shortcut_redo()},{putgd::strings::editor::editor_window::key_ctrl_shift_c(),putgd::strings::editor::editor_window::copy_image()}};
 QStringList keyboardSummary;
 for(const auto& [keys,description]:shortcuts){auto* key=new QLabel(keys,keyboardText);Ui::setMono(key);Ui::role(key,"secondary");auto* meaning=new QLabel(description,keyboardText);meaning->setWordWrap(true);Ui::role(meaning,"secondary");keyboardText->addShortcut(key,meaning);keyboardSummary.append(keys+": "+description);}
 keyboardText->setAccessibleName(putgd::strings::editor::editor_window::keyboard_help());keyboardText->setProperty("text",keyboardSummary.join('\n'));keyboardText->hide();properties->addWidget(keyboardText);
 connect(keyboardHelp,&QToolButton::toggled,this,[this,keyboardHelp,keyboardText](bool open){keyboardText->setVisible(open);if(open)QTimer::singleShot(0,this,[this,keyboardHelp,keyboardText]{if(!keyboardText->isHidden())propertiesScroll_->verticalScrollBar()->setValue(keyboardHelp->mapTo(propertiesScroll_->widget(),QPoint()).y()-Ui::space(Ui::Space::m));});});
 for(auto* control:panel->findChildren<QWidget*>())if(qobject_cast<QPushButton*>(control)||qobject_cast<QComboBox*>(control)||qobject_cast<QSpinBox*>(control)||(qobject_cast<QToolButton*>(control)&&!dynamic_cast<Swatch*>(control))){control->setProperty("uiDensity","compact");if(qobject_cast<QSpinBox*>(control))control->setMinimumHeight(32);control->style()->unpolish(control);control->style()->polish(control);}
 properties->addStretch(1);
 root->addWidget(splitter_,1);

 // The summary shares the action row; save feedback overlays the canvas.
 auto* footer=new Ui::Surface("bg",Qt::TopEdge,this);footer->setObjectName("editorFooter");footer->setMinimumHeight(Ui::scaled(56));
 footerGrid_=new QGridLayout(footer);footerGrid_->setContentsMargins(Ui::space(Space::l),Ui::space(Space::s),Ui::space(Space::l),Ui::space(Space::s));footerGrid_->setHorizontalSpacing(Ui::space(Space::s));footerGrid_->setVerticalSpacing(Ui::space(Space::xs));footerGrid_->setColumnStretch(0,1);
 auto* document=new QWidget(footer);document->setObjectName("editorDocument");document->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);document_=document;
 auto* documentLayout=new QHBoxLayout(document);documentLayout->setContentsMargins(0,0,0,0);documentLayout->setSpacing(0);
 documentInfo_=new QLabel(document);documentInfo_->setObjectName("editorDocumentInfo");Ui::role(documentInfo_,"meta");documentLayout->addWidget(documentInfo_);documentLayout->addSpacing(Ui::space(Space::l));footerGrid_->addWidget(document,2,0);
 auto* warning=new Ui::Banner(Ui::Banner::Tone::Warning,{},footer);notice_=warning;notice_->setObjectName("editorPreparationFailure");auto* noticeContent=new QWidget(notice_);warning->setContentWidget(noticeContent);
 auto* noticeLayout=new QGridLayout(noticeContent);noticeLayout->setContentsMargins(0,0,0,0);noticeLayout->setSpacing(Ui::space(Space::s));
 noticeText_=new QLabel(notice_);noticeText_->setObjectName("editorPreparationReason");noticeText_->setTextFormat(Qt::PlainText);noticeText_->setWordWrap(true);Ui::role(noticeText_,"secondary");noticeLayout->addWidget(noticeText_,0,0,1,4);noticeLayout->setColumnStretch(3,1);
 // A destination that refused the image: Upload to one that takes it, first.
 uploadInstead_=new QPushButton(notice_);uploadInstead_->setObjectName("editorUploadInstead");uploadInstead_->hide();noticeLayout->addWidget(uploadInstead_,1,0);
 keepEditing_=new QPushButton(putgd::strings::editor::editor_window::keep_editing(),notice_);keepEditing_->setObjectName("keepEditing");noticeLayout->addWidget(keepEditing_,1,1);
 saveInstead_=new QPushButton(putgd::strings::editor::editor_window::save_a_copy(),notice_);saveInstead_->setObjectName("saveCopyInstead");saveInstead_->setToolTip(putgd::strings::editor::editor_window::save_edited_image_to_a());noticeLayout->addWidget(saveInstead_,1,2);
 notice_->hide();footerGrid_->addWidget(notice_,0,0,1,5);
 // Elision keeps the actions reachable; keyboard activation reveals the name.
 destination_=new Ui::ElidedLabel(document);destination_->setElideMode(Qt::ElideRight);destination_->setRevealable(true);destination_->setObjectName("editorDestination");destination_->setTextFormat(Qt::PlainText);Ui::role(destination_,"meta");
 destination_->setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);destination_->setFocusPolicy(Qt::StrongFocus);destination_->hide();documentLayout->addWidget(destination_);
 documentLayout->addStretch();
 auto* uploadGroup=new QWidget(footer);uploadGroup->setObjectName("editorUploadGroup");auto* uploadRow=new QHBoxLayout(uploadGroup);uploadRow->setContentsMargins(Ui::space(Space::l)-Ui::space(Space::s),0,0,0);uploadRow->setSpacing(Ui::space(Space::s));
 sharingMode_=new QLabel(uploadGroup);sharingMode_->setObjectName("editorSharingMode");sharingMode_->setTextFormat(Qt::PlainText);Ui::role(sharingMode_,"body");sharingMode_->setSizePolicy(QSizePolicy::Minimum,QSizePolicy::Preferred);sharingMode_->hide();uploadRow->addWidget(sharingMode_);
 // Where Upload goes, offered when the image won't fit the capture's destination and another saved one takes it.
 destinationChoice_=Ui::choiceBox(uploadGroup);destinationChoice_->setObjectName("editorDestinationChoice");destinationChoice_->setAccessibleName(putgd::strings::editor::editor_window::upload_to());destinationChoice_->setAccessibleDescription(putgd::strings::editor::editor_window::upload_to());destinationChoice_->setSizeAdjustPolicy(QComboBox::AdjustToContents);destinationChoice_->hide();uploadRow->addWidget(destinationChoice_);
 connect(destinationChoice_,qOverload<int>(&QComboBox::activated),this,[this](int index){if(index<0)return;QString refusal;if(!chooseDestination(destinationChoice_->itemData(index).toString(),&refusal))refreshUploadChoice();});
 // Saving locally never hides the separate upload destination.
 saveFeedback_=new Ui::Banner(Ui::Banner::Tone::Info,{},canvasViewport_);saveFeedback_->setObjectName("editorSaveFeedback");saveFeedback_->hide();saveFeedback_->installEventFilter(this);
 saveFeedbackTimer_=new QTimer(this);saveFeedbackTimer_->setObjectName("editorSaveFeedbackTimer");saveFeedbackTimer_->setSingleShot(true);
 connect(saveFeedbackTimer_,&QTimer::timeout,this,[this]{
  if(!saveFeedbackVisible_||lastSave_.value("status")!="saved"||(!lastShowInFolder_.isEmpty()&&!lastShowInFolder_.value("opened").toBool()))return;
  auto* focus=QApplication::focusWidget();bool hovered=saveFeedback_->underMouse();for(auto* child:saveFeedback_->findChildren<QWidget*>())hovered=hovered||child->underMouse();
  if(hovered||(focus&&(focus==saveFeedback_||saveFeedback_->isAncestorOf(focus)))){saveFeedbackTimer_->start(500);return;}
  dismissSavedCopy();
 });
 auto* feedbackContent=new QWidget(saveFeedback_);saveFeedback_->setContentWidget(feedbackContent);
 auto* feedback=new QGridLayout(feedbackContent);feedback->setContentsMargins(0,0,0,0);feedback->setSpacing(Ui::space(Space::s));feedback->setColumnStretch(0,1);
 auto* result=new QWidget(saveFeedback_);result->setObjectName("editorSaveResult");auto* resultRow=new QHBoxLayout(result);resultRow->setContentsMargins(0,0,0,0);resultRow->setSpacing(Ui::space(Space::s));
 auto* actions=new QWidget(saveFeedback_);actions->setObjectName("editorSaveActions");auto* recoveryRow=new QHBoxLayout(actions);recoveryRow->setContentsMargins(0,0,0,0);recoveryRow->setSpacing(Ui::space(Space::s));
 savedLabel_=new Ui::ElidedLabel(saveFeedback_);savedLabel_->setObjectName("editorSaved");savedLabel_->setTextFormat(Qt::PlainText);savedLabel_->setElideMode(Qt::ElideRight);savedLabel_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);savedLabel_->setContextMenuPolicy(Qt::ActionsContextMenu);savedLabel_->hide();resultRow->addWidget(savedLabel_,1);
 saveTarget_=new Ui::ElidedLabel(saveFeedback_);saveTarget_->setObjectName("editorSaveTarget");saveTarget_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);saveTarget_->setTextFormat(Qt::PlainText);saveTarget_->setElideMode(Qt::ElideMiddle);Ui::role(saveTarget_,"secondary");saveTarget_->hide();resultRow->addWidget(saveTarget_,1);
 saveError_=new Ui::ElidedLabel(saveFeedback_);saveError_->setObjectName("editorSaveError");saveError_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);saveError_->setTextFormat(Qt::PlainText);saveError_->setElideMode(Qt::ElideRight);saveError_->setRevealActionName(putgd::strings::editor::editor_window::save_failure_details());saveError_->setRevealTitle(putgd::strings::editor::editor_window::save_to());Ui::role(saveError_,"body");saveError_->hide();resultRow->insertWidget(0,saveError_,2);
 // Details leads the actions group in every result, never ahead of the message.
 auto* details=Ui::toolButton(putgd::strings::editor::editor_window::details(),{},"quiet",saveFeedback_);details->setObjectName("editorSaveDetails");recoveryRow->insertWidget(0,details);connect(details,&QToolButton::clicked,this,[this]{if(auto* popup=saveError_->fullTextPopup();popup&&popup->isVisible())popup->close();else saveError_->reveal();});
 auto* copyPath=new QAction(putgd::strings::editor::editor_window::copy_full_path(),savedLabel_);savedLabel_->addAction(copyPath);connect(copyPath,&QAction::triggered,this,&EditorWindow::copySavedPath);
 showFolder_=new QPushButton(putgd::strings::editor::editor_window::show_in_folder(),saveFeedback_);showFolder_->setObjectName("showSavedCopy");showFolder_->hide();Ui::role(showFolder_,"quiet");recoveryRow->addWidget(showFolder_);
 copyPath_=new QPushButton(putgd::strings::editor::editor_window::copy_path(),saveFeedback_);copyPath_->setObjectName("copySavedPath");copyPath_->setToolTip(putgd::strings::editor::editor_window::copy_full_file_path());copyPath_->hide();Ui::role(copyPath_,"quiet");recoveryRow->addWidget(copyPath_);
 savedMore_=Ui::toolButton({}, {},"quiet",saveFeedback_);savedMore_->setIcon(Ui::chromeIcon("more"));savedMore_->setObjectName("editorSavedMore");savedMore_->setAccessibleName(putgd::strings::editor::editor_window::saved_copy_actions());savedMore_->setToolTip(putgd::strings::editor::editor_window::saved_copy_actions());savedMore_->setPopupMode(QToolButton::InstantPopup);savedMore_->hide();recoveryRow->addWidget(savedMore_);
 auto* savedMenu=new QMenu(savedMore_);savedMore_->setMenu(savedMenu);
 auto* showSaved=savedMenu->addAction(putgd::strings::editor::editor_window::show_in_folder());showSaved->setObjectName("showSavedCopyMenu");connect(showSaved,&QAction::triggered,this,&EditorWindow::showSavedCopy);
 auto* copySaved=savedMenu->addAction(putgd::strings::editor::editor_window::copy_path());copySaved->setObjectName("copySavedPathMenu");connect(copySaved,&QAction::triggered,this,&EditorWindow::copySavedPath);
 chooseAnother_=new QPushButton(putgd::strings::editor::editor_window::choose_another_location(),saveFeedback_);chooseAnother_->setObjectName("chooseAnotherLocation");chooseAnother_->hide();Ui::role(chooseAnother_,"quiet");recoveryRow->addWidget(chooseAnother_);
 saveFeedback_->setDismissible(true,putgd::strings::editor::editor_window::dismiss_save_feedback());auto* dismiss=saveFeedback_->dismissButton();dismiss->setFocusPolicy(Qt::StrongFocus);dismiss->setObjectName("dismissEditorSavedCopy");connect(dismiss,&QToolButton::clicked,this,&EditorWindow::dismissSavedCopy);setTabOrder(showFolder_,copyPath_);setTabOrder(copyPath_,dismiss);setTabOrder(chooseAnother_,dismiss);
 setTabOrder(savedMore_,dismiss);
 for(auto* button:saveFeedback_->findChildren<QAbstractButton*>()){button->setProperty("uiDensity","compact");button->style()->unpolish(button);button->style()->polish(button);}
 folderError_=new Ui::ElidedLabel(saveFeedback_);folderError_->setText(putgd::strings::editor::editor_window::couldnt_open_the_folder_select());folderError_->setObjectName("editorFolderError");folderError_->setTextFormat(Qt::PlainText);Ui::role(folderError_,"body");folderError_->hide();resultRow->addWidget(folderError_,1);feedback->addWidget(result,0,0);feedback->addWidget(actions,0,1);

 message_=new QLabel(result);message_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);message_->hide();resultRow->insertWidget(0,message_,1);
 // Copy image: the same sanitized PNG as Upload and Save a copy, on the
 // clipboard; nothing uploads and History gains nothing.
 copyImage_=new QPushButton(putgd::strings::editor::editor_window::copy_image(),footer);copyImage_->setObjectName("editorCopyImage");copyImage_->setIcon(Ui::icon("copy"));copyImage_->setProperty("uiIconBase",QSize(20,20));copyImage_->setIconSize(QSize(Ui::scaled(20),Ui::scaled(20)));Ui::role(copyImage_,"quiet");copyImage_->setToolTip(putgd::strings::editor::editor_window::copy_edited_image_to_clipboard());copyImage_->setAccessibleDescription(copyImage_->toolTip());
 save_=new QPushButton(putgd::strings::editor::editor_window::save_a_copy(),footer);save_->setObjectName("editorSaveCopy");save_->setIcon(Ui::icon("save"));save_->setProperty("uiIconBase",QSize(20,20));save_->setIconSize(QSize(Ui::scaled(20),Ui::scaled(20)));save_->setToolTip(putgd::strings::editor::editor_window::save_edited_image_to_a());footerGrid_->addWidget(copyImage_,2,1);footerGrid_->addWidget(save_,2,2);
 cancel_=new QPushButton(putgd::strings::editor::editor_window::cancel(),footer);cancel_->setObjectName("editorCancel");cancel_->setProperty("editedLabel",false);Ui::role(cancel_,"quiet");footerGrid_->addWidget(cancel_,2,3);
 // #2079: Encrypt, beside Upload: this upload only, starting from the destination's Encrypted links setting.
 encrypt_=new QPushButton(putgd::strings::editor::editor_window::encrypt(),uploadGroup);encrypt_->setObjectName("editorEncrypt");encrypt_->setCheckable(true);encrypt_->setIcon(Ui::icon("lock"));encrypt_->setProperty("uiIconBase",QSize(20,20));encrypt_->setIconSize(QSize(Ui::scaled(20),Ui::scaled(20)));Ui::role(encrypt_,"quiet");encrypt_->setAutoDefault(false);encrypt_->hide();uploadRow->addWidget(encrypt_);
 // #2118: where encrypting isn't available, Encrypt stays clickable and a click shows why and what to
 // do in the feedback line instead of turning on; a disabled button would say nothing.
 connect(encrypt_,&QPushButton::toggled,this,[this](bool on){
  if(on&&!encryptAvailable_){{const QSignalBlocker block(encrypt_);encrypt_->setChecked(false);}showEncryptReason();return;}
  describeEncrypt();refreshUploadRefusal();refreshUploadChoice();emit encryptToggled(on);});
 upload_=new QPushButton(putgd::strings::editor::editor_window::upload(),uploadGroup);upload_->setObjectName("editorUpload");upload_->setIcon(Ui::icon("upload"));upload_->setProperty("uiIconBase",QSize(20,20));upload_->setIconSize(QSize(Ui::scaled(20),Ui::scaled(20)));Ui::role(upload_,"primary");upload_->setAccessibleName(putgd::strings::editor::editor_window::upload());upload_->setToolTip(putgd::strings::editor::editor_window::upload_edited_image_ctrl_enter());upload_->setAccessibleDescription(upload_->toolTip());upload_->setAutoDefault(false);uploadRow->addWidget(upload_);footerGrid_->addWidget(uploadGroup,2,4);
 root->addWidget(footer);

 connect(tools_,&QButtonGroup::idClicked,this,[this](int id){selectTool(Tool(id));});
 connect(canvas_,&editor::EditorCanvas::toolRequested,this,[this](Tool tool){if(auto* button=toolButtons_.value(int(tool)))button->setChecked(true);refresh();});
 connect(canvas_,&editor::EditorCanvas::changed,this,&EditorWindow::refresh);
 connect(canvas_,&editor::EditorCanvas::viewChanged,this,&EditorWindow::refresh);
 connect(canvas_,&editor::EditorCanvas::selectionChanged,this,[this]{
  // A selected annotation shows, and is edited by, its own style controls.
  if(const auto* shape=doc_.find(canvas_->selected())){
   if(shape->kind==editor::Shape::Kind::Highlight)highlightColor_=shape->color;else if(shape->kind!=editor::Shape::Kind::Redact&&shape->kind!=editor::Shape::Kind::Blur)annotationColor_=shape->color;
   width_->blockSignals(true);textSize_->blockSignals(true);font_->blockSignals(true);strength_->blockSignals(true);
   showWidth(shape->width);textSize_->setValue(shape->fontPixels);strength_->setValue(shape->strength);strengthValue_->setValue(shape->strength);
   if(shape->kind==editor::Shape::Kind::Blur)(shape->pixelate?pixelateStyle_:blurStyle_)->setChecked(true);
   if(shape->kind==editor::Shape::Kind::Step)stepPixels_=shape->rect.width();
   if(shape->kind==editor::Shape::Kind::Text)font_->setCurrentFont(shape->fontFamily.isEmpty()?QFont():QFont(shape->fontFamily));
   width_->blockSignals(false);textSize_->blockSignals(false);font_->blockSignals(false);strength_->blockSignals(false);
   syncStyle(false);return;
  }
  if(!annotationDefaults_.isEmpty()){restoreDrawingStyle();syncStyle(false);}
  else refresh();
 });
 // Only a change to a style control edits the selected shape.
 connect(width_,&QComboBox::currentIndexChanged,this,[this]{syncStyle(true);});
 connect(textSize_,&QSpinBox::valueChanged,this,[this]{syncStyle(true);});
 connect(font_,&QFontComboBox::currentFontChanged,this,[this]{syncStyle(true);});
 connect(strength_,&QSlider::sliderReleased,this,[this]{syncStyle(true);});
 connect(strength_,&QSlider::valueChanged,this,[this]{if(!strength_->isSliderDown())syncStyle(true);});
 connect(applyCrop,&QPushButton::clicked,this,[this]{canvas_->applyCrop();});
 connect(remove_,&QPushButton::clicked,this,[this]{if(!busy_&&canvas_->removeSelected())canvas_->setFocus();});
 connect(place_,&QPushButton::clicked,this,[this]{if(!busy_)canvas_->placeMark();});
 connect(showFolder_,&QPushButton::clicked,this,&EditorWindow::showSavedCopy);
 connect(copyPath_,&QPushButton::clicked,this,&EditorWindow::copySavedPath);
 connect(chooseAnother_,&QPushButton::clicked,this,&EditorWindow::saveCopy);
 connect(keepEditing_,&QPushButton::clicked,this,[this]{setNotice({});canvas_->setFocus();});
 // The destination the button names, never another.
 connect(uploadInstead_,&QPushButton::clicked,this,[this]{
  if(insteadProfile_.isEmpty())return;
  QString refusal;if(chooseDestination(insteadProfile_,&refusal))emit uploadRequested();});
 connect(saveInstead_,&QPushButton::clicked,this,&EditorWindow::saveCopy);
 connect(cancelCrop,&QPushButton::clicked,this,[this]{canvas_->cancelCrop();});
 auto undo=[this]{if(busy_||canvas_->editingText())return;if(doc_.undo()){canvas_->documentChanged();refresh();}};
 auto redo=[this]{if(busy_||canvas_->editingText())return;if(doc_.redo()){canvas_->documentChanged();refresh();}};
 connect(undo_,&QToolButton::clicked,this,undo);connect(redo_,&QToolButton::clicked,this,redo);
 // Platform bindings and explicit aliases can coincide; identical QShortcuts
 // would be ambiguous and neither would fire, so register each key once.
 QList<QKeySequence> bound;
 auto bind=[this,&bound](QList<QKeySequence> keys,auto slot){
  for(const auto& key:keys){if(key.isEmpty()||bound.contains(key))continue;bound.append(key);auto* shortcut=new QShortcut(key,this);shortcut->setContext(Qt::WindowShortcut);connect(shortcut,&QShortcut::activated,this,slot);}
 };
 auto standard=[](QKeySequence::StandardKey key,QList<QKeySequence> extra={}){return QKeySequence::keyBindings(key)+extra;};
 bind(standard(QKeySequence::Undo,{QKeySequence("Ctrl+Z")}),undo);bind(standard(QKeySequence::Redo,{QKeySequence("Ctrl+Shift+Z"),QKeySequence("Ctrl+Y")}),redo);
 bind(standard(QKeySequence::Save),[this]{if(!busy_)saveCopy();});
 // Upload is never plain Enter, which completes text entry and crops.
 auto submit=[this]{if(busy_||savingCopy_||copying_||!outputEnabled_)return;finishPendingEdits();emit uploadRequested();};
 bind({QKeySequence("Ctrl+Return"),QKeySequence("Ctrl+Enter")},submit);
 connect(upload_,&QPushButton::clicked,this,submit);
 connect(save_,&QPushButton::clicked,this,&EditorWindow::saveCopy);
 connect(copyImage_,&QPushButton::clicked,this,&EditorWindow::requestCopy);
 bind({QKeySequence("Ctrl+Shift+C")},[this]{requestCopy();});
 connect(chooser_,&FileDialog::stateChanged,this,[this]{if(auto* dialog=chooser_->fallbackDialog())dialog->setDefaultSuffix("png");});
 connect(cancel_,&QPushButton::clicked,this,&EditorWindow::requestCancel);

 resize(initialSize(doc_.size(),screen()?screen()->availableGeometry().size():QSize(1280,800)));Ui::fitToScreen(this);
 selectTool(Tool::Redact);
}

QSize EditorWindow::initialSize(const QSize& image,const QSize& available){
 // Prefer at least 900x620, but never exceed 90% of a smaller screen.
 const QSize wanted(image.width()+64,image.height()+150);
 const int maximumWidth=std::max(320,int(available.width()*0.9)),maximumHeight=std::max(240,int(available.height()*0.9));
 return {std::min(std::max(wanted.width(),900),maximumWidth),std::min(std::max(wanted.height(),620),maximumHeight)};
}

void EditorWindow::setSavedStyle(const CaptureStyle& style){
 savedStyle_=style;
 const int saved=styleLook_->findData("saved");
 // The look from Settings joins the list when it is not a preset.
 if(style.presetId()=="custom"){if(saved<0)styleLook_->addItem(putgd::strings::editor::editor_window::saved_look(),"saved");}
 else if(saved>=0)styleLook_->removeItem(saved);
 syncCaptureStyle();
}
void EditorWindow::changeCaptureStyle(const std::function<void(CaptureStyle&)>& change){
 if(busy_)return;
 auto style=doc_.captureStyle();change(style);
 if(doc_.setCaptureStyle(style))documentEdited();else syncCaptureStyle();
}
void EditorWindow::syncCaptureStyle(){
 const auto& style=doc_.captureStyle();
 syncingStyle_=true;
 styleEnabled_->setChecked(style.enabled);
 auto id=style.presetId();if(id=="custom"&&style.sameLook(savedStyle_))id="saved";
 // Padding has its own buttons here, so another size keeps the look's name (#2887).
 const auto matches=[&style](CaptureStyle look){look.padding=style.padding;return look.sameLook(style);};
 for(const auto& preset:CaptureStyle::presets())if(id=="custom"&&matches(preset.style))id=preset.id;
 if(id=="custom"&&matches(savedStyle_))id="saved";
 // A look that is neither a preset nor the saved one (an agent's own) shows no choice.
 styleLook_->setCurrentIndex(styleLook_->findData(id));
 const int padding=CaptureStyle::paddingNames().indexOf(style.padding);
 for(int index=0;index<3;++index)stylePadding_[index]->setChecked(index==padding);
 syncingStyle_=false;
 for(auto* control:std::initializer_list<QWidget*>{styleEnabled_,styleLook_,stylePadding_[0],stylePadding_[1],stylePadding_[2]})control->setEnabled(!busy_);
 const auto geometry=doc_.styleGeometry();const auto crop=doc_.crop().size();
 if(!style.enabled)styleSize_->setText(putgd::strings::editor::editor_window::off_the_image_is_saved());
 else if(!geometry.valid())styleSize_->setText(putgd::strings::editor::editor_window::too_large_to_style_the());
 else{
  auto text=putgd::strings::editor::editor_window::width_height_px_becomes_width(crop.width(), crop.height(), geometry.canvas.width(), geometry.canvas.height());
  if(style.backdrop=="picture"&&doc_.stylePicture().isNull())text=putgd::strings::editor::editor_window::size_backdrop_unreadable(text);
  styleSize_->setText(text);
 }
}
void EditorWindow::showWidth(int pixels){
 if(width_->findData(pixels)<0)width_->addItem(QString::number(pixels)+" "+strings::editor::editor_window::px_unit(),pixels);
 width_->setCurrentIndex(width_->findData(pixels));
}
void EditorWindow::selectTool(Tool tool){
 if(auto* button=toolButtons_.value(int(tool)))button->setChecked(true);
 canvas_->setTool(tool);
 restoreDrawingStyle();
 syncStyle(false);refresh();canvas_->setFocus();
}
void EditorWindow::restoreDrawingStyle(){
 const auto tool=canvas_->tool();
 const auto key=tool==Tool::Highlight?QStringLiteral("highlighter"):toolNames.value(int(tool));
 if(!canvas_->selected()&&!annotationDefaults_.isEmpty()&&annotationDefaults::tools.contains(key)){
  const auto fields=annotationDefaults_.value(key).toObject();
  const auto size=fields["size"].toInt(annotationDefaults::initialSize(key,false));
  editor::ToolStyle style;
  style.color=QColor(fields["color"].toString(annotationDefaults::initialColor(key)));
  style.fontFamily=fields["font"].toString();
  style.pixelate=fields["pixelate"].toBool();
  if(tool==Tool::Text)style.fontPixels=size;
  else if(tool==Tool::Blur)style.strength=size;
  else if(tool==Tool::Step)style.stepPixels=size;
  else style.width=size;
  style=sessionStyles_.value(int(tool),style);
  const QSignalBlocker width(width_),text(textSize_),font(font_),radius(strength_),value(strengthValue_);
  if(tool==Tool::Highlight)highlightColor_=style.color;
  else if(tool==Tool::Blur){
   strength_->setValue(style.strength);strengthValue_->setValue(style.strength);
   (style.pixelate?pixelateStyle_:blurStyle_)->setChecked(true);
  }else{
   annotationColor_=style.color;
   if(tool==Tool::Step)stepPixels_=style.stepPixels;
   else if(tool==Tool::Text){
    textSize_->setValue(style.fontPixels);
    font_->setCurrentFont(style.fontFamily.isEmpty()?QFont():QFont(style.fontFamily));
   }else showWidth(style.width);
  }
 }
}

QToolButton* EditorWindow::makeSwatch(const QColor& color){
 auto* swatch=new Swatch(color,colorRow_);swatch->setCheckable(true);
 swatch->setProperty("swatchColor",color);swatch->setAccessibleName(putgd::strings::editor::editor_window::color_named(color.name()));swatch->setToolTip(color.name());
 swatchGroup_->addButton(swatch);connect(swatch,&QToolButton::clicked,this,[this,color]{useColor(color);});return swatch;
}

void EditorWindow::useColor(const QColor& color){
 const auto* shape=doc_.find(canvas_->selected());
 if(shape?shape->kind==editor::Shape::Kind::Highlight:canvas_->tool()==Tool::Highlight)highlightColor_=color;else annotationColor_=color;
 syncStyle(true);
}

void EditorWindow::pickCustomColor(){
 const auto* shape=doc_.find(canvas_->selected());
 const bool highlight=shape?shape->kind==editor::Shape::Kind::Highlight:canvas_->tool()==Tool::Highlight;
 // The dialog's own custom-color grid shows the same recent picks.
 const auto color=Ui::chooseColor(highlight?highlightColor_:annotationColor_,this,putgd::strings::editor::editor_window::custom_color_topic(),recentColors_);
 if(!color.isValid())return;
 // Palette colors are already one click away; only custom colors are remembered.
 bool palette=false;for(auto* swatch:std::as_const(swatches_))palette=palette||swatch->property("swatchColor").value<QColor>()==color;
 if(!palette){recentColors_.removeAll(color.name());recentColors_.prepend(color.name());while(recentColors_.size()>Settings::maximumRecentColors)recentColors_.removeLast();rebuildRecentColors();}
 useColor(color);
}

void EditorWindow::setRecentColors(const QStringList& colors){
 static const QRegularExpression hex("^#[0-9a-f]{6}$");
 recentColors_.clear();
 for(const auto& color:colors)if(hex.match(color).hasMatch()&&!recentColors_.contains(color)&&recentColors_.size()<Settings::maximumRecentColors)recentColors_.append(color);
 rebuildRecentColors();syncStyle(false);
}

void EditorWindow::rebuildRecentColors(){
 // Retired swatches stay alive until deferred deletion, but must stop matching selectors immediately.
 for(auto* swatch:std::exchange(recentSwatches_,{})){swatchGroup_->removeButton(swatch);swatch->setObjectName({});swatch->hide();recentLayout_->removeWidget(swatch);swatch->deleteLater();}
 for(const auto& name:recentColors_){auto* swatch=makeSwatch(QColor(name));swatch->setObjectName("recentColorSwatch_"+name.mid(1));swatch->setToolTip(putgd::strings::editor::editor_window::recent_custom_color(name));recentSwatches_.append(swatch);recentLayout_->insertWidget(recentLayout_->count()-1,swatch);}
 recentLayout_->parentWidget()->setVisible(!recentColors_.isEmpty());
}

void EditorWindow::setDestination(const QString& destination,const QString& label,const QString& sharingMode,bool links){
 if(!applyingChoice_){ownDestination_=destination;ownLabel_=label;ownMode_=sharingMode;ownLinks_=links;}
 // An upload route names its destination and how it shares; any other route shows its summary.
 const bool none=sharingMode==QLatin1String("none");
 const bool local=sharingMode==QLatin1String("local");
 const bool uploads=!sharingMode.isEmpty()&&!local&&!none;
 localOnly_=local;
 outputEnabled_=!none;
 const QString summary=uploads?label:destination;
 const QString mode=!uploads?QString():sharingMode==QLatin1String("private")?putgd::strings::editor::editor_window::private_upload():links?putgd::strings::editor::editor_window::shared_link():putgd::strings::editor::editor_window::upload_only();
 sharingMode_->setText(mode);sharingMode_->setAccessibleName(mode);
 destination_->setText(summary);destination_->setAccessibleName(summary);
 // #3823: hide the primary submit button when no output is enabled (Local only with archiving off).
 upload_->setVisible(!none);
 if(!none){
  // #3750: keep the primary button, icon, tooltip and accessible name truthful on a local-only route.
  const QString buttonLabel=local?putgd::strings::editor::editor_window::keep_in_archive():putgd::strings::editor::editor_window::upload();
  const bool labelChanged=upload_->text()!=buttonLabel||upload_->accessibleName()!=buttonLabel;
  upload_->setText(buttonLabel);upload_->setAccessibleName(buttonLabel);
  if(labelChanged){QAccessibleEvent event(upload_,QAccessible::NameChanged);QAccessible::updateAccessibility(&event);}
  upload_->setIcon(Ui::icon(local?"history":"upload"));
  // No upload route (local archive, or no output): the summary already says what the button does.
  const auto description=mode.isEmpty()
   ?(summary.isEmpty()?(local?putgd::strings::editor::editor_window::keep_edited_image_in_archive_ctrl_enter():putgd::strings::editor::editor_window::upload_edited_image_ctrl_enter()):putgd::strings::editor::editor_window::upload_summary_key(summary))
   :sharingMode==QLatin1String("private")?putgd::strings::editor::editor_window::upload_edited_image_private(summary)
   :links?putgd::strings::editor::editor_window::upload_edited_image_shared_link(summary)
   :putgd::strings::editor::editor_window::upload_edited_image_without_link(summary);
  upload_->setToolTip(description);upload_->setAccessibleDescription(description);
 }
 placeDestination();}

void EditorWindow::placeDestination(){
 if(!footerGrid_)return;
 save_->setVisible(notice_->isHidden());
 destination_->setVisible(!destination_->text().isEmpty());
 sharingMode_->setVisible(!sharingMode_->text().isEmpty());
 const auto margins=footerGrid_->contentsMargins();const int spacing=footerGrid_->horizontalSpacing();
 auto* uploadGroup=findChild<QWidget*>("editorUploadGroup");
 const bool showUploadGroup=!upload_->isHidden()||!destinationChoice_->isHidden()||!encrypt_->isHidden()||!sharingMode_->isHidden();
 uploadGroup->setVisible(showUploadGroup);
 sharingMode_->setMinimumWidth(sharingMode_->sizeHint().width());
 int room=width()-margins.left()-margins.right()-(showUploadGroup?uploadGroup->sizeHint().width()+spacing:0);
 for(auto* button:{copyImage_,save_,cancel_})if(!button->isHidden())room-=button->sizeHint().width()+spacing;
 auto* documentLayout=static_cast<QHBoxLayout*>(document_->layout());
 documentLayout->setContentsMargins(0,0,Ui::space(Space::xl)-spacing,0);documentLayout->invalidate();
 const bool above=document_->sizeHint().width()>room;
 destinationAbove_=above;
 documentLayout->setContentsMargins(0,0,above?0:Ui::space(Space::xl)-spacing,0);documentLayout->setStretch(2,above?1:0);documentLayout->setStretch(3,above?0:1);documentLayout->invalidate();
 const int slot=Ui::scaled(Ui::Metric::control);
 footerGrid_->setRowMinimumHeight(1,above?slot:0);document_->setMinimumHeight(slot);
 footerGrid_->removeWidget(document_);footerGrid_->addWidget(document_,above?1:2,0,1,above?5:1);
 // Reflow the footer before its new row can squeeze the sharing controls. Its own least height
 // follows its rows: a fixed one lets a short window press them into each other (#3044).
 footerGrid_->activate();footerGrid_->parentWidget()->setMinimumHeight(std::max(Ui::scaled(56),footerGrid_->minimumSize().height()));layout()->activate();
 const bool feedback=saveFeedbackVisible_&&!busy_&&!savingCopy_;
 saveFeedback_->setVisible(feedback||!message_->isHidden());
 auto* result=findChild<QWidget*>("editorSaveResult");auto* actions=findChild<QWidget*>("editorSaveActions");
 result->setVisible(feedback||!message_->isHidden());actions->setVisible(feedback);
 const bool folderFailed=lastSave_.value("status")=="saved"&&!lastShowInFolder_.isEmpty()&&!lastShowInFolder_.value("opened").toBool();
 savedLabel_->setVisible(feedback&&lastSave_.value("status")=="saved"&&!folderFailed);
 saveError_->setVisible(feedback&&lastSave_.value("status")=="failed");saveTarget_->hide();folderError_->setVisible(feedback&&folderFailed);
 chooseAnother_->setVisible(feedback&&lastSave_.value("status")=="failed");
 findChild<QToolButton*>("editorSaveDetails")->setVisible(feedback&&(lastSave_.value("status")=="failed"||(!lastShowInFolder_.isEmpty()&&!lastShowInFolder_.value("opened").toBool())));
 const auto tone=!message_->isHidden()?(message_->property("visualRole")=="error"?Ui::Banner::Tone::Error:Ui::Banner::Tone::Info):folderFailed||lastSave_.value("status")=="failed"?Ui::Banner::Tone::Error:lastSave_.value("status")=="saved"&&savedGeneration_==doc_.generation()?Ui::Banner::Tone::Success:Ui::Banner::Tone::Info;
 saveFeedback_->setTone(tone);
 saveFeedback_->setAccessibleName(!message_->isHidden()?message_->text():folderFailed?folderError_->text():lastSave_.value("status")=="failed"?saveError_->accessibleDescription():savedLabel_->text());
 saveFeedback_->dismissButton()->setVisible(feedback||(!message_->isHidden()&&!busy_&&!savingCopy_));
 placeSaveFeedback();
}
void EditorWindow::placeTools(){
 auto apply=[&](bool allLabels){for(auto it=toolButtons_.cbegin();it!=toolButtons_.cend();++it){auto* button=it.value();const bool label=allLabels||it.key()==int(Tool::Redact)||it.key()==int(Tool::Blur);button->setMinimumWidth(0);button->setMaximumWidth(QWIDGETSIZE_MAX);button->setToolButtonStyle(label?Qt::ToolButtonTextBesideIcon:Qt::ToolButtonIconOnly);if(!label)button->setFixedWidth(Ui::scaled(36));}};
 auto* toolbar=findChild<QWidget*>("editorToolbar");const auto margins=toolbarGrid_->contentsMargins();
 const int room=toolbar->width()-margins.left()-margins.right();
 auto spacing=[&](int gap){toolsLayout_->setSpacing(gap);actionsLayout_->setSpacing(gap);toolsLayout_->invalidate();actionsLayout_->invalidate();};
 auto wrap=[&](bool below){
  if(toolbarWrapped_==below)return;
  toolbarWrapped_=below;toolbarGrid_->removeItem(actionsLayout_);
  if(below)toolbarGrid_->addLayout(actionsLayout_,1,0,1,3,Qt::AlignRight);else toolbarGrid_->addLayout(actionsLayout_,0,2);
  // A wrapped row starts at its own edge, without the dividing rule.
  actionsSeparator_->setVisible(!below);toolbarGrid_->invalidate();
 };
 // One row's width whatever the current placement: a wrapped row hides its rule.
 auto oneRow=[&]{return toolsLayout_->sizeHint().width()+actionsLayout_->sizeHint().width()+(actionsSeparator_->isHidden()?actionsSeparator_->sizeHint().width()+actionsLayout_->spacing():0);};
 // Measure every label in the current font before folding the ordinary tools.
 apply(true);spacing(Ui::space(Space::xs));
 if(oneRow()>room)apply(false);
 // Compact large text keeps both privacy labels before spending space on gaps.
 if(oneRow()>room)spacing(0);
 // Then history and zoom take a second row, and the gaps come back if they fit.
 const bool below=oneRow()>room;
 if(below){spacing(Ui::space(Space::xs));if(toolsLayout_->sizeHint().width()>room)spacing(0);}
 wrap(below);
}
void EditorWindow::placeSaveFeedback(){
 if(!saveFeedback_||saveFeedback_->isHidden())return;
 // Overlay controls follow their text height rather than decorative text scaling.
 for(auto* button:saveFeedback_->findChildren<QAbstractButton*>())button->setFixedHeight(std::max(32,button->fontMetrics().height()+2*int(Space::xs)));
 const int target=saveFeedback_->dismissButton()->height();saveFeedback_->dismissButton()->setFixedWidth(target);savedMore_->setFixedSize(target,target);
 const auto inset=saveFeedback_->layout()->contentsMargins();saveFeedback_->layout()->setContentsMargins(inset.left(),int(Space::xs),int(Space::m),int(Space::xs));
 const int w=std::max(0,canvas_->width()-2*Ui::space(Space::l));saveFeedback_->resize(w,saveFeedback_->height());
 auto* result=findChild<QWidget*>("editorSaveResult");auto* actions=findChild<QWidget*>("editorSaveActions");
 auto* grid=qobject_cast<QGridLayout*>(result->parentWidget()->layout());
 const int room=w-saveFeedback_->layout()->contentsMargins().left()-saveFeedback_->layout()->contentsMargins().right()-(saveFeedback_->dismissButton()->isHidden()?0:saveFeedback_->dismissButton()->width()+Ui::space(Space::s));
 const bool saved=lastSave_.value("status")=="saved"&&saveFeedbackVisible_;
 const int savedWidth=std::max(savedLabel_->minimumSizeHint().width(),std::min(savedLabel_->fontMetrics().horizontalAdvance(savedLabel_->text()),Ui::scaled(320)));
 const bool overflow=saved&&!savedLabel_->isHidden()&&savedWidth+showFolder_->sizeHint().width()+copyPath_->sizeHint().width()+2*Ui::space(Space::s)>room;
 showFolder_->setVisible(saved&&!overflow);copyPath_->setVisible(saved&&!overflow);savedMore_->setVisible(overflow);
 // Keep enough of the outcome readable before moving recovery actions below it.
 int natural=0,count=0;for(int i=0;i<result->layout()->count();++i)if(auto* widget=result->layout()->itemAt(i)->widget();widget&&!widget->isHidden()){auto* label=qobject_cast<QLabel*>(widget);natural+=label?label->fontMetrics().horizontalAdvance(label->text()):widget->sizeHint().width();++count;}
 natural+=std::max(0,count-1)*result->layout()->spacing();
 const int resultWidth=std::max(result->minimumSizeHint().width(),std::min(natural,Ui::scaled(320)));
 const bool stacked=!overflow&&!actions->isHidden()&&resultWidth+actions->sizeHint().width()+Ui::space(Space::s)>room;
 int row=0,column=0,rowSpan=0,columnSpan=0;grid->getItemPosition(grid->indexOf(actions),&row,&column,&rowSpan,&columnSpan);
 if(row!=(stacked?1:0)){grid->removeWidget(actions);grid->addWidget(actions,stacked?1:0,stacked?0:1,Qt::AlignLeft);}
 // Measure the reflowed content before the outer widget's cached row catches up.
 grid->invalidate();saveFeedback_->layout()->invalidate();
 const auto margins=saveFeedback_->layout()->contentsMargins();
 const int contentHeight=std::max(grid->minimumSize().height(),grid->hasHeightForWidth()?grid->heightForWidth(std::max(0,room)):0);
 const int h=margins.top()+margins.bottom()+std::max(contentHeight,saveFeedback_->dismissButton()->isHidden()?0:saveFeedback_->dismissButton()->height());
 saveFeedback_->setGeometry(Ui::space(Space::l),canvasViewport_->height()-Ui::space(Space::l)-h,w,h);saveFeedback_->layout()->activate();saveFeedback_->raise();
}
void EditorWindow::placeProperties(){
 if(!splitter_)return;
 // The splitter's hit area belongs to the properties share, not the canvas.
 side_->setMaximumWidth(std::max(side_->minimumWidth(),width()/3-splitter_->handleWidth()));
 const int panel=std::clamp(propertiesWidth_,side_->minimumWidth(),side_->maximumWidth());
 splitter_->setSizes({std::max(0,splitter_->width()-splitter_->handleWidth()-panel),panel});
}
void EditorWindow::dismissSavedCopy(){saveFeedbackTimer_->stop();if(auto* popup=saveError_->fullTextPopup())popup->close();saveFeedbackVisible_=false;if(!busy_&&!savingCopy_)message_->hide();placeDestination();}
void EditorWindow::resizeEvent(QResizeEvent* event){QWidget::resizeEvent(event);placeTools();placeProperties();placeDestination();}
bool EditorWindow::eventFilter(QObject* object,QEvent* event){
 if(object==remove_&&(event->type()==QEvent::Enter||event->type()==QEvent::Leave)){const bool hover=event->type()==QEvent::Enter;Ui::role(remove_,hover?"danger":"quiet");remove_->setIcon(Ui::icon("remove",hover?Theme::current().danger:Theme::current().textSecondary));}
 if(object->objectName()=="editorToolbar"&&event->type()==QEvent::FontChange)QTimer::singleShot(0,this,&EditorWindow::placeTools);
 if(object==side_&&(event->type()==QEvent::Resize||event->type()==QEvent::LayoutRequest))QTimer::singleShot(0,this,&EditorWindow::placeDocument);
 if((object==canvas_&&event->type()==QEvent::Resize)||(object==saveFeedback_&&event->type()==QEvent::LayoutRequest))QTimer::singleShot(0,this,&EditorWindow::placeSaveFeedback);
 return QWidget::eventFilter(object,event);
}
void EditorWindow::placeDocument(){
 if(!document_||!side_->isVisible())return;
 // Narrow panels stack complete fields instead of clipping their text or steppers.
 auto* fields=qobject_cast<QGridLayout*>(geometryFields_->layout());
 const int available=propertiesScroll_->viewport()->width()-properties_->contentsMargins().left()-properties_->contentsMargins().right();
 int fieldWidth=0;for(auto* field:geometry_)fieldWidth=std::max(fieldWidth,field->sizeHint().width());
 const bool stacked=available<fieldWidth*2+fields->horizontalSpacing();
 if(geometryRow_->property("stacked").toBool()!=stacked){
  geometryRow_->setProperty("stacked",stacked);
  for(int i=0;i<4;++i){fields->removeWidget(geometryLabels_[i]);fields->removeWidget(geometry_[i]);const int row=stacked?i*2:(i/2)*2,col=stacked?0:i%2;fields->addWidget(geometryLabels_[i],row,col);fields->addWidget(geometry_[i],row+1,col);}
 }
 auto* cropButtons=qobject_cast<QBoxLayout*>(cropRow_->layout());
 const int cropWidth=findChild<QPushButton*>("applyCrop")->sizeHint().width()+findChild<QPushButton*>("cancelCrop")->sizeHint().width()+cropButtons->spacing();
 cropButtons->setDirection(cropWidth>available?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight);
 // #2134: Quick redact and Not sensitive, the same way.
 if(quickRedactButtons_){
  const int redactWidth=quickRedact_->sizeHint().width()+(falseAlarm_->isVisibleTo(this)?falseAlarm_->sizeHint().width()+quickRedactButtons_->spacing():0);
  quickRedactButtons_->setDirection(redactWidth>available?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight);
 }
}

void EditorWindow::documentEdited(){canvas_->documentChanged();refresh();}

void EditorWindow::syncStyle(bool applyToSelection){
 editor::ToolStyle style;
 const auto* shape=doc_.find(canvas_->selected());
 const bool highlight=shape?shape->kind==editor::Shape::Kind::Highlight:canvas_->tool()==Tool::Highlight;
 style.color=highlight?highlightColor_:annotationColor_;style.width=width_->currentData().toInt();style.fontPixels=textSize_->value();style.fontFamily=font_->currentFont().family();style.strength=strength_->value();style.pixelate=pixelateStyle_->isChecked();style.stepPixels=stepPixels_;
 if(shape&&shape->kind==editor::Shape::Kind::Redact)style.color=Qt::black;
 const bool ownTool=!shape||editor::Commands::kindName(shape->kind)==toolNames.value(int(canvas_->tool()));
 if(applyToSelection&&ownTool&&!annotationDefaults_.isEmpty())sessionStyles_.insert(int(canvas_->tool()),style);
 canvas_->setStyle(style,annotationDefaults_.isEmpty()||!shape||(ownTool&&applyToSelection));if(applyToSelection)canvas_->applyStyleToSelection();
 // An exclusive group cannot uncheck everything, which a color off the palette needs.
 swatchGroup_->setExclusive(false);
 for(auto* swatch:swatches_+recentSwatches_){swatch->blockSignals(true);swatch->setChecked(swatch->property("swatchColor").value<QColor>()==style.color);swatch->blockSignals(false);}
 swatchGroup_->setExclusive(true);
 refresh();
}

void EditorWindow::refresh(){
 // Every edit passes here: a Redact or crop change is a new recognition revision.
 text_->documentChanged();text_->setActive(canvas_->tool()==Tool::CopyText);
 const auto tool=canvas_->tool();const auto* shape=doc_.find(canvas_->selected());
 auto kind=[&](editor::Shape::Kind k){return shape&&shape->kind==k;};
 using Kind=editor::Shape::Kind;
 const bool annotation=(shape&&shape->kind!=Kind::Redact&&shape->kind!=Kind::Blur)
  ||tool==Tool::Arrow||tool==Tool::Rectangle||tool==Tool::Text||tool==Tool::Highlight||tool==Tool::Line||tool==Tool::Ellipse||tool==Tool::Pen||tool==Tool::Step;
 colorRow_->setVisible(annotation&&tool!=Tool::Crop);
 const bool stroked=tool==Tool::Arrow||tool==Tool::Rectangle||tool==Tool::Line||tool==Tool::Ellipse||tool==Tool::Pen||kind(Kind::Arrow)||kind(Kind::Rectangle)||kind(Kind::Line)||kind(Kind::Ellipse)||kind(Kind::Pen);
 widthRow_->setVisible(tool!=Tool::Crop&&stroked);
 const bool blur=tool!=Tool::Crop&&(tool==Tool::Blur||kind(Kind::Blur));const bool pixelate=pixelateStyle_->isChecked();
 blurRow_->setVisible(blur);blurStyleRow_->setVisible(blur);
 {
  // Pixelation is the same visual effect as blur, with the same warning.
  auto* radius=static_cast<BlurRadius*>(blurRow_);const auto name=pixelate?putgd::strings::editor::editor_window::block_size():putgd::strings::editor::editor_window::blur_radius();
  if(const auto shown=radius->property("pixelateLabel");!shown.isValid()||shown.toBool()!=pixelate){radius->setProperty("pixelateLabel",pixelate);radius->label()->setText(name);strengthValue_->setAccessibleName(name);strength_->setAccessibleName(name);
   const auto description=putgd::strings::editor::editor_window::name_in_image_pixels_minimum(name, editor::EditDocument::minimumBlur, editor::EditDocument::maximumBlur);strengthValue_->setAccessibleDescription(description);strengthValue_->setToolTip(description);strength_->setAccessibleDescription(description);}
  blurWarning_->findChild<QLabel*>("editorToolWarning")->setText(pixelate?putgd::strings::editor::editor_window::pixelated_text_can_sometimes_be():Ui::blurWarningText());
 }
 {
  const bool selectedStep=kind(Kind::Step)&&tool!=Tool::Crop;
  stepRow_->setVisible(tool!=Tool::Crop&&(tool==Tool::Step||selectedStep));
  stepLabel_->setText(selectedStep?putgd::strings::editor::editor_window::number():putgd::strings::editor::editor_window::next_number());stepNumber_->setAccessibleName(selectedStep?putgd::strings::editor::editor_window::step_number():putgd::strings::editor::editor_window::next_step_number());
  syncingStep_=true;stepNumber_->setValue(selectedStep?shape->number:canvas_->nextStepNumber());syncingStep_=false;
 }
 textRow_->setVisible(tool!=Tool::Crop&&(tool==Tool::Text||kind(editor::Shape::Kind::Text)));
 copyTextRow_->setVisible(tool==Tool::CopyText);if(tool==Tool::CopyText)syncText();
 quickRedactRow_->setVisible(tool==Tool::Redact);quickRedact_->setEnabled(!busy_&&!quickRedacting_);
 cropRow_->setVisible(tool==Tool::Crop);
 styleRow_->setVisible(tool==Tool::Style&&!shape);if(tool==Tool::Style&&!shape)syncCaptureStyle();
 blurWarning_->setVisible(tool!=Tool::Crop&&(tool==Tool::Blur||kind(editor::Shape::Kind::Blur)));
 hint_->setText(tool==Tool::Redact&&!shape?putgd::strings::editor::editor_window::the_covered_pixels_are_removed():QString{});
 hint_->setVisible(!hint_->text().isEmpty());
 if(suggested_&&quickRedactRemove_){const bool suggestedMark=shape&&tool!=Tool::Crop&&!shape->suggested.isEmpty();suggested_->setText(suggestedMark?putgd::strings::editor::editor_window::suggested_category(quickRedactLabel(shape->suggested)):QString{});suggested_->setVisible(suggestedMark);quickRedactRemove_->setEnabled(!busy_&&std::any_of(doc_.shapes().cbegin(),doc_.shapes().cend(),[](const editor::Shape& mark){return !mark.suggested.isEmpty();}));}
 {
  // The panel names the tool (or the selected mark) and how to use it.
  static const QStringList titles{putgd::strings::editor::editor_window::select(),putgd::strings::editor::editor_window::redact(),putgd::strings::editor::editor_window::blur(),putgd::strings::editor::editor_window::crop(),putgd::strings::editor::editor_window::arrow(),putgd::strings::editor::editor_window::rectangle(),putgd::strings::editor::editor_window::highlight(),putgd::strings::editor::editor_window::text_label(),putgd::strings::editor::editor_window::step_number(),putgd::strings::editor::editor_window::pen(),putgd::strings::editor::editor_window::ellipse(),putgd::strings::editor::editor_window::line(),putgd::strings::editor::editor_window::copy_text(),putgd::strings::editor::editor_window::style()};
  static const QStringList help{putgd::strings::editor::editor_window::click_a_mark_to_select(),putgd::strings::editor::editor_window::drag_over_information_to_cover(),putgd::strings::editor::editor_window::drag_over_an_area_to(),putgd::strings::editor::editor_window::drag_to_choose_the_area(),putgd::strings::editor::editor_window::drag_from_the_tail_to(),putgd::strings::editor::editor_window::drag_to_frame_a_with(),putgd::strings::editor::editor_window::drag_across_text_to_highlight(),putgd::strings::editor::editor_window::click_the_image_to_place(),
   putgd::strings::editor::editor_window::click_to_drop_the_next(),putgd::strings::editor::editor_window::drag_to_draw_freehand(),putgd::strings::editor::editor_window::drag_to_circle_a_with(),putgd::strings::editor::editor_window::drag_to_draw_a_straight(),
   putgd::strings::editor::editor_window::drag_across_words_to_select(),
   putgd::strings::editor::editor_window::puts_the_image_on_a()};
  int index=int(tool);QString title=titles.value(index);
  if(tool==Tool::Blur&&pixelate)title=putgd::strings::editor::editor_window::pixelate();
  // A selected mark names itself, whichever tool picked it up.
  if(shape&&tool!=Tool::Crop){const QHash<int,QString> kinds{{int(editor::Shape::Kind::Redact),putgd::strings::editor::editor_window::redaction()},{int(editor::Shape::Kind::Blur),putgd::strings::editor::editor_window::blur()},{int(editor::Shape::Kind::Arrow),putgd::strings::editor::editor_window::arrow()},{int(editor::Shape::Kind::Rectangle),putgd::strings::editor::editor_window::rectangle()},{int(editor::Shape::Kind::Highlight),putgd::strings::editor::editor_window::highlight()},{int(editor::Shape::Kind::Text),putgd::strings::editor::editor_window::text_label()},
   {int(Kind::Step),putgd::strings::editor::editor_window::step()},{int(Kind::Pen),putgd::strings::editor::editor_window::pen_stroke()},{int(Kind::Ellipse),putgd::strings::editor::editor_window::ellipse()},{int(Kind::Line),putgd::strings::editor::editor_window::line()}};title=kinds.value(int(shape->kind),putgd::strings::editor::editor_window::mark());if(shape->kind==Kind::Blur&&shape->pixelate)title=putgd::strings::editor::editor_window::pixelation();}
  toolTitle_->setText(title);toolTitle_->setAccessibleName(shape&&tool!=Tool::Crop?putgd::strings::editor::editor_window::mark_selected_name(title):putgd::strings::editor::editor_window::tool_name(title));toolHelp_->setText(shape&&tool!=Tool::Crop?putgd::strings::editor::editor_window::drag_to_move_it():tool==Tool::Blur&&pixelate?putgd::strings::editor::editor_window::pixelate_hint():help.value(index));
  const auto bounds=doc_.crop();const auto exported=doc_.exportSize();
  // #1893: a styled document names the size it exports at.
  const bool modified=doc_.modified();
  documentInfo_->setText(exported!=bounds.size()?(modified?putgd::strings::editor::editor_window::document_styled_edited(bounds.width(),bounds.height(),exported.width(),exported.height()):putgd::strings::editor::editor_window::document_styled_unchanged(bounds.width(),bounds.height(),exported.width(),exported.height()))
                                               :(modified?putgd::strings::editor::editor_window::document_edited(bounds.width(),bounds.height()):putgd::strings::editor::editor_window::document_unchanged(bounds.width(),bounds.height())));
 }
 {
  const QHash<int,QPair<QString,const char*>> placing{{int(Tool::Redact),{putgd::strings::editor::editor_window::place_redaction(),"redact"}},{int(Tool::Blur),{putgd::strings::editor::editor_window::place_blur(),"blur"}},{int(Tool::Arrow),{putgd::strings::editor::editor_window::place_arrow(),"annotate-arrow"}},
   {int(Tool::Rectangle),{putgd::strings::editor::editor_window::place_rectangle(),"rectangle"}},{int(Tool::Highlight),{putgd::strings::editor::editor_window::place_highlight(),"highlight"}},{int(Tool::Text),{putgd::strings::editor::editor_window::place_text_label(),"text"}},
   {int(Tool::Step),{putgd::strings::editor::editor_window::place_step(),"step"}},{int(Tool::Pen),{putgd::strings::editor::editor_window::place_pen_stroke(),"pen"}},{int(Tool::Ellipse),{putgd::strings::editor::editor_window::place_ellipse(),"ellipse"}},{int(Tool::Line),{putgd::strings::editor::editor_window::place_line(),"line"}}};
  auto entry=placing.value(int(tool));placeRow_->setVisible(!entry.first.isEmpty());
  if(!entry.first.isEmpty()&&tool==Tool::Blur&&pixelate)entry={putgd::strings::editor::editor_window::place_pixelation(),"blur"};
  if(!entry.first.isEmpty()){place_->setText(entry.first);place_->setIcon(Ui::icon(entry.second));place_->setToolTip(putgd::strings::editor::editor_window::entry_in_the_center_of(entry.first));}
 }
 syncGeometry();syncSaved();remove_->setVisible(shape&&tool!=Tool::Crop);
 bool options=false;for(auto* row:{colorRow_,widthRow_,blurRow_,textRow_,cropRow_,geometryRow_,stepRow_,copyTextRow_,quickRedactRow_,styleRow_})options=options||!row->isHidden();
 optionsRule_->setVisible(options);
 undo_->setEnabled(!busy_&&doc_.canUndo());redo_->setEnabled(!busy_&&doc_.canRedo());
 // Cancel asks about discarding edits once there are any; it says so.
 const bool edited=doc_.modified();
 if(cancel_->property("editedLabel").toBool()!=edited){
  cancel_->setProperty("editedLabel",edited);
  cancel_->setText(edited?putgd::strings::editor::editor_window::discard():putgd::strings::editor::editor_window::cancel());cancel_->setToolTip(edited?putgd::strings::editor::editor_window::discard_edits_close():putgd::strings::editor::editor_window::close_editor());placeDestination();
 }
 const int percent=int(std::lround(canvas_->zoom()*100));
 status_->setText(canvas_->fitted()?putgd::strings::editor::editor_window::fit_percent(percent):QString("%1%").arg(percent));status_->setAccessibleName(putgd::strings::editor::editor_window::zoom());placeTools();
 for(auto* action:status_->menu()->actions())if(action->isCheckable())action->setChecked(action->data().toInt()==(canvas_->fitted()?0:percent));
 status_->setToolTip(putgd::strings::editor::editor_window::zoom_ctrl_plus_ctrl_minus());status_->setAccessibleDescription(canvas_->fitted()?putgd::strings::editor::editor_window::zoom_fit_to_window_help(percent,status_->toolTip()):putgd::strings::editor::editor_window::zoom_custom_help(percent,status_->toolTip()));
}

void EditorWindow::syncGeometry(){
 const auto geometry=canvas_->selectionGeometry();geometryRow_->setVisible(geometry.has_value());
 if(!geometry)return;
 const auto* shape=canvas_->cropPending()?nullptr:doc_.find(canvas_->selected());
 const bool arrow=shape&&shape->twoPoint(),line=shape&&shape->kind==editor::Shape::Kind::Line,text=shape&&shape->kind==editor::Shape::Kind::Text,step=shape&&shape->kind==editor::Shape::Kind::Step;
 geometryTitle_->setVisible(canvas_->cropPending());geometryDisclosure_->setVisible(!canvas_->cropPending());
 geometryFields_->setVisible(canvas_->cropPending()||geometryDisclosure_->isChecked());
 static const QStringList boxLabels{putgd::strings::editor::editor_window::x(),putgd::strings::editor::editor_window::y(),putgd::strings::editor::editor_window::width(),putgd::strings::editor::editor_window::height()},arrowLabels{putgd::strings::editor::editor_window::tail_x(),putgd::strings::editor::editor_window::tail_y(),putgd::strings::editor::editor_window::head_x(),putgd::strings::editor::editor_window::head_y()};
 static const QStringList boxNames{putgd::strings::editor::editor_window::x_position(),putgd::strings::editor::editor_window::y_position(),putgd::strings::editor::editor_window::width(),putgd::strings::editor::editor_window::height()},arrowNames{putgd::strings::editor::editor_window::arrow_tail_x(),putgd::strings::editor::editor_window::arrow_tail_y(),putgd::strings::editor::editor_window::arrow_head_x(),putgd::strings::editor::editor_window::arrow_head_y()};
 static const QStringList lineLabels{putgd::strings::editor::editor_window::start_x(),putgd::strings::editor::editor_window::start_y(),putgd::strings::editor::editor_window::end_x(),putgd::strings::editor::editor_window::end_y()},lineNames{putgd::strings::editor::editor_window::line_start_x(),putgd::strings::editor::editor_window::line_start_y(),putgd::strings::editor::editor_window::line_end_x(),putgd::strings::editor::editor_window::line_end_y()},stepLabels{putgd::strings::editor::editor_window::x(),putgd::strings::editor::editor_window::y(),putgd::strings::editor::editor_window::size(),putgd::strings::editor::editor_window::size()},stepNames{putgd::strings::editor::editor_window::x_position(),putgd::strings::editor::editor_window::y_position(),putgd::strings::editor::editor_window::diameter(),putgd::strings::editor::editor_window::diameter()};
 const auto r=*geometry;const int values[4]={r.x(),r.y(),arrow?r.x()+r.width():r.width(),arrow?r.y()+r.height():r.height()};
 const auto image=doc_.size();const int extent=std::max(image.width(),image.height());
 syncingGeometry_=true;
 for(int i=0;i<4;++i){
  auto* box=geometry_[i];
  geometryLabels_[i]->setText((line?lineLabels:arrow?arrowLabels:step?stepLabels:boxLabels)[i]);box->setAccessibleName(putgd::strings::editor::editor_window::name_in_image_pixels((line?lineNames:arrow?arrowNames:step?stepNames:boxNames)[i]));
  // Text follows its size control; only its position is edited here. A step's one size is its diameter.
  const bool shown=(i<2||!text)&&!(step&&i==3);geometryLabels_[i]->setVisible(shown);box->setVisible(shown);
  // The range always holds the true value, even for marks partly off the image.
  const int low=(i<2||arrow)?-extent:1,high=2*extent;
  box->setRange(std::min(low,values[i]),std::max(high,values[i]));
  if(box->value()!=values[i])box->setValue(values[i]);
 }
 syncingGeometry_=false;
}

void EditorWindow::applyGeometry(){
 if(syncingGeometry_||busy_)return;
 const auto* shape=canvas_->cropPending()?nullptr:doc_.find(canvas_->selected());
 const bool arrow=shape&&shape->twoPoint();const bool step=shape&&shape->kind==editor::Shape::Kind::Step;
 const int x=geometry_[0]->value(),y=geometry_[1]->value(),a=geometry_[2]->value(),b=step?a:geometry_[3]->value();
 // A refused value (empty, or off the image) snaps back to the current one.
 if(!canvas_->setSelectionGeometry(arrow?QRect(x,y,a-x,b-y):QRect(x,y,a,b)))syncGeometry();
}

void EditorWindow::finishPendingEdits(){
 if(canvas_->editingText())canvas_->finishText(true);
 if(canvas_->cropPending())canvas_->applyCrop();
}

QString EditorWindow::pngCopyPath(const QString& path){
 return path.endsWith(".png",Qt::CaseInsensitive)?path:path+".png";
}
bool EditorWindow::saveCopy(){
 if(busy_||savingCopy_||copying_||chooser_->isOpen())return false;
 finishPendingEdits();
 auto folder=QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);if(folder.isEmpty())folder=QDir::homePath();
 chooseCopy(QDir(folder).filePath("put.gd-edit-"+QDateTime::currentDateTime().toString("yyyy-MM-dd-HH-mm-ss")+".png"));
 return true;
}
void EditorWindow::chooseCopy(const QString& path){
 const QFileInfo target(path);
 chooser_->open({FileDialog::Mode::Save,putgd::strings::core::window::title(putgd::strings::editor::editor_window::save_a_copy_topic()),target.absolutePath(),target.fileName(),{{putgd::strings::editor::editor_window::png_image(),{"*.png"}}}},[this](const FileDialog::Result& result){
  if(busy_||savingCopy_)return;
  if(result.failed()){showSaveFailed({},result.error);return;}
  if(!result.chosen())return;
  const auto normalized=pngCopyPath(result.path);
  // A native chooser confirmed its chosen name. Confirm a changed target there too.
  if(normalized!=result.path&&QFileInfo::exists(normalized)){chooseCopy(normalized);return;}
  writeCopy(normalized);
 });
 if(auto* dialog=chooser_->fallbackDialog())dialog->setDefaultSuffix("png");
}
void EditorWindow::setSavingCopy(bool saving){
 if(saving)if(auto* popup=saveError_->fullTextPopup())popup->close();
 if(saving)saveFeedbackTimer_->stop();
 savingCopy_=saving;
 for(auto* button:{save_,saveInstead_,chooseAnother_})button->setEnabled(!saving&&!busy_);
 upload_->setEnabled(!saving&&!busy_);cancel_->setEnabled(!saving&&!busy_);
 if(saving){
  savedLabel_->hide();saveError_->hide();saveTarget_->hide();
  message_->setText(putgd::strings::editor::editor_window::saving_a_copy());Ui::role(message_,"secondary");message_->show();
 }else message_->hide();
 placeDestination();
}
bool EditorWindow::writeCopy(const QString& path,CopyDone done){
 if(busy_||savingCopy_||copying_)return false;
 finishPendingEdits();
 const auto target=pngCopyPath(path);const auto generation=doc_.generation();
 // Qt's image/list copies detach on mutation; no live document reaches the worker.
 auto snapshot=doc_.snapshotForExport();
 setSavingCopy(true);lastSave_={{"status","saving"},{"path",target}};
 struct Result {QByteArray png;QString reason;};
 auto result=std::make_shared<Result>();
 auto* thread=QThread::create([snapshot=std::move(snapshot),target,result]{
  result->png=snapshot.exportPng();
  if(result->png.isEmpty()){result->reason=putgd::strings::editor::editor_window::the_edited_image_could_not();return;}
  QSaveFile file(target);file.setDirectWriteFallback(false);
  if(!file.open(QIODevice::WriteOnly)||file.write(result->png)!=result->png.size()||!putgd::commitSaved(file)){result->reason=file.errorString();result->png.clear();}
 });
 connect(thread,&QThread::finished,this,[this,target,generation,result,done=std::move(done)]{
  setSavingCopy(false);
  if(result->png.isEmpty())showSaveFailed(target,result->reason);
  else{showSaved(target);savedGeneration_=generation;syncSaved();}
  if(done)done(result->png,result->reason);
 });
 connect(thread,&QThread::finished,thread,&QObject::deleteLater);
 thread->start();return true;
}

bool EditorWindow::requestCopy(){
 if(busy_||savingCopy_||copying_)return false;
 emit copyRequested();return true;
}
bool EditorWindow::exportForCopy(ExportDone done,std::function<QString(const QByteArray&)> stage){
 if(busy_||savingCopy_||copying_)return false;
 finishPendingEdits();
 // The same snapshot and render as Save a copy, off the GUI thread.
 auto snapshot=doc_.snapshotForExport();
 copying_=true;lastCopy_={{"status","copying"}};
 for(auto* button:{save_,saveInstead_,chooseAnother_,upload_,cancel_,copyImage_,encrypt_})button->setEnabled(false);
 copyImage_->setMinimumWidth(copyImage_->sizeHint().width());copyImage_->setText(putgd::strings::editor::editor_window::copying());
 struct Result {QByteArray png;QSize size;QString staged;};
 auto result=std::make_shared<Result>();
 auto* thread=QThread::create([snapshot=std::move(snapshot),result,stage=std::move(stage)]{result->png=snapshot.exportPng();result->size=snapshot.exportSize();if(stage&&!result->png.isEmpty())result->staged=stage(result->png);});
 // The window joins this worker before it goes, so `stage` never outlives the
 // host's staging; a callback for a closed window is never made.
 copyThread_=thread;
 connect(thread,&QThread::finished,this,[result,done=std::move(done)]{if(done)done(result->png,result->size,result->staged);});
 connect(thread,&QThread::finished,thread,&QObject::deleteLater);
 thread->start();return true;
}
void EditorWindow::showCopied(){
 copying_=false;lastCopy_={{"status","copied"}};
 for(auto* button:{save_,saveInstead_,chooseAnother_,upload_,cancel_,copyImage_})button->setEnabled(!busy_);encrypt_->setEnabled(!busy_);
 // Brief confirmation on the button itself; its width holds still.
 copyImage_->setText(putgd::strings::editor::editor_window::image_copied());copyImage_->setAccessibleName(putgd::strings::editor::editor_window::image_copied());
 QAccessibleEvent event(copyImage_,QAccessible::NameChanged);QAccessible::updateAccessibility(&event);
 const auto generation=++copyFeedback_;
 QTimer::singleShot(1600,copyImage_,[this,generation]{if(generation!=copyFeedback_||copying_)return;copyImage_->setText(putgd::strings::editor::editor_window::copy_image());copyImage_->setAccessibleName(putgd::strings::editor::editor_window::copy_image());});
}
void EditorWindow::showCopyFailed(const QString& reason){
 copying_=false;lastCopy_={{"status","failed"},{"reason",reason}};++copyFeedback_;
 for(auto* button:{save_,saveInstead_,chooseAnother_,upload_,cancel_,copyImage_})button->setEnabled(!busy_);encrypt_->setEnabled(!busy_);
 copyImage_->setText(putgd::strings::editor::editor_window::copy_image());copyImage_->setAccessibleName(putgd::strings::editor::editor_window::copy_image());
 setFailure(putgd::strings::editor::failure::copy_failed(reason));
}

void EditorWindow::showSaved(const QString& path){
 if(auto* popup=saveError_->fullTextPopup())popup->close();
 const QFileInfo file(path);
 ++folderRequest_;lastShowInFolder_={};folderError_->hide();
 lastSave_={{"status","saved"},{"path",file.absoluteFilePath()},{"name",file.fileName()}};savedGeneration_=doc_.generation();
 savedLabel_->setToolTip(file.absoluteFilePath());savedLabel_->setAccessibleDescription(file.absoluteFilePath());savedLabel_->show();
 saveError_->hide();saveTarget_->hide();showFolder_->show();copyPath_->show();chooseAnother_->hide();
 Ui::announceShown(saveFeedback_,{});     // the same failure after this is news again
 saveFeedbackVisible_=true;syncSaved();placeDestination();saveFeedbackTimer_->start(6000);
}
void EditorWindow::syncSaved(){
 if(lastSave_.value("status")!="saved")return;
 // The copy holds the draft as it was then; after another edit it is an earlier copy.
 const bool current=savedGeneration_==doc_.generation();const auto name=lastSave_["name"].toString();
 savedLabel_->setText(current?putgd::strings::editor::editor_window::saved_name(name):putgd::strings::editor::editor_window::earlier_copy_saved_name(name));Ui::role(savedLabel_,current?"success":"secondary");
 savedLabel_->setToolTip(lastSave_["path"].toString());
 savedLabel_->setAccessibleName(current?putgd::strings::editor::editor_window::saved_a_copy():putgd::strings::editor::editor_window::saved_an_earlier_copy());
 if(lastShowInFolder_.isEmpty()||lastShowInFolder_.value("opened").toBool())saveFeedback_->setAccessibleName(savedLabel_->text());
 header_->setDocument(putgd::strings::editor::editor_window::edit_image(),putgd::strings::editor::editor_window::not_uploaded());
}
void EditorWindow::showSaveFailed(const QString& path,const QString& reason){
 saveFeedbackTimer_->stop();
 if(auto* popup=saveError_->fullTextPopup())popup->close();
 // The draft is untouched; the reason and a way on sit beside Save a copy….
 // An empty path is the chooser's own failure, before any file was named.
 const QFileInfo file(path);
 lastSave_={{"status","failed"},{"stage",path.isEmpty()?"chooser":"write"},{"path",path.isEmpty()?QJsonValue():QJsonValue(file.absoluteFilePath())},{"name",path.isEmpty()?QJsonValue():QJsonValue(file.fileName())},{"reason",reason}};
 ++folderRequest_;lastShowInFolder_={};folderError_->hide();
 // The file and kept draft are also in the accessible description.
 saveTarget_->setText(file.fileName());
 saveTarget_->hide();
 const auto where=path.isEmpty()?putgd::strings::editor::editor_window::the_copy():file.absoluteFilePath();
 saveError_->setText(putgd::strings::editor::editor_window::couldnt_save_reason(reason));saveError_->setRevealText(where+"\n\n"+saveError_->text());
 saveTarget_->setToolTip(where);saveTarget_->setAccessibleDescription(where);
 saveError_->setToolTip(path.isEmpty()?QString():QString("%1").arg(where));saveError_->setAccessibleName(putgd::strings::editor::editor_window::save_a_copy_failed());
 saveError_->setAccessibleDescription(putgd::strings::editor::editor_window::couldnt_save_where_why(where,reason));
 saveError_->show();savedLabel_->hide();showFolder_->hide();copyPath_->hide();chooseAnother_->show();
 header_->setDocument(putgd::strings::editor::editor_window::edit_image(),putgd::strings::editor::editor_window::not_uploaded());saveFeedbackVisible_=true;placeDestination();announceFeedback(saveError_->accessibleDescription());
}
bool EditorWindow::copySavedPath(){
 if(lastSave_.value("status")!="saved")return false;
 lastCopiedPath_=lastSave_["path"].toString();QGuiApplication::clipboard()->setText(lastCopiedPath_);
 // Brief confirmation on the button itself; its width holds still.
 const int before=copyPath_->sizeHint().width();copyPath_->setText(putgd::strings::editor::editor_window::path_copied());copyPath_->setMinimumWidth(std::max(before,copyPath_->sizeHint().width()));
 QTimer::singleShot(1600,copyPath_,[button=copyPath_]{button->setText(putgd::strings::editor::editor_window::copy_path());});
 return true;
}
bool EditorWindow::showSavedCopy(){
 if(lastSave_.value("status")!="saved")return false;
 QPointer<EditorWindow> self(this);
 saveFeedbackTimer_->stop();
 const auto path=lastSave_["path"].toString();const auto request=++folderRequest_;
 folderError_->hide();
 host::showInFolder(path,[self,request](const QJsonObject& result){
  if(!self||self->folderRequest_!=request)return;
  self->lastShowInFolder_=result;self->saveError_->setText(putgd::strings::editor::editor_window::couldnt_open_folder());self->saveError_->setRevealText(putgd::strings::editor::editor_window::path_couldnt_open_the_folder(self->lastSave_["path"].toString()));
  if(!result["opened"].toBool()){self->saveFeedbackTimer_->stop();self->saveFeedbackVisible_=true;}else if(self->saveFeedbackVisible_)self->saveFeedbackTimer_->start(6000);
  self->syncSaved();self->placeDestination();if(!result["opened"].toBool())self->announceFeedback(self->folderError_->text());
 });
 return true;
}

QList<QWidget*> EditorWindow::actionable() const {
 // Controls that act: tool and action buttons, fields, the canvas. Labels,
 // the header and its window controls are left alone.
 QList<QWidget*> result{canvas_};
 for(auto* widget:findChildren<QWidget*>()){
  if(header_->isAncestorOf(widget)||canvas_->isAncestorOf(widget))continue;
  if(qobject_cast<QAbstractButton*>(widget)||qobject_cast<QAbstractSpinBox*>(widget)||qobject_cast<QComboBox*>(widget)||(qobject_cast<QAbstractSlider*>(widget)&&!qobject_cast<QScrollBar*>(widget)))result.append(widget);
 }
 return result;
}
void EditorWindow::setBusy(const QString& message){
 saveFeedbackTimer_->stop();
 if(auto* popup=saveError_->fullTextPopup())popup->close();
 chooser_->cancel();busy_=true;
 // Submitted or discarded: an open discard question has no answer left.
 if(auto* box=discard_.data()){discard_=nullptr;box->close();}
 // Each control is disabled on its own, so the document details, the header
 // and this message keep full contrast while the image is prepared.
 for(auto* widget:actionable())widget->setEnabled(false);
 setNotice({});message_->setText(message);Ui::role(message_,"secondary");message_->show();placeDestination();setCursor(Qt::BusyCursor);
}
// Each of these answers something the person just did: the same answer twice is said twice.
void EditorWindow::announceFeedback(const QString& text){Ui::announceShown(saveFeedback_,{});saveFeedback_->announce(text);}
void EditorWindow::setFailure(const QString& message){saveFeedbackTimer_->stop();message_->setText(message);Ui::role(message_,"error");message_->show();placeDestination();announceFeedback(message);}
void EditorWindow::showPreparationFailed(const QString& reason){
 // Nothing was handed off: the draft and its controls come back as they were.
 busy_=false;for(auto* widget:actionable())widget->setEnabled(true);unsetCursor();
 // Encrypt keeps its own rule: On only where the destination can encrypt, Off always; a click
 // where it can't says why (#2118).
 encrypt_->setEnabled(true);
 message_->hide();destination_->setVisible(!destination_->text().isEmpty());
 setNotice(reason);refresh();keepEditing_->setFocus();
}
void EditorWindow::setNotice(const QString& reason){
 uploadNotice_=false;uploadInstead_->hide();
 noticeText_->setText(reason);noticeText_->setAccessibleName(reason.isEmpty()?QString():localOnly_?putgd::strings::editor::editor_window::save_failed():putgd::strings::editor::editor_window::upload_failed());noticeText_->setAccessibleDescription(reason);
 notice_->setVisible(!reason.isEmpty());save_->setVisible(reason.isEmpty());placeDestination();Ui::announceShown(notice_,reason);
}

void EditorWindow::setEncrypt(const QJsonObject& encrypt) {
 if(encrypt.isEmpty()){encrypt_->hide();return;}
 encryptAvailable_=encrypt.value("available").toBool();encryptReason_=encrypt.value("reason").toString();
 // #2145: a destination that can never encrypt shows no toggle; its reason still answers an agent.
 encryptUnsupported_=!encrypt.value("shown").toBool(true);
 if(encryptUnsupported_){encryptAvailable_=false;{const QSignalBlocker block(encrypt_);encrypt_->setChecked(false);}encrypt_->hide();return;}
 {const QSignalBlocker block(encrypt_);encrypt_->setChecked(encrypt.value("on").toBool());}
 // Off is always possible; On only where the destination passed its encrypted-page check, and a
 // click where it didn't shows why (#2118).
 encrypt_->setEnabled(true);
 encrypt_->setToolTip(encryptAvailable_?putgd::strings::editor::editor_window::encrypt_upload_only_someone_with():encryptReason_);
 describeEncrypt();
 encrypt_->show();
}
void EditorWindow::describeEncrypt() {
 const auto state=encrypt_->isChecked()?putgd::strings::editor::editor_window::on():putgd::strings::editor::editor_window::off();
 encrypt_->setAccessibleDescription(encryptAvailable_||encryptReason_.isEmpty()?state:state+". "+encryptReason_);
}
void EditorWindow::showEncryptReason() {
 if(encryptReason_.isEmpty()||busy_||savingCopy_)return;
 saveFeedbackTimer_->stop();message_->setText(encryptReason_);message_->setWordWrap(true);Ui::role(message_,"secondary");message_->show();placeDestination();announceFeedback(encryptReason_);
}
bool EditorWindow::setEncryptOn(bool on,QString* refusal) {
 if(encryptUnsupported_){if(!on)return true;*refusal=encryptReason_;return false;}
 if(encrypt_->isHidden()){*refusal=putgd::strings::editor::editor_window::edit_has_no_upload_destination();return false;}
 if(on&&!encryptAvailable_){*refusal=encryptReason_;showEncryptReason();return false;}
 // Asking for the state it already has changes nothing and succeeds.
 if(on==encrypt_->isChecked())return true;
 if(!encrypt_->isEnabled()){*refusal=putgd::strings::editor::editor_window::encrypt_cant_be_changed_right();return false;}
 encrypt_->setChecked(on);return true;
}
// ---- the destination check before Upload ----
void EditorWindow::setUploadChoices(const QJsonObject& upload){
 uploadChoices_.clear();chosenProfile_.clear();encryptedForms_=destinationrules::formsFromJson(upload.value("encryptedForms").toObject());
 const auto choice=[](const QJsonObject& value){UploadChoice c;c.profileId=value.value("profileId").toString();c.label=value.value("label").toString(c.profileId);c.summary=value.value("summary").toString();c.sharingMode=value.value("sharingMode").toString();c.links=value.value("links").toBool();c.encrypt=value.value("encrypt").toBool(true);c.rules=destinationrules::fromJson(value.value("fileRules").toObject());return c;};
 if(!upload.value("profileId").toString().isEmpty()){
  auto own=choice(upload);own.summary=ownDestination_;own.links=ownLinks_;uploadChoices_.append(own);
  for(const auto& value:upload.value("alternatives").toArray())if(const auto other=choice(value.toObject());!other.profileId.isEmpty()&&other.profileId!=own.profileId)uploadChoices_.append(other);
 }
 // A type the destination never takes is said as the editor opens; a size, once Upload has the PNG.
 if(const auto problem=uploadProblem(0))showUploadRefused(problem,0);else refreshUploadChoice();
}
const EditorWindow::UploadChoice* EditorWindow::activeUpload() const {
 if(uploadChoices_.isEmpty())return nullptr;
 for(const auto& choice:uploadChoices_)if(!chosenProfile_.isEmpty()&&choice.profileId==chosenProfile_)return &choice;
 return &uploadChoices_.first();
}
// The edited PNG's size is known for the edit Upload last prepared; any later edit makes it unknown again.
qint64 EditorWindow::knownBytes() const {return refusedGeneration_==doc_.generation()?refusedBytes_:0;}
// A destination's file rules against the PNG. Encrypted (#2405), what goes out is a page, not the PNG: the
// page, and the data file beside it over the inline limit, at their largest (the resident sends their frames).
// Without them the resident's own check says it.
Error EditorWindow::ruleProblem(const UploadChoice& choice,qint64 bytes,const QString& subject) const {
 if(!encrypt_->isChecked())return destinationrules::warning(choice.rules,QStringLiteral("image.png"),bytes,false,choice.label,subject);
 if(!encryptedForms_.known())return {};
 return destinationrules::encryptedProblem(choice.rules,bytes>0?bytes:-1,encryptedForms_,choice.label);
}
Error EditorWindow::uploadProblem(qint64 bytes) const {
 const auto* active=activeUpload();
 return active?ruleProblem(*active,bytes,putgd::strings::editor::editor_window::image()):Error{};
}
QList<const EditorWindow::UploadChoice*> EditorWindow::eligibleUploads(qint64 bytes) const {
 QList<const UploadChoice*> eligible;const auto* active=activeUpload();
 for(const auto& choice:uploadChoices_){
  if(&choice==active)continue;
  // The capture's own destination took the Encrypt choice as it is; another must be able to encrypt.
  if(encrypt_->isChecked()&&&choice!=&uploadChoices_.first()&&!choice.encrypt)continue;
  if(splitRefused(choice,bytes))continue;
  if(ruleProblem(choice,bytes))continue;
  eligible.append(&choice);
 }
 return eligible;
}
// The refusal said for the destination and Encrypt choice now: a change of Encrypt says it again, or clears it.
void EditorWindow::refreshUploadRefusal(){
 // Re-judged whenever this edit's PNG size is known (or a refusal shows), so turning Encrypt back on says it again.
 if(!uploadNotice_&&knownBytes()<=0)return;
 if(const auto problem=uploadProblem(knownBytes()))showUploadRefused(problem,knownBytes());
 else if(uploadNotice_){setNotice({});uploadInstead_->setVisible(false);insteadProfile_.clear();}
}
// Whether a destination can't take this edit because it is encrypted over the inline limit, which goes out as a page with
// a data file beside it, and its links can't serve that.
bool EditorWindow::splitRefused(const UploadChoice& choice,qint64 bytes) const {
 return encrypt_->isChecked()&&encryptedForms_.known()&&bytes>encryptedForms_.inlineLimit&&!destinationrules::servesSplit(choice.rules);
}
void EditorWindow::showUploadRefused(const Error& problem,qint64 bytes){
 refusedBytes_=bytes;refusedGeneration_=doc_.generation();
 const auto eligible=eligibleUploads(bytes);
 auto text=problem.message;
 if(eligible.isEmpty()&&problem.code!="destination_type_unsupported")text=putgd::strings::editor::editor_window::problem_crop_then_upload(text);
 if(busy_)showPreparationFailed(text);else setNotice(text);
 uploadNotice_=true;
 uploadInstead_->setText(eligible.isEmpty()?QString():putgd::strings::editor::editor_window::upload_to_label_instead(eligible.first()->label));
 insteadProfile_=eligible.isEmpty()?QString():eligible.first()->profileId;
 uploadInstead_->setVisible(!eligible.isEmpty());
 refreshUploadChoice();
}
bool EditorWindow::chooseDestination(const QString& profileId,QString* refusal){
 if(uploadChoices_.isEmpty()){*refusal=putgd::strings::editor::editor_window::edit_has_no_other_destination();return false;}
 const bool own=profileId.isEmpty()||profileId==uploadChoices_.first().profileId;
 const UploadChoice* found=own?&uploadChoices_.first():nullptr;
 if(!own){
  for(const auto& choice:uploadChoices_)if(choice.profileId==profileId)found=&choice;
  if(!found){*refusal=putgd::strings::editor::editor_window::no_saved_destination_with_id();return false;}
  if(encrypt_->isChecked()&&!found->encrypt){*refusal=putgd::strings::editor::editor_window::label_cant_take_encrypted_uploads(found->label);return false;}
  if(splitRefused(*found,knownBytes())){*refusal=putgd::strings::editor::editor_window::encrypted_image_uploads_as_a(found->label);return false;}
  if(const auto problem=ruleProblem(*found,knownBytes(),putgd::strings::editor::editor_window::image())){*refusal=problem.message;return false;}
 }
 const auto chosen=own?QString():profileId;
 const bool changed=chosen!=chosenProfile_;chosenProfile_=chosen;
 applyingChoice_=true;if(own)setDestination(ownDestination_,ownLabel_,ownMode_,ownLinks_);else setDestination(found->summary,found->label,found->sharingMode,found->links);applyingChoice_=false;
 // The notice was about the destination Upload went to before.
 if(changed&&uploadNotice_)setNotice({});
 refreshUploadChoice();
 if(changed)emit destinationChosen(chosenProfile_);
 return true;
}
void EditorWindow::refreshUploadChoice(){
 const auto* active=activeUpload();
 const auto eligible=eligibleUploads(knownBytes());
 const bool offer=active&&((uploadNotice_&&!eligible.isEmpty())||!chosenProfile_.isEmpty());
 if(offer){
  const QSignalBlocker block(destinationChoice_);destinationChoice_->clear();
  for(const auto& choice:uploadChoices_){
   if(&choice!=active&&!eligible.contains(&choice))continue;
   destinationChoice_->addItem(putgd::strings::editor::editor_window::upload_to_label(choice.label),choice.profileId);
   destinationChoice_->setItemData(destinationChoice_->count()-1,choice.summary.isEmpty()?choice.label:choice.summary,Qt::ToolTipRole);
   if(&choice==active)destinationChoice_->setCurrentIndex(destinationChoice_->count()-1);
  }
 }
 destinationChoice_->setVisible(offer);
 placeDestination();
}
QJsonObject EditorWindow::uploadState() const {
 const auto* active=activeUpload();
 if(!active)return {{"checked",false}};
 const auto bytes=knownBytes();const auto eligible=eligibleUploads(bytes);
 QJsonArray choices;
 for(const auto& choice:uploadChoices_){
  const auto refusal=ruleProblem(choice,bytes,putgd::strings::editor::editor_window::image());
  QJsonObject entry{{"profileId",choice.profileId},{"label",choice.label},{"active",&choice==active},{"eligible",&choice==active?!refusal:eligible.contains(&choice)}};
  if(refusal)entry["reason"]=refusal.message;
  if(const auto limit=choice.rules.maximumBytesFor(QStringLiteral("image.png"));limit>0)entry["maximumBytes"]=double(limit);
  choices.append(entry);
 }
 return {{"checked",true},{"profileId",active->profileId},{"destination",active->label},{"chosen",!chosenProfile_.isEmpty()},
  {"bytes",bytes>0?QJsonValue(double(bytes)):QJsonValue(QJsonValue::Null)},
  {"warning",uploadNotice_&&!notice_->isHidden()?QJsonValue(noticeText_->text()):QJsonValue(QJsonValue::Null)},
  {"action",uploadInstead_->isVisibleTo(this)?QJsonValue(uploadInstead_->text()):QJsonValue(QJsonValue::Null)},
  {"switcherShown",destinationChoice_->isVisibleTo(this)},{"choices",choices}};
}
QJsonObject EditorWindow::encryptState() const {
 QJsonObject out{{"shown",!encrypt_->isHidden()},{"on",encrypt_->isChecked()},{"available",encryptAvailable_},{"enabled",encrypt_->isEnabled()}};
 if(!encryptReason_.isEmpty())out["reason"]=encryptReason_;return out;
}
QJsonObject EditorWindow::viewState() const {
 const auto& style=canvas_->style();const auto selected=canvas_->selected();
 QJsonObject message;if(!message_->isHidden())message={{"text",message_->text()},{"tone",message_->property("visualRole").toString()}};
 auto save=lastSave_;if(save.value("status")=="saved")save["current"]=savedGeneration_==doc_.generation();
 return {{"scheme",Theme::name(Theme::scheme())},{"tool",toolNames.value(int(canvas_->tool()))},{"selectedShapeId",selected?QJsonValue(double(selected)):QJsonValue()},
  {"geometryDetails",QJsonObject{{"open",geometryDisclosure_->isChecked()},{"visible",geometryFields_->isVisibleTo(this)}}},
  {"geometry",rectValue(canvas_->selectionGeometry())},{"cropPending",canvas_->cropPending()},{"selection",canvas_->selectionSummary()},
  {"zoomPercent",std::round(canvas_->zoom()*1000)/10},{"fitted",canvas_->fitted()},{"visibleRect",rectValue(canvas_->visibleImageRect())},
  {"propertiesWidth",side_->width()},{"canvasSize",QJsonArray{canvas_->width(),canvas_->height()}},{"editingText",canvas_->editingText()},{"textOutsideImage",canvas_->textOutsideImage()},{"busy",busy_},{"savingCopy",savingCopy_},
  {"style",QJsonObject{{"color",style.color.name()},{"width",style.width},{"strength",style.strength},{"blurStyle",style.pixelate?"pixelate":"blur"},{"fontPixels",style.fontPixels},{"font",style.fontFamily},{"stepSize",style.stepPixels}}},
  {"nextStepNumber",canvas_->nextStepNumber()},{"copying",copying_},{"lastCopy",lastCopy_.isEmpty()?QJsonValue():QJsonValue(lastCopy_)},
  {"message",message.isEmpty()?QJsonValue():QJsonValue(message)},{"lastSave",save.isEmpty()?QJsonValue():QJsonValue(save)},
  {"saveFeedbackVisible",saveFeedbackVisible_&&!busy_&&!savingCopy_},{"saveDetailsOpen",saveError_->fullTextPopup()&&saveError_->fullTextPopup()->isVisible()},
  {"lastShowInFolder",lastShowInFolder_.isEmpty()?QJsonValue():QJsonValue(lastShowInFolder_)},{"lastCopiedPath",lastCopiedPath_.isEmpty()?QJsonValue():QJsonValue(lastCopiedPath_)},
  {"encrypt",encryptState()},{"cancelLabel",cancel_->text()},{"uploadLabel",outputEnabled_?QJsonValue(upload_->text()):QJsonValue()},{"destination",QJsonObject{{"text",destination_->text()+(sharingMode_->text().isEmpty()?QString():" · "+sharingMode_->text())},{"sharingMode",sharingMode_->text()},{"above",destinationAbove_}}},
  {"preparationFailure",notice_->isHidden()?QJsonValue():QJsonValue(QJsonObject{{"text",noticeText_->text()}})},
  {"keyboardHelp",QJsonObject{{"open",findChild<QToolButton*>("editorKeyboardHelp")->isChecked()},{"text",findChild<QWidget*>("editorKeyboardHelpText")->property("text").toString()}}},
  {"discardConfirmation",QJsonObject{{"open",bool(discard_)},{"text",discard_?QJsonValue(discard_->property("confirmationText").toString()):QJsonValue()}}}};
}

QJsonObject EditorWindow::viewCommand(const QJsonObject& params,QString& code,QString& message){
 auto fail=[&](const QString& c,const QString& m){code=c;message=m;return QJsonObject{};};
 auto only=[&](QStringList keys){keys<<"action";for(auto it=params.begin();it!=params.end();++it)if(!keys.contains(it.key()))return false;return true;};
 if(params.contains("action")&&!params["action"].isString())return fail("invalid_request",putgd::strings::editor::editor_window::action_must_be_a_string());
 const auto action=params["action"].toString("inspect");
 if(action=="inspect"){if(!only({}))return fail("invalid_request",putgd::strings::editor::editor_window::inspect_has_no_other_parameters());return viewState();}
 if(busy_)return fail("editor_finalizing",putgd::strings::editor::editor_window::the_edit_was_already_submitted());
 // A drag in progress owns the document's current undo step: a change made now would join it, and abandoning the drag
 // would roll it back after the agent was told it worked. Every action that edits the document or changes what is selected waits for the drag.
 if(QStringList{"removeMark","removeSuggestions","place","geometry","applyCrop","blurStyle","stepNumber","select","selectNext","selectPrevious","selectAffectedText"}.contains(action)&&doc_.inGesture())return fail("editor_busy",putgd::strings::editor::editor_window::a_mark_is_being_dragged());
 // Keep editing answers the discard question, else dismisses a preparation
 // failure: both buttons carry that label.
 if(action=="keepEditing"||action=="confirmDiscard"){
  if(!only({}))return fail("invalid_request",putgd::strings::editor::editor_window::action_has_no_other_parameters(action));
  if(discard_){answerDiscard(action=="confirmDiscard");return viewState();}
  if(action=="keepEditing"&&!notice_->isHidden()){keepEditing_->click();return viewState();}
  return fail("invalid_request",action=="confirmDiscard"?putgd::strings::editor::editor_window::no_discard_confirmation_is_open():putgd::strings::editor::editor_window::nothing_is_waiting_keep_editing());
 }
 if(discard_)return fail("editor_confirming",putgd::strings::editor::editor_window::the_discard_confirmation_is_open());
 // Each action is the window's own control, so the user sees the same change.
 if(action=="keyboardHelp"){
  if(!only({}))return fail("invalid_request",putgd::strings::editor::editor_window::keyboardhelp_has_no_other_parameters());
  findChild<QToolButton*>("editorKeyboardHelp")->toggle();
 }else if(action=="geometryDetails"){
  if(!only({}))return fail("invalid_request",putgd::strings::editor::editor_window::geometrydetails_has_no_other_parameters());
  geometryDisclosure_->toggle();
 }else if(action=="tool"){
  if(!only({"tool"})||!toolNames.contains(params["tool"].toString()))return fail("invalid_request",putgd::strings::editor::editor_window::tool_must_be());
  selectTool(Tool(toolNames.indexOf(params["tool"].toString())));
 }else if(action=="select"){
  if(!only({"shapeId"})||!params.contains("shapeId"))return fail("invalid_request",putgd::strings::editor::editor_window::select_needs_shapeid_null_to());
  int id=0;if(!params["shapeId"].isNull()&&!integerIn(params["shapeId"],1,INT_MAX,id))return fail("invalid_request",putgd::strings::editor::editor_window::shapeid_must_be_a_shape());
  if(id&&!doc_.find(quint64(id)))return fail("edit_shape_missing",putgd::strings::editor::failure::shape_missing());
  if(id&&canvas_->cropPending())selectTool(Tool::Select);
  canvas_->select(quint64(id));
 }else if(action=="removeMark"){
  if(!only({}))return fail("invalid_request",putgd::strings::editor::editor_window::removemark_has_no_other_parameters());
  if(!canvas_->removeSelected())return fail("editor_no_selection",putgd::strings::editor::editor_window::select_a_mark_first());
 }else if(action=="removeSuggestions"){
  // Quick redact's "Remove suggestions": every suggested mark, one undo step; marks drawn by hand stay (#1618).
  if(!only({}))return fail("invalid_request",putgd::strings::editor::editor_window::removesuggestions_has_no_other_parameters());
  if(removeSuggestions()==0)return fail("edit_shape_missing",putgd::strings::editor::editor_window::there_are_no_suggested_marks());
 }else if(action=="selectAffectedText"){
  if(!only({}))return fail("invalid_request",putgd::strings::editor::editor_window::selectaffectedtext_has_no_other_parameters());
  if(!canvas_->selectAffectedText())return fail("edit_shape_missing",putgd::strings::editor::editor_window::no_annotation_text_will_be());
 }else if(action=="selectNext"||action=="selectPrevious"){
  if(!only({}))return fail("invalid_request",putgd::strings::editor::editor_window::action_has_no_other_parameters(action));
  if(!canvas_->selectAdjacent(action=="selectNext"?1:-1,true))return fail("edit_shape_missing",putgd::strings::editor::editor_window::there_is_no_mark_to());
 }else if(action=="place"){
  if(!only({}))return fail("invalid_request",putgd::strings::editor::editor_window::place_has_no_other_parameters());
  // Text needs typing; agents add labels with editor.apply.
  const auto tool=canvas_->tool();
  if(tool==Tool::Select||tool==Tool::Style||tool==Tool::Crop||tool==Tool::Text)return fail("invalid_request",putgd::strings::editor::editor_window::choose_redact_blur_arrow_line());
  canvas_->placeMark();
 }else if(action=="blurStyle"){
  // The Blur / Pixelate choice, as its buttons set it (and restyle a selected blur).
  if(!only({"style"})||!QStringList{"blur","pixelate"}.contains(params["style"].toString()))return fail("invalid_request",putgd::strings::editor::editor_window::blurstyle_needs_style_blur_pixelate());
  (params["style"]=="pixelate"?pixelateStyle_:blurStyle_)->click();
 }else if(action=="stepNumber"){
  // The Next number field (or a selected step's Number), as typed there.
  int number=0;if(!only({"number"})||!integerIn(params["number"],1,editor::maximumStepNumber,number))return fail("invalid_request",putgd::strings::editor::editor_window::step_number_range());
  if(stepRow_->isHidden())return fail("invalid_request",putgd::strings::editor::editor_window::choose_the_step_tool_first());
  stepNumber_->setValue(number);
 }else if(action=="geometry"){
  const auto r=params["rect"].toArray();int v[4]={};
  if(!only({"rect"})||!params["rect"].isArray()||r.size()!=4)return fail("invalid_request",putgd::strings::editor::editor_window::geometry_needs_rect_x_y());
  for(int i=0;i<4;++i)if(!integerIn(r[i],-1000000,1000000,v[i]))return fail("invalid_request",putgd::strings::editor::editor_window::rect_values_must_be_integers());
  if(!canvas_->selectionGeometry())return fail("editor_no_selection",putgd::strings::editor::editor_window::select_a_mark_choose_crop());
  if(!canvas_->setSelectionGeometry(QRect(v[0],v[1],v[2],v[3])))return fail("invalid_request",putgd::strings::editor::editor_window::that_geometry_is_empty_unchanged());
 }else if(action=="applyCrop"||action=="cancelCrop"){
  if(!only({}))return fail("invalid_request",putgd::strings::editor::editor_window::action_has_no_other_parameters(action));
  if(!canvas_->cropPending())return fail("invalid_request",putgd::strings::editor::editor_window::choose_the_crop_tool_first());
  if(action=="applyCrop")canvas_->applyCrop();else canvas_->cancelCrop();
 }else if(action=="zoom"){
  const double percent=params["percent"].toDouble();
  if(!only({"percent"})||!params["percent"].isDouble()||!std::isfinite(percent)||percent<2||percent>3200)return fail("invalid_request",putgd::strings::editor::editor_window::zoom_range());
  canvas_->setZoom(percent/100);
 }else if(action=="fit"||action=="actualSize"){
  if(!only({}))return fail("invalid_request",putgd::strings::editor::editor_window::action_has_no_other_parameters(action));
  if(action=="fit")canvas_->fit();else canvas_->actualSize();
 }else if(action=="propertiesWidth"){
  int pixels=0;if(!only({"pixels"})||!integerIn(params["pixels"],200,10000,pixels))return fail("invalid_request",putgd::strings::editor::editor_window::properties_width_range());
  propertiesWidth_=pixels;placeProperties();
 }else if(action=="pan"){
  const auto d=params["delta"].toArray();int dx=0,dy=0;
  if(!only({"delta"})||!params["delta"].isArray()||d.size()!=2||!integerIn(d[0],-100000,100000,dx)||!integerIn(d[1],-100000,100000,dy))return fail("invalid_request",putgd::strings::editor::editor_window::pan_needs_delta_dx_dy());
  canvas_->panBy(QPointF(dx,dy));
 }else if(action=="saveDetails"){
  if(!only({}))return fail("invalid_request",putgd::strings::editor::editor_window::savedetails_has_no_other_parameters());
  if(!findChild<QToolButton*>("editorSaveDetails")->isVisibleTo(this))return fail("editor_no_save_failure",putgd::strings::editor::editor_window::no_save_failure_details_are());
  findChild<QToolButton*>("editorSaveDetails")->click();
 }else if(action=="dismissSavedCopy"){
  if(!only({}))return fail("invalid_request",putgd::strings::editor::editor_window::dismisssavedcopy_has_no_other_parameters());
  dismissSavedCopy();
 }else if(action=="showSavedCopy"||action=="copySavedPath"){
  if(!only({}))return fail("invalid_request",putgd::strings::editor::editor_window::action_has_no_other_parameters(action));
  if(!(action=="showSavedCopy"?showSavedCopy():copySavedPath()))return fail("editor_no_saved_copy",putgd::strings::editor::editor_window::save_a_copy_first());
 }else if(action=="discard"){
  // As Cancel / Discard… does: asks first when there are edits.
  if(!only({}))return fail("invalid_request",putgd::strings::editor::editor_window::discard_has_no_other_parameters());
  requestCancel();if(busy_)return viewState();
 }else return fail("invalid_request",putgd::strings::editor::editor_window::action_must_be());
 refresh();return viewState();
}

void EditorWindow::requestCancel(){
 if(busy_||savingCopy_||copying_)return;
 if(discard_){discard_->raise();discard_->activateWindow();return;}
 if(!doc_.modified()){emit cancelRequested();return;}
 const auto text=lastSave_.value("status")=="saved"?putgd::strings::editor::editor_window::discard_edits_close_your_unsaved():putgd::strings::editor::editor_window::discard_confirmation();
 auto* box=Ui::confirm(this,putgd::strings::editor::editor_window::discard_edits_topic(),text,putgd::strings::editor::editor_window::discard_edits(),putgd::strings::editor::editor_window::keep_editing(),true);
 auto* keep=box->button(QMessageBox::Cancel);keep->setObjectName("keepEditingConfirm");
 box->setWindowModality(Qt::WindowModal);box->setAttribute(Qt::WA_DeleteOnClose);
 connect(box,&QDialog::finished,this,[this,box](int result){
  if(discard_==box)discard_=nullptr;
  if(result==QMessageBox::Yes&&!busy_)emit cancelRequested();
 });
 discard_=box;box->open();keep->setFocus();
}
void EditorWindow::answerDiscard(bool discard){
 if(discard_)static_cast<QMessageBox*>(discard_.data())->button(discard?QMessageBox::Yes:QMessageBox::Cancel)->click();
}

void EditorWindow::closeEvent(QCloseEvent* event){
 if(closing_){event->accept();return;}
 event->ignore();requestCancel();
}
void EditorWindow::showEvent(QShowEvent* event){
 QWidget::showEvent(event);if(!shown_){shown_=true;placeProperties();canvas_->fit();canvas_->setFocus();}
}
EditorWindow::~EditorWindow(){if(copyThread_)copyThread_->wait();}
namespace {
QString codeKind(const QString& format){
 static const QHash<QString,QString> names{{"QRCode",putgd::strings::editor::editor_window::qr_code()},{"MicroQRCode",putgd::strings::editor::editor_window::micro_qr_code()},{"DataMatrix","Data Matrix"},{"Aztec",putgd::strings::editor::editor_window::aztec_code()}};
 return names.value(format,format);
}
}
void EditorWindow::textSelectionEdited(){canvas_->update();refresh();}
void EditorWindow::syncText(){
 const auto& layer=text_->layer();const auto state=text_->state();const int words=int(layer.words().size());
 const bool outOfTime=!words&&layer.codes().isEmpty()&&text_->truncated();
 QString line;
 if(state=="recognizing")line=putgd::strings::editor::editor_window::recognizing();
 else if(state=="failed")line=text_->error().message;
 else if(state=="completed")line=words?putgd::strings::editor::editor_window::word_count(words):outOfTime?putgd::strings::core::text_job_protocol::out_of_time():putgd::strings::editor::editor_window::no_text_found();
 textState_->setText(line);textState_->setVisible(!line.isEmpty());
 copySelection_->setEnabled(!busy_&&layer.hasSelection());
 bool codeText=false;for(const auto& code:layer.codes())codeText=codeText||!code.binary;
 copyAllText_->setEnabled(!busy_&&(words>0||codeText));
 textTruncated_->setVisible(state=="completed"&&text_->truncated()&&!outOfTime);
 if(codesShown_!=layer.identity())rebuildCodes();
}
// One row a code: its kind, its content on one elided line (a link whole and
// wrapped, its host in ASCII, so it is in view before Open link), Copy, and
// Open link for an http or https link. A binary code shows its kind and length.
void EditorWindow::rebuildCodes(){
 codesShown_=text_->layer().identity();
 while(auto* item=codeLayout_->takeAt(0)){if(auto* widget=item->widget())widget->deleteLater();delete item;}
 const auto& codes=text_->layer().codes();codesTitle_->setVisible(!codes.isEmpty());codeList_->setVisible(!codes.isEmpty());
 for(int index=0;index<codes.size();++index){
  const auto& code=codes.at(index);const auto link=EditorTextRecognition::openableLink(code.binary?QString():code.text);
  auto* row=new QWidget(codeList_);row->setObjectName(QString("editorCode%1").arg(index));auto* box=new QVBoxLayout(row);box->setContentsMargins(0,0,0,0);box->setSpacing(Ui::space(Space::xs));
  auto* kind=fieldLabel(code.binary?putgd::strings::editor::editor_window::code_kind_binary(codeKind(code.format),code.length):codeKind(code.format),row);box->addWidget(kind);
  if(!code.binary){
   if(link.isValid()){auto* content=Ui::label(link.toString(QUrl::FullyEncoded),"body",row);content->setObjectName("editorCodeLink");content->setWordWrap(true);content->setTextFormat(Qt::PlainText);content->setTextInteractionFlags(Qt::TextSelectableByMouse);box->addWidget(content);}
   else{auto* content=new Ui::ElidedLabel(row);content->setObjectName("editorCodeContent");content->setTextFormat(Qt::PlainText);content->setElideMode(Qt::ElideRight);content->setText(EditorTextRecognition::shown(code.text));Ui::role(content,"body");box->addWidget(content);}
  }
  auto* buttons=new QHBoxLayout;buttons->setContentsMargins(0,0,0,0);buttons->setSpacing(Ui::space(Space::s));
  auto* copy=new QPushButton(putgd::strings::editor::editor_window::copy(),row);copy->setObjectName("editorCopyCode");copy->setEnabled(!code.binary);Ui::role(copy,"quiet");copy->setProperty("uiDensity","compact");buttons->addWidget(copy);
  connect(copy,&QPushButton::clicked,this,[this,index]{copyCode(index);});
  if(link.isValid()||code.binary){auto* open=new QPushButton(Ui::icon("open-external"),putgd::strings::editor::editor_window::open_link(),row);open->setObjectName("editorOpenCode");open->setEnabled(link.isValid());Ui::role(open,"quiet");open->setProperty("uiDensity","compact");buttons->addWidget(open);connect(open,&QPushButton::clicked,this,[this,index]{openCode(index);});}
  buttons->addStretch(1);box->addLayout(buttons);codeLayout_->addWidget(row);
 }
}
void EditorWindow::textOutcome(const QString& what,Error error,int characters,TextDone done){
 const auto status=!error?QStringLiteral("copied"):error.code=="copy_suppressed"?QStringLiteral("suppressed"):QStringLiteral("failed");
 textFeedback_->setText(status=="copied"?putgd::strings::editor::editor_window::copied_what(what):status=="suppressed"?putgd::strings::editor::editor_window::text_not_copied_because_your():putgd::strings::editor::editor_window::couldnt_copy_the_text(error.message));
 Ui::role(textFeedback_,status=="copied"?"secondary":"danger");textFeedback_->show();
 if(done){if(status=="failed")done(error,{});else done({},{{"copyStatus",status},{"characters",characters}});}
}
void EditorWindow::copyRecognizedText(bool all,TextDone done,bool agent){
 const auto identity=text_->identity();
 if(!identity){if(done)done({"text_unavailable",putgd::strings::editor::editor_window::there_is_no_recognized_text(),{}},{});return;}
 const auto text=all?text_->allText(agent):text_->layer().selectedText();
 if(text.isEmpty()){if(done)done({"text_unavailable",all?putgd::strings::editor::editor_window::no_text_was_found():putgd::strings::editor::editor_window::select_words_to_copy(),{}},{});return;}
 if(!textCopier_){textOutcome({},{"clipboard_unavailable",putgd::strings::editor::editor_window::the_clipboard_is_not_available(),{}},0,done);return;}
 const int characters=int(textjob::characters(text));const auto what=putgd::strings::editor::editor_window::character_count(characters);
 textCopier_(text,[g=QPointer<EditorWindow>(this),what,characters,done](Error error){if(g)g->textOutcome(what,error,characters,done);else if(done)done(error,{});});
}
void EditorWindow::copyCode(int index,TextDone done,bool agent){
 const auto& codes=text_->layer().codes();
 if(index<0||index>=codes.size()){if(done)done({"invalid_request",putgd::strings::editor::editor_window::there_is_no_code_with(),{}},{});return;}
 if(codes.at(index).binary){if(done)done({"code_binary",putgd::strings::editor::editor_window::a_binary_code_is_neither(),{}},{});return;}
 if(agent&&!codes.at(index).secret.isEmpty()){if(done)done({"code_withheld",putgd::strings::editor::editor_window::a_code_that_holds_a(),{}},{});return;}
 if(!textCopier_){textOutcome({},{"clipboard_unavailable",putgd::strings::editor::editor_window::the_clipboard_is_not_available(),{}},0,done);return;}
 const auto text=codes.at(index).text;const int characters=int(textjob::characters(text));
 textCopier_(text,[g=QPointer<EditorWindow>(this),characters,done](Error error){if(g)g->textOutcome(putgd::strings::editor::editor_window::the_code(),error,characters,done);else if(done)done(error,{});});
}
void EditorWindow::openCode(int index,TextDone done){
 const auto& codes=text_->layer().codes();
 if(index<0||index>=codes.size()){if(done)done({"invalid_request",putgd::strings::editor::editor_window::there_is_no_code_with(),{}},{});return;}
 const auto link=EditorTextRecognition::openableLink(codes.at(index).binary?QString():codes.at(index).text);
 if(!link.isValid()){if(done)done({"link_unsupported",putgd::strings::editor::editor_window::only_an_http_https_link(),{}},{});return;}
 // At once, with no dialog: the whole link is already in the code's row.
 Ui::openLink(link,[g=QPointer<EditorWindow>(this),done](const QJsonObject& result){
  if(g&&!result["opened"].toBool()){g->textFeedback_->setText(putgd::strings::editor::editor_window::couldnt_open_the_link());Ui::role(g->textFeedback_,"danger");g->textFeedback_->show();}
  if(done){if(result["opened"].toBool())done({},result);else done({"link_not_opened",putgd::strings::editor::editor_window::couldnt_open_the_link_on(),result},{});}
 });
}
bool EditorWindow::parseRedactText(const QJsonObject& entry,QStringList& categories,QStringList& terms,QStringList& patterns,QString& code,QString& message){
 categories.clear();terms.clear();patterns.clear();
 const auto bad=[&](const QString& text){code="edit_command_invalid";message=text;return false;};
 const auto kinds=editor::quickRedact::categories();
 // The category ids are API words, listed in put.gd's list style.
 const auto categoryError=putgd::strings::editor::editor_window::redacttext_takes_categories(kinds.size(),putgd::strings::list(kinds,putgd::strings::Conjunction::And));
 for(auto it=entry.begin();it!=entry.end();++it)if(!QStringList{"op","categories","terms","patterns"}.contains(it.key()))return bad(putgd::strings::editor::editor_window::redacttext_takes_categories_optional(kinds.size(),putgd::strings::list(kinds,putgd::strings::Conjunction::And)));
 const auto list=entry["categories"].toArray();
 if(!entry["categories"].isArray()||list.isEmpty()||list.size()>kinds.size())return bad(categoryError);
 for(const auto& category:list){if(!category.isString()||!kinds.contains(category.toString())||categories.contains(category.toString()))return bad(categoryError);categories.append(category.toString());}
 const auto strings=[&](const char* key,QStringList& into,int most,QString(*problem)(const QString&),const QString& countError)->bool{
  if(!entry.contains(key))return true;
  const auto values=entry[key].toArray();
  if(!entry[key].isArray()||values.isEmpty()||values.size()>most)return bad(countError);
  int index=0;
  for(const auto& value:values){
   // An error names the entry's position, never its text.
   if(!value.isString())return bad(putgd::strings::editor::editor_window::redacttext_key_must_be_strings(key, index));
   const auto error=problem(value.toString());if(!error.isEmpty())return bad(putgd::strings::editor::editor_window::redacttext_key_entry_index_error(key, index, error));
   into.append(value.toString());++index;
  }
  return true;
 };
 if(!strings("terms",terms,textjob::maxRedactTerms,textjob::redactTermError,putgd::strings::editor::editor_window::redacttext_terms_count(textjob::maxRedactTerms))||!strings("patterns",patterns,textjob::maxRedactPatterns,Settings::quickRedactPatternError,putgd::strings::editor::editor_window::redacttext_patterns_count(textjob::maxRedactPatterns)))return false;
 if((entry.contains("terms")||entry.contains("patterns"))&&!categories.contains("list"))return bad(putgd::strings::editor::editor_window::redacttext_terms_patterns_need_the());
 return true;
}
QJsonObject EditorWindow::applyCommands(const QJsonArray& commands,QString& code,QString& message){
 if(doc_.inGesture()){code="editor_busy";message=putgd::strings::editor::editor_window::a_mark_is_being_dragged();return {};}
 QJsonArray created;
 if(!editor::Commands::apply(doc_,commands,created,code,message,annotationDefaults_))return {};
 documentEdited();
 return {{"created",created},{"state",editor::Commands::state(doc_)}};
}
void EditorWindow::setRedactList(QStringList terms,QStringList patterns){
 redactTerms_=std::move(terms);redactPatterns_=std::move(patterns);
 // Nothing saved: the entry says where to add words and stays off (agents can still pass terms).
 const bool empty=redactTerms_.isEmpty()&&redactPatterns_.isEmpty();
 if(quickRedactList_){quickRedactList_->setEnabled(!empty);quickRedactList_->setToolTip(empty?putgd::strings::editor::editor_window::add_words_patterns_in_settings():putgd::strings::editor::editor_window::use_words_patterns_from_settings());}
}
void EditorWindow::offerFalseAlarm(bool offered){
 falseAlarmOffered_=offered;falseAlarm_->setVisible(offered);falseAlarm_->setEnabled(offered);
 if(!offered){falseAlarmResult_->hide();falseAlarmState_=QStringLiteral("none");falseAlarmName_.clear();}
 QTimer::singleShot(0,this,&EditorWindow::placeDocument);
}
void EditorWindow::showFalseAlarm(const QString& state,const QString& text,const QString& name){
 falseAlarmState_=state;falseAlarm_->setEnabled(state=="failed");if(!name.isEmpty())falseAlarmName_=name;
 // Saved once: the button goes, and the line says so.
 falseAlarm_->setVisible(falseAlarmOffered_&&state!="saved");
 falseAlarmResult_->setText(text);Ui::role(falseAlarmResult_,state=="failed"?"danger":"secondary");falseAlarmResult_->setVisible(!text.isEmpty());
 QTimer::singleShot(0,this,&EditorWindow::placeDocument);
}
QJsonObject EditorWindow::falseAlarmState() const {
 QJsonObject state{{"offered",falseAlarmOffered_},{"state",falseAlarmState_}};
 if(!falseAlarmResult_->text().isEmpty())state["message"]=falseAlarmResult_->text();
 if(!falseAlarmName_.isEmpty())state["name"]=falseAlarmName_;
 return state;
}
int EditorWindow::removeSuggestions(){
 if(busy_)return 0;
 const auto removed=doc_.removeSuggested();
 if(removed){quickRedactResult_->setText(putgd::strings::editor::editor_window::removed_suggested_redactions(removed));Ui::role(quickRedactResult_,"body");quickRedactResult_->show();documentEdited();}
 return removed;
}
void EditorWindow::quickRedact(const QStringList& categories,TextDone done,QStringList terms,QStringList patterns,QStringList first){
 if(quickRedacting_){if(done)done({"editor_busy",putgd::strings::editor::editor_window::quick_redact_is_already_waiting(),{}},{});return;}
 if(doc_.inGesture()){if(done)done({"editor_busy",putgd::strings::editor::editor_window::a_mark_is_being_dragged(),{}},{});return;}
 // The list alone, with nothing saved and nothing given: there is nothing to find, so no recognition starts (and none can fail).
 if(categories==QStringList{"list"}&&redactTerms_.isEmpty()&&redactPatterns_.isEmpty()&&terms.isEmpty()&&patterns.isEmpty()){
  if(busy_){if(done)done({"editor_finalizing",putgd::strings::editor::editor_window::the_edit_was_already_submitted(),{}},{});return;}
  quickRedactResult_->setText(putgd::strings::editor::editor_window::your_redaction_list_is_empty());Ui::role(quickRedactResult_,"body");quickRedactResult_->show();
  if(done)done({},{{"created",QJsonArray{}},{"counts",QJsonObject{{"list",0}}}});
  return;
 }
 quickRedacting_=true;quickRedactResult_->setText(putgd::strings::editor::editor_window::recognizing());Ui::role(quickRedactResult_,"body");quickRedactResult_->show();refresh();
 const QDeadlineTimer dragWait(quickRedactGestureWaitMs_);
 text_->whenRecognized([g=QPointer<EditorWindow>(this),categories,done,dragWait,terms=std::move(terms),patterns=std::move(patterns),first=std::move(first)](Error error){
  if(!g)return;
  const auto stopWith=[&](const QString& text,const char* role,Error failure){g->quickRedacting_=false;g->quickRedactResult_->setText(text);Ui::role(g->quickRedactResult_,role);g->refresh();if(done)done(failure,{});};
  if(g->busy_){stopWith(putgd::strings::editor::editor_window::quick_redact_added_no_marks(),"danger",{"editor_finalizing",putgd::strings::editor::editor_window::the_edit_was_already_submitted(),{}});return;}
  if(error){stopWith(error.code=="edit_stale"?putgd::strings::editor::editor_window::a_redaction_the_crop_changed():error.message,"danger",error);return;}
  // The saved list and an agent's own terms, for this run (#1618). Never stored or logged. The account is
  // looked up by the runner, on its worker thread, only when name is chosen.
  editor::quickRedact::Sources sources;sources.spellingLinesOut=g->text_->readsWithoutSpellingLines();
  sources.terms=g->redactTerms_+terms;sources.patterns=g->redactPatterns_+patterns;
  // Matching runs off the UI thread: a pattern can be slow. The document may change meanwhile.
  const auto revision=g->text_->revision();
  const auto candidates=g->text_->candidates();
  // #1941, #3777: the codes recognition decoded on the same page; one whose content matches a chosen
  // category is covered with a solid Redact mark over the whole symbol. Its content is read only on the
  // worker thread to decide, never kept in applyFound, the document, or logs.
  const auto decoded=g->text_->decodedCodes();
  QStringList codeTexts;QList<QPolygon> codeQuads;
  codeTexts.reserve(decoded.size());codeQuads.reserve(decoded.size());
  for(const auto& code:decoded){codeTexts.append(code.text);codeQuads.append(code.quad);}
  const std::function<void(editor::quickRedact::Result)> applyFound=[g=QPointer<EditorWindow>(g),candidates,codeQuads,categories,revision,done,dragWait](editor::quickRedact::Result found){
   if(!g)return;
   // The marks join the document as one undo step of their own, so they wait for a drag in progress to end.
   // The revision is checked then, not now: a drag can add a Redact mark, and an edit that was undone is still a new revision.
   auto apply=std::make_shared<std::function<void()>>();
   *apply=[g,candidates,codeQuads,categories,revision,done,dragWait,found,self=std::weak_ptr<std::function<void()>>(apply)]{
    if(!g)return;
    // A drag that outlasts the wait ends it: the agent supervisor has answered editor_timeout by then, and marks added later
    // would be ones nobody asked for.
    if(g->doc_.inGesture()&&!dragWait.hasExpired()){if(auto keep=self.lock())QTimer::singleShot(40,g.data(),[keep]{(*keep)();});return;}
    g->quickRedacting_=false;
    const auto fail=[&](const QString& text,Error failure){g->quickRedactResult_->setText(text);Ui::role(g->quickRedactResult_,"danger");g->refresh();if(done)done(failure,{});};
    if(g->doc_.inGesture()){fail(putgd::strings::editor::editor_window::a_mark_was_still_being(),{"editor_busy",putgd::strings::editor::editor_window::redact_drag_pending(),{}});return;}
    if(g->busy_){fail(putgd::strings::editor::editor_window::quick_redact_added_no_marks(),{"editor_finalizing",putgd::strings::editor::editor_window::the_edit_was_already_submitted(),{}});return;}
    if(g->text_->revision()!=revision){fail(putgd::strings::editor::editor_window::a_redaction_the_crop_changed(),{"edit_stale",putgd::strings::editor::editor_window::a_redact_mark_the_crop(),{}});return;}
    // Every match is ordinary Redact marks, all added as one undo step. A mark the user deleted from an earlier run is not added back.
    QJsonObject counts;for(const auto& category:categories)counts[category]=0;QJsonArray created;
    g->doc_.beginGesture();
    QList<QList<QRect>> placedByMatch;
    for(const auto& match:found.matches){
     bool any=false;placedByMatch.append(QList<QRect>{});
     // Each padded mark comes with the recognized words' own box it was built from: that, never the padded mark, is what a
    // deleted suggestion is remembered by (padding makes two neighbouring one-character words look like one suggestion).
    for(const auto& [rect,words]:markedWords(candidates,match,g->doc_.imageRect(),g->doc_.base())){
      if(g->doc_.dismissed(words,match.category))continue;
      editor::Shape shape;shape.kind=editor::Shape::Kind::Redact;shape.rect=rect;shape.suggested=match.category;shape.suggestedAt=words;created.append(double(g->doc_.add(shape)));any=true;placedByMatch.last().append(rect);
     }
     if(any)counts[match.category]=counts[match.category].toInt()+1;
    }
    // #1941, #3777: a matched code gets one solid mark over the whole symbol, finder patterns and all,
    // and a fifth of its size around it (at least 4 px), so what is shared cannot be scanned: a code
    // decodes through damage to part of it. Only its kind is reported, never its content.
    QJsonObject codeKinds;
    QList<QPair<QString,QRect>> appliedCodes;
    for(const auto& cm:found.codeMatches){
     if(cm.index<0||cm.index>=codeQuads.size())continue;
     const auto symbol=codeQuads.at(cm.index).boundingRect();
     const int margin=qMax(4,qMax(symbol.width(),symbol.height())/5);
     const auto rect=symbol.adjusted(-margin,-margin,margin,margin).intersected(g->doc_.imageRect());
     if(rect.isEmpty()||g->doc_.dismissed(symbol,cm.category))continue;
     editor::Shape shape;shape.kind=editor::Shape::Kind::Redact;shape.rect=rect;shape.suggested=cm.category;shape.suggestedAt=symbol;created.append(double(g->doc_.add(shape)));
     counts[cm.category]=counts[cm.category].toInt()+1;codeKinds[cm.kind]=codeKinds[cm.kind].toInt()+1;
     appliedCodes.append({cm.kind,symbol});
    }
    g->doc_.commitGesture();
    // #2134: what this run matched and covered, kept for a false-alarm report.
    {QuickRedactRun run;run.candidates=candidates;run.matches=found.matches;run.categories=categories;run.recognition=g->text_->details();run.valid=true;
     run.marks=std::move(placedByMatch);
     run.codes=std::move(appliedCodes);
     g->lastQuickRedact_=std::move(run);}
    const auto added=created.size();
    // #2880: reading or matching that stopped at its limit is said, whatever was found. Wide lines are read first, so
    // the lines left out can be anywhere in the picture, not only at its end.
    const bool truncated=g->text_->truncated(),partial=truncated||found.unfinished;
    QStringList lines{added?putgd::strings::editor::editor_window::added_suggested_redactions(added):partial?putgd::strings::editor::editor_window::no_matches_in_checked_part():putgd::strings::editor::editor_window::no_matches_found_check_the()};
    if(partial)lines<<putgd::strings::editor::editor_window::quick_redact_stopped_early();
    QJsonArray skipped;for(const int index:found.skippedPatterns){skipped.append(index);lines<<putgd::strings::editor::editor_window::pattern_skipped(index+1);}
    // The account lookup did not answer in time: the other categories ran without it (#1618).
    if(found.nameUnchecked)lines<<putgd::strings::editor::editor_window::skipped_my_username_lookup_timed_out();
    g->quickRedactResult_->setText(lines.join('\n'));Ui::role(g->quickRedactResult_,"body");
    g->documentEdited();
    QJsonObject result{{"created",created},{"counts",counts}};if(!codeKinds.isEmpty())result["codes"]=codeKinds;if(!skipped.isEmpty())result["skippedPatterns"]=skipped;if(found.nameUnchecked)result["nameUnchecked"]=true;if(found.unfinished)result["unfinished"]=true;if(truncated)result["truncated"]=true;
    if(done)done({},result);
   };
   (*apply)();
  };
  // #1820: `first` is matched on its own, before the rest, so a word one of its kinds finds is never
  // claimed by another kind first. Each other kind is then matched on its own too, on the same words, so
  // no kind drops another's overlapping match. A later match whose words `first` took entirely is covered
  // already and is not added; one it took only part of stays, overlap and all.
  QStringList head,rest;for(const auto& category:categories)(first.contains(category)?head:rest).append(category);
  if(head.isEmpty()||rest.isEmpty()){ui::runQuickRedact(g,candidates,categories,sources,applyFound,g->quickRedactBudgetMs_,std::move(codeTexts));return;}
  // Order `rest` in specificity order so a QR code matched by multiple warn categories gets a deterministic one.
  static const QStringList specificity{QStringLiteral("key"),QStringLiteral("email"),QStringLiteral("card"),QStringLiteral("ip"),QStringLiteral("phone"),QStringLiteral("name"),QStringLiteral("list")};
  std::stable_sort(rest.begin(),rest.end(),[](const QString& a,const QString& b){return specificity.indexOf(a)<specificity.indexOf(b);});
  ui::runQuickRedact(g,candidates,head,sources,[g=QPointer<EditorWindow>(g),candidates,rest,sources,codeTexts,applyFound](editor::quickRedact::Result before){
   if(!g)return;
   // #3779: only words covered whole by `before` block later categories; a word covered only by a
   // sub-word span (such as a URL's ?pwd= value) stays open so email/IP/name/list in the same word
   // are still covered.
   QSet<int> taken;
   for(const auto& match:std::as_const(before.matches)){
    QSet<int> spanned;for(const auto& sp:match.spans)spanned.insert(sp.word);
    for(const int word:match.words)if(!spanned.contains(word))taken.insert(word);
   }
   auto takenCodes=std::make_shared<QSet<int>>();
   for(const auto& cm:std::as_const(before.codeMatches))takenCodes->insert(cm.index);
   auto merged=std::make_shared<editor::quickRedact::Result>(std::move(before));
   auto next=std::make_shared<std::function<void(int)>>();
   *next=[g,candidates,rest,sources,codeTexts,applyFound,taken,takenCodes,merged,weak=std::weak_ptr<std::function<void(int)>>(next)](int index){
    if(!g)return;
    if(index>=rest.size()){applyFound(*merged);return;}
    auto keep=weak.lock();
    QStringList remainingCodes=codeTexts;
    for(const int ci:*takenCodes)if(ci>=0&&ci<remainingCodes.size())remainingCodes[ci].clear();
    ui::runQuickRedact(g,candidates,{rest[index]},sources,[keep,index,taken,takenCodes,merged](editor::quickRedact::Result after){
     for(const auto& match:std::as_const(after.matches))if(!std::all_of(match.words.cbegin(),match.words.cend(),[&](int word){return taken.contains(word);}))merged->matches.append(match);
     for(const auto& cm:std::as_const(after.codeMatches))if(!takenCodes->contains(cm.index)){takenCodes->insert(cm.index);merged->codeMatches.append(cm);}
     for(const int pattern:std::as_const(after.skippedPatterns))if(!merged->skippedPatterns.contains(pattern))merged->skippedPatterns.append(pattern);
     merged->nameUnchecked=merged->nameUnchecked||after.nameUnchecked;merged->unfinished=merged->unfinished||after.unfinished;
     if(keep)(*keep)(index+1);
    },g->quickRedactBudgetMs_,std::move(remainingCodes));
   };
   (*next)(0);
  },g->quickRedactBudgetMs_,codeTexts);
 });
}
}
