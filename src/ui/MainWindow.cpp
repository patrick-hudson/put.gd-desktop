#include <algorithm>
#include "MainWindow.h"
#include "core/StringsList.h"
#include <QDir>
#include <QMessageBox>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QClipboard>
#include <QApplication>
#include <QStandardPaths>
#include "FileDialog.h"
#include "Dialog.h"
#include <QMenu>
#include <QActionGroup>
#include <QWidgetAction>
#include <QTextDocument>
#include <QTextBlock>
#include <QTextLayout>
#include <QAbstractTextDocumentLayout>
#include <QDropEvent>
#include <QContextMenuEvent>
#include <QFileInfo>
#include <QMimeData>
#include <QStyle>
#include <QStyleOptionToolButton>
#include <QUrl>
#include "SettingsWindow.h"
#include "HistoryWindow.h"
#include "UiSession.h"
#include "Ui.h"
#include <QPainter>
#include <QMenu>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QVBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QListWidget>
#include <QScrollArea>
#include <QStackedWidget>
#include <QJsonArray>
#include <QJsonDocument>
#include <QToolButton>
#include <QTabWidget>
#include <QStatusBar>
#include <QTimer>
#include <QtMath>
#include "platform/HostOpen.h"
#include "core/ReleaseLink.h"
#include "core/CommandText.h"
#include "putgd/strings/core.h"
#include "putgd/strings/ui.h"
namespace putgd {
using Ui::Space;
using Ui::space;
namespace {
void orderNavigation(Ui::WindowHeader* header,QWidget* tabs_,const QList<QToolButton*>& actionButtons_,QWidget* band_){
 QWidget* last=header->menuButton();QWidget::setTabOrder(last,tabs_);last=tabs_;for(auto* button:actionButtons_){QWidget::setTabOrder(last,button);last=button;}
 // Preserve each page's internal order, after the persistent commands; chrome is last.
 QList<QWidget*> content;auto* next=last->nextInFocusChain();while(next!=last){if(next!=header->menuButton()&&next!=tabs_&&!header->isAncestorOf(next)&&!band_->isAncestorOf(next)&&!actionButtons_.contains(qobject_cast<QToolButton*>(next))&&next->focusPolicy()!=Qt::NoFocus)content.append(next);next=next->nextInFocusChain();}
 for(auto* control:content){QWidget::setTabOrder(last,control);last=control;}header->chromeAfter(last);
}
QString outputSpan(const QString& text,const QFont& font,const QColor& color){return "<span style=\"font-family:'"+font.family()+"';font-size:"+QString::number(font.pixelSize())+"px;font-weight:"+QString::number(font.weight())+";color:"+color.name()+"\">"+text+"</span>";}
// One document owns both the popup's measurements and its painted text.
class OutputLabel final:public QLabel {
public:
 explicit OutputLabel(QWidget* parent):QLabel(parent){document_.setDocumentMargin(0);document_.setDefaultFont(Ui::font());setFocusPolicy(Qt::NoFocus);}
 int measure(const QString& html){document_.setHtml(html);document_.setTextWidth(-1);return qCeil(document_.idealWidth());}
 QString wrap(const QStringList& segments,const QFont& font,const QColor& color,int width){QStringList lines;QString line;for(const auto& segment:segments){const auto joined=line.isEmpty()?segment:line+" · "+segment;if(!line.isEmpty()&&measure(outputSpan(joined,font,color))>width){lines.append(line);line.clear();}if(!line.isEmpty())line+=" · ";line+=segment;}if(!line.isEmpty())lines.append(line);return outputSpan(lines.join("<br>"),font,color);}
 void fit(const QString& html,int width){setText(html);document_.setHtml(html);document_.setTextWidth(width);setFixedSize(width,qCeil(document_.size().height()));int lines=0;for(auto block=document_.begin();block.isValid();block=block.next())lines+=block.layout()->lineCount();setProperty("renderedLines",lines);}
 int heightForWidth(int)const override{return height();}
protected:
 void paintEvent(QPaintEvent*)override{QPainter painter(this);document_.drawContents(&painter);}
private:QTextDocument document_;
};
// One measured grid keeps the default and its exceptions together.
void populateOutputRows(QMenu* menu){
 auto* action=menu->findChild<QWidgetAction*>("captureOutputRows");auto* body=action->defaultWidget();auto* grid=qobject_cast<QGridLayout*>(body->layout());while(auto* item=grid->takeAt(0)){delete item->widget();delete item;}
 // Each row's pieces (commandtext::OutputSummary::parts): its names, then its outcome's segments.
 const auto rows=action->property("outputRows").toStringList();const auto parts=action->property("outputParts").toList();const int exceptions=action->property("outputExceptions").toInt();
 const auto namesOf=[&](int index){return parts.value(index).toStringList().value(0);};const auto segmentsOf=[&](int index){return parts.value(index).toStringList().mid(1);};
 const auto bodyFont=Ui::font(),metaFont=Ui::font(Ui::Type::technical);QList<OutputLabel*> labels;int natural=0;
 for(int index=0;index<rows.size();++index){auto* label=new OutputLabel(body);labels.append(label);natural=qMax(natural,label->measure(outputSpan(namesOf(index).toHtmlEscaped(),bodyFont,Theme::current().text)+"<br>"+outputSpan(segmentsOf(index).join(QStringLiteral(" · ")).toHtmlEscaped(),metaFont,Theme::current().textSecondary)));}
 const int inset=space(Space::m),width=qBound(Ui::scaled(280),natural+2*inset,Ui::scaled(480)),room=width-2*inset;int row=0;
 for(int index=0;index<rows.size();++index){const auto& text=rows[index];if(exceptions&&index==rows.size()-exceptions){auto* caption=Ui::label(putgd::strings::ui::main_window::exceptions(),"meta",body);caption->setObjectName("captureOutputExceptions");caption->setContentsMargins(0,space(Space::s),0,0);grid->addWidget(caption,row++,0);}
  auto* label=labels[index];label->setObjectName(QStringLiteral("captureOutputRow%1Text").arg(index));QStringList segments;for(const auto& segment:segmentsOf(index))segments.append(segment.toHtmlEscaped());const auto names=namesOf(index);const auto html=label->wrap({names.toHtmlEscaped()},bodyFont,Theme::current().text,room)+"<br>"+label->wrap(segments,metaFont,Theme::current().textSecondary,room);label->fit(html,room);label->setAccessibleName(text);grid->addWidget(label,row++,0);
 }body->setFixedWidth(width);grid->activate();
}
class OutputButton final:public QToolButton {
public:
 explicit OutputButton(QWidget* parent):QToolButton(parent){setMinimumHeight(qMax(32,fontMetrics().height()+4));}
 // Status controls retain a 32 px target without form padding.
 QSize sizeHint()const override{auto size=QToolButton::sizeHint();size.setHeight(qMax(32,fontMetrics().height()+4));return size;}
 QSize minimumSizeHint()const override{return {Ui::scaled(120),sizeHint().height()};}
protected:
 void changeEvent(QEvent* event)override{QToolButton::changeEvent(event);if(event->type()==QEvent::FontChange)setMinimumHeight(qMax(32,fontMetrics().height()+4));}
 void keyPressEvent(QKeyEvent* event)override{if(menu()&&(event->key()==Qt::Key_Return||event->key()==Qt::Key_Enter)){menu()->popup(mapToGlobal(QPoint(0,-menu()->sizeHint().height())));event->accept();return;}QToolButton::keyPressEvent(event);}
};
class StatusLink final:public QPushButton {
public:
 using QPushButton::QPushButton;
 // The style's version links paint 4 px insets and an 8 px icon/text gap.
 QSize sizeHint()const override{auto size=QPushButton::sizeHint();size.setWidth(qMax(size.width(),qCeil(QFontMetricsF(font()).horizontalAdvance(text()))+(icon().isNull()?0:iconSize().width()+8)+8));return size;}
 QSize minimumSizeHint()const override{return sizeHint();}
};
// The secondary buttons include their own clickable padding. Only the
// bordered capture button needs extra separation from the next action.
int captureGap(){return space(Space::m);}

// An action-bar button. A split button (Capture region, Capture region & edit)
// opens its ▾ menu from the keyboard (Alt+Down, F4, the Menu key or Shift+F10)
// with its first row focused, and on a right-click; no other button has a
// context menu.
class CommandButton final:public QToolButton {
public:using QToolButton::QToolButton;
 QSize captureSize()const{
  const auto label=property("inlineOutput").toString();
  const int required=qMax(fontMetrics().horizontalAdvance(text()),QFontMetrics(Ui::font(Ui::Type::technical)).horizontalAdvance(label))+
   space(Space::m)+iconSize().width()+space(Space::s)+Ui::scaled(Ui::Metric::splitArrow)+space(Space::s);
  return {qBound(Ui::scaled(206),required+space(Space::xs),Ui::scaled(316)),fontMetrics().height()+QFontMetrics(Ui::font(Ui::Type::technical)).height()+space(Space::m)};
 }
 // Compact toolbar targets retain the supported History row count.
 QSize sizeHint()const override{if(property("inlineOutput").isValid())return captureSize();auto size=QToolButton::sizeHint();if(window()->height()<Ui::scaled(720))size.setHeight(qMax(Ui::Metric::iconTarget,qMax(iconSize().height(),fontMetrics().height()+space(Space::s))));return size;}
 QSize minimumSizeHint()const override{return sizeHint();}
 void openMenu(const QPoint& at,bool keyboard){if(!menu())return;menu()->popup(at);if(keyboard&&!menu()->actions().isEmpty())for(auto* row:menu()->actions())if(row->isVisible()&&row->isEnabled()&&!row->isSeparator()){menu()->setActiveAction(row);break;}}
protected:
 void paintEvent(QPaintEvent* event)override{
  if(!property("inlineOutput").isValid()){QToolButton::paintEvent(event);return;}
  QStyleOptionToolButton opt;initStyleOption(&opt);
  const QRect arrow=style()->subControlRect(QStyle::CC_ToolButton,&opt,QStyle::SC_ToolButtonMenu,this);
  const auto& colors=Theme::current();
  QPainter p(this);
  const auto edge=(Ui::keyboardFocus(this)||property("dropTarget").toBool())?colors.accent:colors.borderStrong;
  Ui::paintRoundedBox(&p,QRectF(rect()).adjusted(1,1,-1,-1),isDown()?colors.selected:underMouse()?colors.surfaceRaised:colors.bg,edge,8);
  const int left=space(Space::m),side=iconSize().width(),split=arrow.left();
  icon().paint(&p,QRect(left,(height()-side)/2,side,side));
  p.setPen(colors.borderStrong);p.drawLine(split,8,split,height()-8);
  const int mid=arrow.center().x(),y=height()/2;
  p.setRenderHint(QPainter::Antialiasing);p.setPen(QPen(colors.text,1.5));
  p.drawLine(mid-4,y-2,mid,y+2);p.drawLine(mid,y+2,mid+4,y-2);
  const int x=left+side+space(Space::s),room=split-x-space(Space::xs);
  const QFont small=Ui::font(Ui::Type::technical);
  const int h=fontMetrics().height(),meta=QFontMetrics(small).height(),top=(height()-h-meta)/2;
  p.setPen(colors.text);
  p.drawText(QRect(x,top,room,h),Qt::AlignLeft|Qt::AlignVCenter,fontMetrics().elidedText(text(),Qt::ElideRight,room));
  p.setFont(small);p.setPen(property("captureUnavailable").toBool()?colors.warning:colors.textSecondary);
  const auto metrics=p.fontMetrics();
  auto output=property("inlineOutput").toString();
  const auto destination=property("outputDestination").toString();
  if(metrics.horizontalAdvance(output)>room&&!destination.isEmpty()){
   // The destination is the only variable-length part. Leave the sharing
   // mode and local retention intact, even with a very long profile name.
   const auto start=output.size()-destination.size()-(property("keepsLocal").toBool()?
      putgd::strings::core::command_text::destination_with_local_copy(QString{}).size():0);
   if(start>=0&&output.mid(start,destination.size())==destination){
    const int space=room-metrics.horizontalAdvance(QString(output).remove(start,destination.size()));
    output.replace(start,destination.size(),metrics.elidedText(destination,Qt::ElideMiddle,qMax(0,space)));
   }
  }
  p.drawText(QRect(x,top+h,room,meta),Qt::AlignLeft|Qt::AlignVCenter,metrics.elidedText(output,Qt::ElideMiddle,room));
 }
 void keyPressEvent(QKeyEvent* event)override{
  const bool menuKey=event->key()==Qt::Key_Menu||event->key()==Qt::Key_F4||(event->key()==Qt::Key_F10&&event->modifiers()==Qt::ShiftModifier)||(event->key()==Qt::Key_Down&&(event->modifiers()&Qt::AltModifier));
  if(menu()&&menuKey){openMenu(mapToGlobal(rect().bottomLeft()),true);event->accept();return;}
  if(event->key()==Qt::Key_Return||event->key()==Qt::Key_Enter){click();event->accept();return;}QToolButton::keyPressEvent(event);}
 void contextMenuEvent(QContextMenuEvent* event)override{if(!menu()){event->ignore();return;}openMenu(event->reason()==QContextMenuEvent::Mouse?event->globalPos():mapToGlobal(rect().bottomLeft()),event->reason()!=QContextMenuEvent::Mouse);event->accept();}
};
// Why an action's capture has nowhere to go. NoOutput is the one reason Save & share also states
// inline, under Destination (#2151).
enum class OutputGap {None,NoOutput,DestinationMissing,NoPrivateUploads};
OutputGap outputGap(const QJsonObject& document,const QString& action){
 const auto route=Settings::effectiveAction(document,action);const bool local=document["archive"].toObject()["keepUploads"].toBool();
 if(route["destination"]!="upload"||route["profileId"].toString().isEmpty())return local?OutputGap::None:OutputGap::NoOutput;
 QJsonObject profile;for(const auto& value:document["profiles"].toArray())if(value.toObject()["id"]==route["profileId"])profile=value.toObject();
 if(profile.isEmpty())return OutputGap::DestinationMissing;
 if(route["publicationMode"]=="private"&&profile["provider"]!="proton-drive"&&profile["provider"]!="google-drive"&&profile["provider"]!="dropbox")return OutputGap::NoPrivateUploads;
 return OutputGap::None;
}
QString outputGapText(OutputGap gap){
 switch(gap){
 case OutputGap::None:return {};
 case OutputGap::NoOutput:return putgd::strings::ui::main_window::captures_have_no_output_choose();
 case OutputGap::DestinationMissing:return putgd::strings::ui::main_window::the_upload_destination_is_unavailable();
 case OutputGap::NoPrivateUploads:return putgd::strings::ui::main_window::destination_doesnt_support_uploads_change();
 }
 return {};
}
QString unavailableOutput(const QJsonObject& document,const QString& action){return outputGapText(outputGap(document,action));}
// The hotkey a row or tooltip names: the key the desktop confirms for the configured one
// (the tray's hint, commandtext::boundHotkey), else the configured key.
QString shownHotkey(const QJsonObject& diagnostics,const QString& action,const QString& configured){
 const auto bound=commandtext::boundHotkey(diagnostics["shortcuts"].toObject(),action,configured);return bound.isEmpty()?configured:bound;
}
// Why the desktop can't run this action's capture, from the adapter's capabilities (#1295); empty when it can or nothing is reported.
QString unavailableSource(const QJsonObject& diagnostics,const QString& action){
 // An absent optional helper follows Record: invocation reports the installation gap.
 // The badge describes desktop support, rather than optional build contents.
 if(action=="scroll"){const auto c=diagnostics["capabilities"].toObject()["scroll"].toObject();if(c.contains("available")&&!c["available"].toBool()&&!QStringList{"recording_helper_missing","scroll_not_probed","scroll_probe_pending","scroll_probe_failed"}.contains(c["reason"].toString()))return putgd::strings::ui::main_window::scrolling_unavailable(c["reason"].toString());if(c["available"].toBool()&&c["selection"]=="none")return putgd::strings::ui::main_window::scrolling_unavailable(QStringLiteral("region_unavailable"));return {};}
 // Copy text follows the region source and the text engine: the resident folds both into text.sources.region.
 if(action==Settings::textActionName()){const auto region=diagnostics["capabilities"].toObject()["text"].toObject()["sources"].toObject()["region"].toObject();if(!region.contains("available")||region["available"].toBool())return {};const auto message=region["error"].toObject()["message"].toString();return message.isEmpty()?putgd::strings::ui::main_window::copy_text_unavailable():putgd::strings::ui::main_window::copy_text_unavailable_with(message);}
 const auto kind=action=="edit"?QString("region"):action;if(!QStringList{"region","window","desktop","monitor",Settings::imageCopyActionName()}.contains(kind))return {};
 // capture.<kind> where the adapter reports it, else the older top-level source.<kind> (as Settings reads it).
 const auto source=diagnostics.value("capabilities").toObject().value("source").toObject();const auto capture=source.value("capture").toObject();
 const QJsonValue value=capture.contains(kind)?capture.value(kind):source.value(kind);const auto status=value.toObject();
 if(!value.isObject()||status["available"].toBool(true))return {};
 const auto error=status["error"];const auto message=error.isObject()?error.toObject()["message"].toString():error.toString();
 const QHash<QString,QString> names{{"region",putgd::strings::ui::main_window::region_capture()},{"window",putgd::strings::ui::main_window::window_capture()},{"desktop",putgd::strings::ui::main_window::desktop_capture()},{"monitor",putgd::strings::ui::main_window::monitor_capture()},{"copyimage",putgd::strings::ui::main_window::copy_image_from_region()}};
 return message.isEmpty()?putgd::strings::ui::main_window::action_unavailable(names.value(kind)):putgd::strings::ui::main_window::action_unavailable_with(names.value(kind),message);
}
// Only compact output and build metadata belong in the status band.
class StatusBand final:public QStatusBar {
public:
 explicit StatusBand(QWidget* parent):QStatusBar(parent){setSizeGripEnabled(false);setObjectName("statusBand");setMinimumHeight(Ui::scaled(Ui::Metric::statusBand));setContentsMargins(space(Space::l),0,space(Space::l),0);}
protected:
 bool event(QEvent* event)override{
  const bool handled=QStatusBar::event(event);
  if(event->type()==QEvent::LayoutRequest||event->type()==QEvent::Show){int height=Ui::scaled(32);for(auto* child:findChildren<QWidget*>(Qt::FindDirectChildrenOnly))if(!child->isWindow()&&child->isVisibleTo(this))height=qMax(height,qMax(child->minimumHeight(),child->sizeHint().height()));setMinimumHeight(qMax(Ui::scaled(Ui::Metric::statusBand),height+2*space(Space::xs)));}
  return handled;
 }
 void paintEvent(QPaintEvent* event)override{{QPainter p(this);p.fillRect(rect(),Theme::current().surface);p.setPen(Theme::current().border);p.drawLine(0,0,width(),0);}QStatusBar::paintEvent(event);}
};
}
MainWindow::MainWindow(UiSession& session,QWidget* parent):QMainWindow(parent),session_(session){
 chooser_=new FileDialog(this);uploadChooser_=new FileDialog(this);albumChooser_=new FileDialog(this);
 setObjectName("putgdMainWindow");setWindowTitle("put.gd");setWindowIcon(Ui::icon("brand"));
 // At the 1,440 px default the command band takes two rows (Capture, then the other three groups); it
 // needs about 1,660 px for one (fitBand).
 resize(1440,880);setMinimumSize(1060,680);
 const QHash<QString,QString> glyphs{{"region","region"},{"window","window"},{"monitor","monitor"},{"desktop","desktop"},{"clipboard","clipboard"},{"edit","edit"},{"scroll","scroll"},{"record","record"},{"text","copy-text"},{"album","page-stack"}};
 // The application menu holds only what the window does not already show:
 // help, updates, About and Quit. Capture commands live in the command band
 // and the pages in the header's navigation, once each.
 auto* menu=new QMenu(this);menu->setObjectName("applicationMenuPopup");
 auto* helpAction=menu->addAction(putgd::strings::ui::main_window::how_capture_actions_work());helpAction->setObjectName("captureActionsHelp");
 auto* updatesAction=menu->addAction(putgd::strings::ui::main_window::check_updates());updatesAction->setObjectName("checkForUpdates");
 // Opens General → Updates and starts its Check now, where checks are
 // supported; the result shows there.
 connect(updatesAction,&QAction::triggered,this,[this]{navigate("settings");settings_->showUpdates();if(auto* now=settings_->findChild<QPushButton*>("checkForUpdatesNow");now&&now->isEnabled())now->click();});
 connect(menu->addAction(putgd::strings::ui::main_window::about_put_gd()),&QAction::triggered,this,&MainWindow::aboutRequested);
 menu->addSeparator();
 auto* quitAction=menu->addAction(putgd::strings::ui::main_window::quit_put_gd());quitAction->setObjectName("quitApplication");connect(quitAction,&QAction::triggered,this,&MainWindow::quitRequested);
 auto* center=new QWidget;setCentralWidget(center);auto* layout=new QVBoxLayout(center);layout->setContentsMargins(0,0,0,0);layout->setSpacing(0);
 auto* chrome=new Ui::Surface("surface",Qt::BottomEdge,center);chrome->setObjectName("mainChrome");auto* chromeBox=new QVBoxLayout(chrome);chromeBox->setContentsMargins(0,0,0,0);chromeBox->setSpacing(0);layout->addWidget(chrome);
 auto* header=Ui::WindowHeader::install(this,chromeBox,menu);header->setProperty("uiChromePlane",true);
 tabs_=new Ui::Segmented(header);tabs_->setObjectName("mainNavigation");tabs_->setAccessibleName(putgd::strings::ui::main_window::main_navigation());for(const auto& label:{putgd::strings::ui::main_window::history(),putgd::strings::ui::main_window::destinations(),putgd::strings::ui::main_window::settings()})tabs_->addTab(label);if(!Theme::silver())header->setCentre(tabs_);
 // The command band (council 2026-12-02): ten action buttons in the tray's four groups, Capture │ Edit/Record │ Copy │
 // Upload/Make (Settings::actionTable), one label set at every width. One row when it fits; else whole groups wrap
 // onto as many rows as they need (fitBand). No label shortens, hides or folds into a menu.
 band_=new QWidget(chrome);band_->setObjectName("commandBand");band_->setAccessibleName(putgd::strings::ui::main_window::capture_upload_actions());band_->installEventFilter(this);
 bandBox_=new QVBoxLayout(band_);bandBox_->setContentsMargins(space(Space::m),space(Space::s),space(Space::m),space(Space::s));bandBox_->setSpacing(space(Space::s));chromeBox->addWidget(band_);
 for(int group=0;group<4;++group){auto* box=new QWidget(band_);box->setObjectName(QStringLiteral("commandBandGroup%1").arg(group));auto* row=new QHBoxLayout(box);row->setContentsMargins(0,0,0,0);row->setSpacing(space(Space::s));bandGroups_<<box;}
 for(int i=0;i<3;++i){auto* rule=Ui::rule(band_,Qt::Vertical);rule->setObjectName("commandBandDivider");rule->setFixedHeight(Ui::scaled(20));bandDividers_<<rule;}
 // One row layout per group at most; fitBand fills them.
 for(int i=0;i<4;++i){auto* row=new QHBoxLayout;row->setContentsMargins(0,0,0,0);row->setSpacing(space(Space::s));bandBox_->addLayout(row);bandRows_<<row;}
 const QHash<QString,QString> explanations{{"region",putgd::strings::ui::main_window::drag_to_select_a_screen()},{"window",putgd::strings::ui::main_window::capture_the_active_app_window()},{"monitor",putgd::strings::ui::main_window::capture_the_monitor_the_pointer()},{"desktop",putgd::strings::ui::main_window::capture_all_enabled_monitors_including()},{"clipboard",putgd::strings::ui::main_window::upload_copied_local_files_an()},{"edit",putgd::strings::ui::main_window::select_a_screen_region_to()},{"scroll",putgd::strings::ui::main_window::select_a_scrollable_area_scroll()},{"record",putgd::strings::ui::main_window::select_a_screen_region_to_2()},{"text",putgd::strings::ui::main_window::select_a_screen_region_copy()},{"copyimage",putgd::strings::ui::main_window::copy_a_selected_regions_image()},{"album",putgd::strings::ui::main_window::put_images_into_one_album()},{"upload-files",putgd::strings::ui::main_window::choose_files_on_computer_to()}};
 explanations_=explanations;
 const auto actionHelp=[&]{QStringList help;for(const auto& command:Settings::actionTable())if(!command.barLabel.isEmpty())help<<putgd::strings::ui::main_window::help_item(command.label,explanations.value(command.action));help<<putgd::strings::ui::main_window::help_item_copy_image(Settings::actionLabel(Settings::imageCopyActionName()));help<<putgd::strings::ui::main_window::help_item_upload_files(Settings::actionLabel("upload-files"),explanations.value("upload-files"));help<<QStringList{putgd::strings::ui::main_window::each_button_saves_finished_settings(),putgd::strings::ui::main_window::screen_captures_hide_window_clipboard(),putgd::strings::ui::main_window::store_clear_unfinished_credentials_before(),putgd::strings::ui::main_window::capture_delay_in_the_status(),putgd::strings::ui::main_window::settings_save_share_sets_the(),putgd::strings::ui::main_window::shared_uploads_copy_a_link(),putgd::strings::ui::main_window::select_the_output_summary_in()}.join("\n");return help.join("\n\n");}();
 for(const auto& command:Settings::actionTable()){
  if(command.barLabel.isEmpty())continue;const auto action=command.action;
  auto* button=new CommandButton(bandGroups_.value(command.group));button->setText(QString(command.barLabel).replace('&',QStringLiteral("&&")));button->setFocusPolicy(Qt::StrongFocus);button->setIconSize(QSize(Ui::scaled(Ui::Metric::icon),Ui::scaled(Ui::Metric::icon)));button->setIcon(Ui::icon(glyphs.value(action)));button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);Ui::role(button,action=="region"?"lead":"quiet");button->setObjectName("captureActionButton");button->setProperty("captureAction",action);button->setProperty("glyph",glyphs.value(action));
  // The scope labels (Window, Monitor…) read as the full action to a screen reader.
  button->setAccessibleName(command.label);
  if(action=="region"){
   // The lead's ▾: Repeat last region, on the region route (#1363), and Capture region (encrypted) where the
   // tray shows it (#2079/#2118, OperationService::encryptedRegionEntry).
   auto* options=new QMenu(this);options->setObjectName("captureRegionMenu");
   auto* repeat=options->addAction(Ui::icon("refresh"),Settings::actionLabel(Settings::repeatActionName()));repeat->setObjectName("repeatLastRegion");connect(repeat,&QAction::triggered,this,[this]{const auto reason=unavailableOutput(session_.document(),"region");if(reason.isEmpty())emit actionRequested(Settings::repeatActionName());else showActionFailure("region",{"output_required",reason,{}});});
   auto* encrypted=options->addAction(Ui::icon("lock"),putgd::strings::ui::main_window::capture_region_encrypted());encrypted->setObjectName("captureRegionEncrypted");encrypted->setVisible(false);
   connect(encrypted,&QAction::triggered,this,[this]{
    // Until the destination passed its encrypted-page check, its Encrypted links card opens instead; nothing is captured.
    const auto entry=session_.diagnostics()["capabilities"].toObject()["encryptedRegion"].toObject();const auto profileId=entry["profileId"].toString();
    if(entry["checkRequired"].toBool()&&!profileId.isEmpty()){showDestination(profileId);settings_->showEncryptedLinks(profileId);return;}
    const auto reason=unavailableOutput(session_.document(),"region");if(reason.isEmpty())emit encryptedActionRequested("region");else showActionFailure("region",{"output_required",reason,{}});});
   button->setMenu(options);button->setPopupMode(QToolButton::MenuButtonPopup);
  }
  if(action=="edit"){
   // The button captures a region to edit. Its menu starts Capture scrolling
   // region & edit (#2183), or edits an image that already exists, which starts no
   // capture and stays usable when region capture is not. A dropped PNG or
   // JPEG does the same.
   editButton_=button;button->setAcceptDrops(true);button->installEventFilter(this);
   auto* sources=new QMenu(this);sources->setObjectName("editSourceMenu");
   // #2183: Capture scrolling region & edit captures a scrolling region for the editor, on the edit route.
   {auto* scroll=sources->addAction(Ui::icon("scroll"),Settings::actionLabel(Settings::scrollEditActionName()).replace('&',QStringLiteral("&&")));scroll->setObjectName("editScrollingRegion");
    connect(scroll,&QAction::triggered,this,[this]{const auto reason=unavailableOutput(session_.document(),"edit");if(reason.isEmpty())emit actionRequested(Settings::scrollEditActionName());else showActionFailure("edit",{"output_required",reason,{}});});
    sources->addSeparator();sources->setToolTipsVisible(true);}
   connect(sources->addAction(Ui::icon("clipboard"),putgd::strings::ui::main_window::edit_clipboard_image()),&QAction::triggered,this,[this]{emit editRequested("clipboard",{});});
   connect(sources->addAction(Ui::icon("images"),putgd::strings::ui::main_window::edit_an_image_file()),&QAction::triggered,this,&MainWindow::chooseImageToEdit);
   button->setMenu(sources);button->setPopupMode(QToolButton::MenuButtonPopup);
  }
  if(action==Settings::textActionName()){
   // Copy image from region (#2178): the picture to the clipboard and nowhere else, so no output is needed.
   auto* copies=new QMenu(this);copies->setObjectName("copyTextMenu");copies->setToolTipsVisible(true);
   auto* copyImage=copies->addAction(Ui::icon("copy-image"),Settings::actionLabel(Settings::imageCopyActionName()));copyImage->setObjectName("copyRegionImage");copyImage->setToolTip(explanations.value(Settings::imageCopyActionName()));connect(copyImage,&QAction::triggered,this,[this]{emit actionRequested(Settings::imageCopyActionName());});
   button->setMenu(copies);button->setPopupMode(QToolButton::MenuButtonPopup);
  }
  if(action=="clipboard"){
   // Upload files…: the file manager's Upload with put.gd from the window. It goes where that entry does, so its
   // menu stays usable without a capture output; the encrypted one shows where the file manager's does.
   auto* uploads=new QMenu(this);uploads->setObjectName("uploadClipboardMenu");uploads->setToolTipsVisible(true);
   auto* files=uploads->addAction(Ui::icon("upload"),Settings::actionLabel("upload-files"));files->setObjectName("uploadFiles");files->setToolTip(explanations.value("upload-files"));connect(files,&QAction::triggered,this,[this]{emit uploadFilesRequested(false);});
   auto* encrypted=uploads->addAction(Ui::icon("lock"),putgd::strings::ui::main_window::upload_encrypted_files());encrypted->setObjectName("uploadEncryptedFiles");encrypted->setVisible(false);connect(encrypted,&QAction::triggered,this,[this]{emit uploadFilesRequested(true);});
   button->setMenu(uploads);button->setPopupMode(QToolButton::MenuButtonPopup);
  }
  if(action=="album"){
   // Make an album opens the composer on the unfinished album; its menu and dropped files add images to it.
   // Neither needs a destination: nothing uploads before Share.
   albumButton_=button;button->setAcceptDrops(true);button->installEventFilter(this);
   auto* album=new QMenu(this);album->setObjectName("albumMenu");
   auto* images=album->addAction(Ui::icon("images"),Settings::actionLabel("album-images"));images->setObjectName("albumFromImages");connect(images,&QAction::triggered,this,&MainWindow::albumImagesRequested);
   button->setMenu(album);button->setPopupMode(QToolButton::MenuButtonPopup);
   connect(button,&QToolButton::clicked,this,&MainWindow::pageDraftRequested);
  }
  else connect(button,&QToolButton::clicked,this,[this,action]{const auto reason=action==Settings::textActionName()?QString{}:unavailableOutput(session_.document(),action);if(reason.isEmpty())emit actionRequested(action);else showActionFailure(action,{"output_required",reason,{}});});
  bandGroups_.value(command.group)->layout()->addWidget(button);actionButtons_<<button;
 }
 if(Theme::silver()){
  namespace labels=strings::ui::main_window;
  const QHash<QString,QString> names{{"edit",labels::short_edit()},{"record",labels::short_record()},
    {"text",labels::short_text()},{"clipboard",labels::short_upload()},{"album",labels::short_album()}};
  band_->hide();
  auto* row=new QWidget(header);row->setObjectName("silverCommands");
  auto* bar=new QGridLayout(row);bar->setContentsMargins(0,0,0,0);bar->setSpacing(space(Space::xs));
  bar->addWidget(tabs_,0,0);
  // Share spare drag space on both sides of the commands.
  bar->setColumnStretch(1,1);
  bar->setColumnStretch(3,1);
  auto* commands=new QWidget(row);
  commands->setObjectName("silverActions");
  auto* actions=new QHBoxLayout(commands);
  actions->setContentsMargins(0,0,0,0);actions->setSpacing(0);
  bar->addWidget(commands,0,2);
  auto* capture=findChild<QMenu*>("captureRegionMenu");capture->addSeparator();capture->setToolTipsVisible(true);
  auto* sources=editButton_->menu();

  for(auto* button:std::as_const(actionButtons_)){
   const auto id=button->property("captureAction").toString();
   if(Settings::mainCaptureChoices().contains(id)){
    // Promote the real command, keeping its dispatch, shortcut, drop handling and output checks.
    auto* scope=capture->addAction(button->icon(),QString(button->accessibleName()).replace('&',"&&"));
    scope->setData(id);
    connect(scope,&QAction::triggered,button,&QToolButton::click);
    connect(capture,&QMenu::aboutToShow,scope,[scope,button]{
     scope->setIcon(button->icon());scope->setToolTip(button->toolTip());scope->setEnabled(button->isEnabled());
    });
    if(button!=editButton_){
     button->setText(button->accessibleName());
     button->setMenu(capture);button->setPopupMode(QToolButton::MenuButtonPopup);
    }
   }
   if(names.contains(id)){
    button->setText(names.value(id));
    if(button->menu())button->setProperty("uiAttachedChevron",true);
   }
   button->setProperty("uiTight",true);actions->addWidget(button);button->show();
  }
  auto* editSources=capture->addAction(Ui::icon("edit"),labels::short_edit());
  editSources->setMenu(sources);
  // The gap follows the visible primary button, including when Edit takes its place.
  auto* gap=new QWidget(commands);gap->setFixedWidth(captureGap());
  const auto choosePrimary=[this,actions,gap,capture,sources,editSources]{
   const auto choice=session_.document()["preferences"].toObject()["mainCaptureAction"].toString("region");
   const auto primary=Settings::mainCaptureChoices().contains(choice)?choice:QStringLiteral("region");
   if(capture->property("primary")==primary)return;
   capture->setProperty("primary",primary);
   for(auto* row:capture->actions())if(row->data().isValid())row->setVisible(row->data()!=primary);
   const bool editing=primary=="edit";
   editSources->setVisible(editing);
   editButton_->setMenu(editing?capture:sources);
   editButton_->setProperty("uiAttachedChevron",!editing);
   editButton_->setText(editing?editButton_->accessibleName():labels::short_edit());
   actions->removeWidget(gap);
   actions->insertWidget(actions->indexOf(editButton_)+(editing?1:0),gap);
   for(auto* button:std::as_const(actionButtons_)){
    const auto id=button->property("captureAction").toString();
    if(!Settings::mainCaptureChoices().contains(id))continue;
    const bool lead=id==primary;
    button->setProperty("inlineOutput",lead?QVariant(QString{}):QVariant{});
    Ui::role(button,lead?"lead":"quiet");
    button->setVisible(lead||button==editButton_);
   }
  };
  choosePrimary();
  connect(&session_,&UiSession::accepted,this,choosePrimary);
  header->setLeading(row);
  header->installEventFilter(this);
 }
 connect(&session_,&UiSession::pageDraftChanged,this,&MainWindow::refreshCommands);
 connect(&session_,&UiSession::accepted,this,&MainWindow::refreshCommands);
 connect(helpAction,&QAction::triggered,this,[this,actionHelp]{Ui::showHelp(putgd::strings::ui::main_window::how_capture_actions_work(),actionHelp,this);});
 outputWarning_=new Ui::Surface("surface",Qt::BottomEdge,center);outputWarning_->setObjectName("commandOutputWarning");auto* warningRow=new QHBoxLayout(outputWarning_);warningRow->setContentsMargins(space(Space::l),space(Space::s),space(Space::m),space(Space::s));warningRow->setSpacing(space(Space::m));outputWarningText_=new QLabel(outputWarning_);outputWarningText_->setObjectName("commandOutputWarningText");outputWarningText_->setTextFormat(Qt::PlainText);outputWarningText_->setWordWrap(true);outputWarningText_->installEventFilter(this);Ui::role(outputWarningText_,"body");auto* warningGlyph=new QLabel(outputWarning_);warningGlyph->setObjectName("commandOutputWarningGlyph");auto refreshGlyph=[warningGlyph]{const int size=Ui::scaled(18);warningGlyph->setFixedSize(size,size);warningGlyph->setPixmap(Ui::icon("alert",Theme::current().warning).pixmap(size,size));};connect(&Theme::Notifier::instance(),&Theme::Notifier::changed,warningGlyph,refreshGlyph);refreshGlyph();warningRow->addSpacing(warningGlyph->width()+space(Space::m));warningRow->addWidget(outputWarningText_,1,Qt::AlignVCenter);auto* chooseOutput=new QPushButton(putgd::strings::ui::main_window::change_output(),outputWarning_);chooseOutput->setObjectName("chooseCommandOutput");chooseOutput->setToolTip(putgd::strings::ui::main_window::open_settings_save_share_to());warningRow->addWidget(chooseOutput);connect(chooseOutput,&QPushButton::clicked,this,[this]{navigate("settings");QStringList affected;for(const auto& action:Settings::presentationOrder())if(!unavailableOutput(session_.document(),action).isEmpty())affected<<action;settings_->showCaptureSettings(affected);});if(Theme::silver()){
  auto* dismiss=Ui::toolButton({},{},"quiet",outputWarning_);
  dismiss->setObjectName("dismissCommandOutputWarning");
  dismiss->setIcon(Ui::chromeIcon("close"));
  dismiss->setAccessibleName(putgd::strings::ui::main_window::dismiss());
  dismiss->setToolTip(dismiss->accessibleName());
  warningRow->addWidget(dismiss);
  connect(dismiss,&QToolButton::clicked,this,[this]{
   outputWarning_->setProperty("dismissed",true);
   outputWarning_->hide();
  });
 }
 layout->addWidget(outputWarning_);connect(&session_,&UiSession::accepted,this,&MainWindow::updateAvailability);updateAvailability();
 // Edit an image file… whose chooser could not open: the reason under the band
 // that holds the action, with Try again. A cancel shows nothing.
 chooserFailure_=new Ui::Surface("surface",Qt::BottomEdge,center);chooserFailure_->setObjectName("editImageChooserFailure");{auto* row=new QHBoxLayout(chooserFailure_);row->setContentsMargins(space(Space::l),space(Space::s),space(Space::m),space(Space::s));row->setSpacing(space(Space::m));
  chooserError_=new QLabel(chooserFailure_);chooserError_->setObjectName("editImageChooserError");chooserError_->setTextFormat(Qt::PlainText);chooserError_->setWordWrap(true);row->addWidget(chooserError_,1);
  auto* retry=new QPushButton(putgd::strings::ui::main_window::again(),chooserFailure_);retry->setObjectName("retryEditImageChooser");row->addWidget(retry);connect(retry,&QPushButton::clicked,this,[this]{if(retryChooser_)retryChooser_();else chooseImageToEdit();});
  auto* dismiss=Ui::toolButton({},{},"quiet",chooserFailure_);dismiss->setObjectName("dismissEditImageChooserFailure");dismiss->setIcon(Ui::chromeIcon("close"));dismiss->setAccessibleName(putgd::strings::ui::main_window::dismiss());dismiss->setToolTip(putgd::strings::ui::main_window::dismiss());row->addWidget(dismiss);connect(dismiss,&QToolButton::clicked,chooserFailure_,&QWidget::hide);}
 layout->addWidget(chooserFailure_);chooserFailure_->hide();
 pages_=new QStackedWidget;pages_->setObjectName("mainPages");layout->addWidget(pages_,1);history_=new HistoryWindow(session_,pages_);pages_->addWidget(history_);
 // Keep the navigation indexes stable without constructing hidden Settings and
 // destination controls for a History-only visit (#558).
 pages_->addWidget(new QWidget(pages_));pages_->addWidget(new QWidget(pages_));
 connect(tabs_,&QTabBar::currentChanged,this,[this](int row){if(settings_)settings_->clearCompletedFeedback();if(row>0)settings();pages_->setCurrentIndex(row);if(row==1)settings_->activateDestinations();updateAvailability();emit viewStateChanged();});
 connect(history_,&HistoryWindow::viewStateChanged,this,&MainWindow::viewStateChanged);connect(history_,&HistoryWindow::activityChanged,this,&MainWindow::refreshCommands);connect(history_,&HistoryWindow::editRequested,this,&MainWindow::editRequested);connect(history_,&HistoryWindow::chooseImageRequested,this,&MainWindow::chooseImageToEdit);
 connect(history_,&HistoryWindow::pageDraftAdded,this,&MainWindow::pageDraftAdded);connect(history_,&HistoryWindow::pageDraftRequested,this,&MainWindow::pageDraftRequested);connect(history_,&HistoryWindow::pageEditRequested,this,&MainWindow::pageEditRequested);
 setStatusBar(new StatusBand(this));
 auto* statusContent=new QWidget;statusContent->setObjectName("statusContent");statusContent->installEventFilter(this);auto* statusRow=new QHBoxLayout(statusContent);statusRow->setContentsMargins(0,0,0,0);statusRow->setSpacing(space(Space::s));statusBar()->addWidget(statusContent,1);
 // One output control; the popup owns the per-action details and navigation.
 auto* outputGroup=outputGroup_=new QWidget;outputGroup->setObjectName("captureOutputGroup");auto* outputRow=new QHBoxLayout(outputGroup);outputRow->setContentsMargins(0,0,0,0);outputRow->setSpacing(0);
 destination_=new OutputButton(outputGroup);destination_->setFocusPolicy(Qt::StrongFocus);Ui::role(destination_,"quiet");destination_->setObjectName("captureOutputSummary");destination_->setToolButtonStyle(Qt::ToolButtonTextOnly);destination_->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Preferred);destination_->setMinimumWidth(Ui::scaled(120));destination_->setPopupMode(QToolButton::InstantPopup);outputRow->addWidget(destination_,1);outputRow->addStretch(0);
 auto* outputMenu=new QMenu(destination_);outputMenu->setObjectName("captureOutputMenu");destination_->setMenu(outputMenu);
 auto* outputRows=new QWidgetAction(outputMenu);outputRows->setObjectName("captureOutputRows");auto* outputBody=new QWidget;outputBody->setFocusPolicy(Qt::NoFocus);auto* outputGrid=new QGridLayout(outputBody);outputGrid->setContentsMargins(space(Space::m),space(Space::m),space(Space::m),space(Space::m));outputGrid->setSpacing(space(Space::s));outputRows->setDefaultWidget(outputBody);outputMenu->addAction(outputRows);connect(outputMenu,&QMenu::aboutToShow,outputMenu,[outputMenu]{populateOutputRows(outputMenu);});outputMenu->addSeparator();auto* changeOutput=outputMenu->addAction(putgd::strings::ui::main_window::change_output());changeOutput->setObjectName("changeCaptureOutput");
 statusRow->addWidget(outputGroup,1);
 // The capture delay (#1363), on every page: the radio group the tray's Capture
 // delay submenu shows. It never elides; accented while a delay is set.
 delay_=new OutputButton(statusContent);delay_->setObjectName("captureDelayControl");delay_->setFocusPolicy(Qt::StrongFocus);delay_->setToolButtonStyle(Qt::ToolButtonTextOnly);delay_->setPopupMode(QToolButton::InstantPopup);delay_->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Preferred);
 {auto* delays=new QMenu(delay_);delays->setObjectName("captureDelayMenu");delay_->setMenu(delays);auto* group=new QActionGroup(delays);
  for(const int seconds:Settings::captureDelayChoices()){
   auto* choice=delays->addAction(commandtext::delayChoice(seconds));choice->setCheckable(true);choice->setData(seconds);choice->setObjectName(QStringLiteral("captureDelay%1").arg(seconds));group->addAction(choice);
   connect(choice,&QAction::triggered,this,[this,seconds]{
    auto document=session_.document();auto preferences=document["preferences"].toObject();
    if(preferences["captureDelaySeconds"].toInt()==seconds)return;
    preferences["captureDelaySeconds"]=seconds;document["preferences"]=preferences;
    session_.saveAsync(document,session_.revision(),[this](Result result){updateDelay();if(!result)showActionFailure("region",result.error);});
   });
  }
  auto* hotkeys=delays->addAction(commandtext::hotkeysImmediate());hotkeys->setObjectName("captureDelayHotkeys");hotkeys->setEnabled(false);hotkeys->setProperty("visualRole","information");}
 statusRow->addWidget(delay_);
 if(Theme::silver()){
  auto* capture=findChild<QMenu*>("captureRegionMenu");
  capture->addSeparator();
  capture->addMenu(outputMenu);
  capture->addMenu(delay_->menu());
  statusBar()->hide();
 }
 // When the output summary is hidden (Settings → Save & share), the remaining status
 // items stay together at the right instead of spreading across the band.
 statusRow->addStretch(0);updateAvailability();
 // The running build, from the resident identity About also shows. Stable and
 // nightly builds link to their GitHub release; development builds are text.
 version_=new QLabel;version_->setObjectName("appVersion");version_->setTextFormat(Qt::PlainText);Ui::role(version_,"meta");
 versionLink_=new StatusLink;versionLink_->setObjectName("appVersionLink");Ui::role(versionLink_,"version");versionLink_->setCursor(Qt::PointingHandCursor);
 auto* versionGroup=new QWidget;versionGroup->setObjectName("appVersionGroup");auto* versionLayout=new QHBoxLayout(versionGroup);versionLayout->setContentsMargins(0,0,0,0);versionLayout->addWidget(versionLink_);
 auto* versionNotice=new Ui::Surface("surface",Qt::BottomEdge,center);versionNotice->setObjectName("appVersionNotification");auto* noticeRow=new QHBoxLayout(versionNotice);noticeRow->setContentsMargins(space(Space::l),space(Space::s),space(Space::m),space(Space::s));noticeRow->setSpacing(space(Space::m));
 auto* versionBrowser=new Ui::BrowserFeedback(versionNotice);versionBrowser->setObjectName("appVersionBrowserFeedback");auto* feedbackLayout=versionBrowser->layout();delete feedbackLayout;auto* feedbackRow=new QHBoxLayout(versionBrowser);feedbackRow->setContentsMargins(0,0,0,0);feedbackRow->setSpacing(space(Space::m));feedbackRow->addWidget(versionBrowser->findChild<QLabel*>(),1);auto* copyRelease=versionBrowser->findChild<QPushButton*>();copyRelease->setText(putgd::strings::ui::main_window::copy_release_link());copyRelease->setObjectName("copyReleaseLink");feedbackRow->addWidget(copyRelease);noticeRow->addWidget(versionBrowser,1);
 auto* dismissVersion=Ui::toolButton({},{},"quiet",versionNotice);dismissVersion->setObjectName("dismissVersionNotification");dismissVersion->setIcon(Ui::chromeIcon("close"));dismissVersion->setAccessibleName(putgd::strings::ui::main_window::dismiss_release_link_notification());dismissVersion->setToolTip(putgd::strings::ui::main_window::dismiss());noticeRow->addWidget(dismissVersion);connect(dismissVersion,&QToolButton::clicked,versionBrowser,&Ui::BrowserFeedback::clear);versionBrowser->installEventFilter(this);versionNotice->hide();layout->insertWidget(layout->indexOf(pages_),versionNotice);
 connect(versionLink_,&QPushButton::clicked,this,[this,versionBrowser]{if(const auto url=releaseLink(session_.build()).url;url.isValid())host::openLink(url,versionBrowser->opening(url));});
 auto updateVersion=[this,versionBrowser]{
  const auto link=releaseLink(session_.build());const auto name=putgd::strings::ui::main_window::version_name(link.version);const auto page=putgd::strings::ui::main_window::version_page(link.version);
  version_->setText(link.version);version_->setAccessibleName(name);version_->setToolTip(name);
  versionLink_->setText(link.version);versionLink_->setAccessibleName(name);versionLink_->setAccessibleDescription(page);versionLink_->setToolTip(page);versionLink_->setVisible(!link.url.isEmpty());if(versionLink_->property("browserUrl").toUrl()!=link.url){versionBrowser->clear();versionLink_->setProperty("browserUrl",link.url);}updateSaveStatus();
 };
 connect(&session_,&UiSession::statusChanged,this,updateVersion);updateVersion();
 // A newer version, from the resident's daily check (#293): it opens
 // General → Updates, which has the download.
 updateLink_=new StatusLink(Ui::icon("download"),putgd::strings::ui::main_window::update_available());updateLink_->setObjectName("updateAvailable");Ui::role(updateLink_,"version");updateLink_->setCursor(Qt::PointingHandCursor);updateLink_->hide();
 connect(updateLink_,&QPushButton::clicked,this,[this]{navigate("settings");settings_->showUpdates();});
 auto updateAvailable=[this]{
  const auto update=session_.diagnostics()["update"].toObject();const auto result=update["result"].toObject();
  const bool available=update["supported"].toBool()&&result["updateAvailable"].toBool();
  updateLink_->setToolTip(putgd::strings::ui::main_window::update_tooltip(result["latest"].toString()));
  updateLink_->setAccessibleName(putgd::strings::ui::main_window::update_name(result["latest"].toString()));updateLink_->setVisible(available);updateSaveStatus();
 };
 connect(&session_,&UiSession::statusChanged,this,updateAvailable);updateAvailable();
 if(Theme::silver()){
  auto* build=new QAction(menu);
  menu->insertAction(updatesAction,build);
  connect(build,&QAction::triggered,versionLink_,&QPushButton::click);
  connect(menu,&QMenu::aboutToShow,this,[this,build,updatesAction]{
   const auto release=releaseLink(session_.build());
   build->setText(putgd::strings::ui::main_window::version_name(release.version));
   build->setVisible(!release.version.isEmpty());
   build->setEnabled(!release.url.isEmpty());
   updatesAction->setText(updateLink_->isHidden()?putgd::strings::ui::main_window::check_updates():updateLink_->text());
  });
 }
 auto updateDestination=[this]{
  // The words the tray's Capture output submenu uses (commandtext::outputSummary).
  const auto summary=commandtext::outputSummary(session_.document());
  if(Theme::silver())destination_->menu()->setTitle(QString(summary.band).replace('&',QStringLiteral("&&")));
  fitBand();destination_->setProperty("fullOutputSummary",summary.band);updateOutputSummary();
  auto* rows=destination_->menu()->findChild<QAction*>("captureOutputRows");rows->setProperty("outputRows",summary.rows);{QVariantList parts;for(const auto& part:summary.parts)parts.append(QStringList{part.names}+part.segments);rows->setProperty("outputParts",parts);}rows->setProperty("outputExceptions",summary.exceptions);rows->setText(summary.rows.join("\n"));populateOutputRows(destination_->menu());
  destination_->setAccessibleName(summary.band);destination_->setAccessibleDescription(summary.rows.join("\n"));destination_->setToolTip(summary.rows.join("\n"));updateDelay();updateSaveStatus();
 };
 connect(changeOutput,&QAction::triggered,this,[this]{navigate("settings");settings_->showCaptureSettings();});
 connect(history_,&HistoryWindow::captureSettingsRequested,changeOutput,&QAction::trigger);
 connect(history_,&HistoryWindow::localCopySettingsRequested,this,&MainWindow::showLocalCopySettings);
 connect(history_,&HistoryWindow::otherUploadsRequested,this,[this](const QString& id){showDestination(id);settings_->showOtherUploads(id);});
 // History's Open error log, and its Open destination settings for a file's destination (#1753).
 connect(history_,&HistoryWindow::errorLogRequested,this,&MainWindow::showErrorLog);
 connect(history_,&HistoryWindow::destinationSettingsRequested,this,&MainWindow::showDestination);
 explanation_=new QLabel(putgd::strings::ui::main_window::settings_save_automatically());explanation_->setObjectName("autosaveExplanation");Ui::role(explanation_,"meta");statusRow->addWidget(explanation_);
 // Autosave describes the Destinations and Settings pages, not History.
 connect(tabs_,&QTabBar::currentChanged,this,[this]{updateSaveStatus();});
 saveStatus_=Theme::silver()?Ui::floatingFeedback(pages_):new QLabel;saveStatus_->setObjectName("autosaveStatus");saveStatus_->setAccessibleName(putgd::strings::ui::main_window::settings_save_status());saveStatus_->setTextFormat(Qt::PlainText);Ui::role(saveStatus_,"meta");if(!Theme::silver())statusRow->addWidget(saveStatus_);
 for(auto* widget:QWidgetList{explanation_,saveStatus_,updateLink_,version_,versionGroup})if(widget!=saveStatus_||!Theme::silver())widget->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Preferred);
 statusRow->addWidget(updateLink_);statusRow->addWidget(version_);statusRow->addWidget(versionGroup);
 for(auto* control:QList<QWidget*>{destination_,delay_,version_,versionLink_,updateLink_,explanation_,saveStatus_}){control->setProperty("uiStatus",true);Ui::role(control,control->property("visualRole").toByteArray().constData());}
 connect(&session_,&UiSession::accepted,this,[this,updateDestination]{updateDestination();updateSaveStatus();});
 const auto currentGaps=[this]{QString gaps;auto actions=Settings::presentationOrder();actions<<Settings::textActionName()<<Settings::imageCopyActionName();for(const auto& action:std::as_const(actions))gaps+=unavailableSource(session_.diagnostics(),action)+'\n';
  // A hotkey the desktop now confirms differently changes the rows' shortcut column and the tooltips too.
  {const auto document=session_.document();for(const auto& action:Settings::shortcutOrder())gaps+=shownHotkey(session_.diagnostics(),action,Settings::effectiveAction(document,action)["shortcut"].toString())+'\n';}
  // So do the encrypted ▾ entries, which show where the resident says the tray's do.
  {const auto capabilities=session_.diagnostics()["capabilities"].toObject();gaps+=QString::fromUtf8(QJsonDocument(QJsonObject{{"region",capabilities["encryptedRegion"]},{"files",capabilities["uploadFiles"].toObject()["encryptedEntry"].toObject()["shown"]}}).toJson(QJsonDocument::Compact));}return gaps;};
 // Seeded now: the first snapshot is not a change, and rebuilding an open popup for it re-lays out its labels (#1303).
 sourceGaps_=currentGaps();
 connect(&session_,&UiSession::statusChanged,this,[this,updateDestination,currentGaps]{
  // Every resident snapshot (progress, history) fires statusChanged; rebuild the output popup only when a capture gap changed.
  const auto gaps=currentGaps();
  // The buttons first (badge, tooltip, description), then the per-action output lines on top.
  if(gaps==sourceGaps_)return;sourceGaps_=gaps;refreshCommands();updateDestination();});
 updateDestination();refreshCommands();updateSaveStatus();tabs_->setCurrentIndex(0);Ui::styleWindow(*this);
 orderNavigation(header,tabs_,actionButtons_,band_);
 connect(&Theme::Notifier::instance(),&Theme::Notifier::changed,this,[this,updateDestination]{QTimer::singleShot(0,this,[this,updateDestination]{updateDestination();refreshCommands();});});installEventFilter(this);
}
SettingsWindow* MainWindow::settings(){
 if(settings_)return settings_;
 settings_=new SettingsWindow(session_,pages_);
 auto* destinations=pages_->widget(1);auto* preferences=pages_->widget(2);
 pages_->removeWidget(destinations);pages_->removeWidget(preferences);delete destinations;delete preferences;
 pages_->addWidget(settings_->destinationsPage());pages_->addWidget(settings_);
 orderNavigation(findChild<Ui::WindowHeader*>("windowHeader"),tabs_,actionButtons_,band_);
 // New combo popup containers need the same themed delegate/margin refresh
 // that the original eager tree received when the main style was applied.
 Ui::styleWindow(*this);
 connect(settings_,&SettingsWindow::viewStateChanged,this,[this]{updateSaveStatus();updateAvailability();emit viewStateChanged();});
 connect(settings_,&SettingsWindow::actionRequested,this,&MainWindow::actionRequested);
 connect(settings_,&SettingsWindow::quitRequested,this,&MainWindow::quitRequested);
 connect(settings_,&SettingsWindow::destinationsRequested,this,[this]{navigate("destinations");});
 connect(settings_,&SettingsWindow::localCopiesRequested,this,&MainWindow::showLocalCopySettings);
 connect(settings_,&SettingsWindow::destinationSettingsRequested,this,&MainWindow::showDestination);
 connect(settings_,&SettingsWindow::historyItemRequested,this,[this](const QString& historyId){navigate("history");history_->showItem(historyId);});
 emit settingsCreated(settings_);
 updateSaveStatus();return settings_;
}
void MainWindow::updateOutputSummary(){
 if(!destination_)return;destination_->setText(destination_->property("fullOutputSummary").toString().replace('&',QStringLiteral("&&")));
}
// One bounded line: a conflict or a refused save reads "Changes not saved" (the
// page's banner explains it and offers Reload or Retry), and the band never
// says settings save automatically while they don't.
void MainWindow::updateSaveStatus(){
 if(!saveStatus_||!explanation_)return;
 const auto text=settings_?settings_->autosaveText():QString();const bool unsaved=settings_&&settings_->changesUnsaved();
 const auto feedback=Theme::silver()?(unsaved?QString{}:text):unsaved?putgd::strings::ui::main_window::changes_not_saved():text;
 if(Theme::silver()){
  if(saveStatus_->property("lastPrompt").toString()!=feedback){
   saveStatus_->setProperty("lastPrompt",feedback);
   Ui::feedback(saveStatus_,feedback);
  }
  return;
 }
 // Council 22: the page's banner carries the warning; this line stays in the band's secondary ink.
 if(saveStatus_->text()!=feedback||saveStatus_->property("feedbackTone").toString()!="neutral")Ui::feedback(saveStatus_,feedback);
 saveStatus_->setToolTip(unsaved?text:QString());saveStatus_->setAccessibleDescription(unsaved?text:QString());
 if(updateLink_){const auto update=session_.diagnostics()["update"].toObject();updateLink_->setVisible(update["supported"].toBool()&&update["result"].toObject()["updateAvailable"].toBool());}
 // "Settings save automatically" is the band's least important line: it gives
 // way before the output summary has to elide (narrow windows, large text).
 const auto* content=findChild<QWidget*>("statusContent");auto* row=content->layout();const int gap=row->spacing();
 const auto link=releaseLink(session_.build());auto* versionGroup=findChild<QWidget*>("appVersionGroup");
 // Nested layouts can require more than their text advances, especially after
 // a font change. Use Qt's effective item sizes and leave one grid gap spare.
 int needed=row->contentsMargins().left()+row->contentsMargins().right(),count=0;
 for(int i=0;i<row->count();++i){auto* item=row->itemAt(i);auto* widget=item->widget();if(!widget||widget->isHidden()||widget==explanation_||widget==version_||widget==versionGroup)continue;needed+=item->sizeHint().expandedTo(item->minimumSize()).width()+(count++?gap:0);}
 const auto width=[](QWidget* widget){return widget->sizeHint().expandedTo(widget->minimumSizeHint()).expandedTo(widget->minimumSize()).width();};
 const int versionWidth=width(link.url.isEmpty()?static_cast<QWidget*>(version_):versionGroup),available=content->contentsRect().width()-space(Space::s);
 const bool versionRoom=!unsaved&&!link.version.isEmpty()&&needed+versionWidth+(count?gap:0)<=available;
 version_->setVisible(versionRoom&&!link.version.isEmpty()&&link.url.isEmpty());versionGroup->setVisible(versionRoom&&!link.url.isEmpty());
 // The explanation goes first: it never shows while the version had to give way.
 explanation_->setVisible(tabs_->currentIndex()>0&&!unsaved&&(versionRoom||link.version.isEmpty())&&needed+(versionRoom?versionWidth+gap:0)+width(explanation_)+gap<=available);
}
// One label set at every width: one row when it fits, else whole groups wrap
// onto as many rows as they need, in the same reading order. The window is
// never narrower than the widest group, so no label shortens, hides or folds.
QList<int> MainWindow::bandPlan(const QList<int>& groups,int divider,int available){
 // Filled from the last group back, so the fewest rows hold whole groups and the first row keeps the lead's
 // group on its own when two rows are needed (Capture, then Edit/Record, Copy and Upload/Make).
 QList<int> starts;int width=0;
 for(int group=groups.size()-1;group>=0;--group){
  const int next=width?width+divider+groups[group]:groups[group];
  if(width&&next>available){starts.prepend(group+1);width=groups[group];}else width=next;
 }
 starts.prepend(0);return starts;
}
void MainWindow::fitBand(){
 if(!band_||fittingBand_)return;fittingBand_=true;
 if(Theme::silver()){
  auto* row=findChild<QWidget*>("silverCommands");
  if(row){
   auto* bar=static_cast<QGridLayout*>(row->layout());
   auto* header=findChild<Ui::WindowHeader*>("windowHeader");
   auto* commands=findChild<QWidget*>("silverActions");
   auto* chrome=findChild<QWidget*>("mainChrome");
   const auto buttons=commands->findChildren<QToolButton*>("captureActionButton",Qt::FindDirectChildrenOnly);
   const int nav=tabs_->sizeHint().width()+bar->spacing()*2;
   // Only the top row owes space to the window controls. The second row can
   // use the whole width without pushing the title buttons between rows.
   int controls=header->layout()->contentsMargins().left()+header->layout()->contentsMargins().right()+32;
   for(auto* tool:header->findChildren<QToolButton*>())
    if(!tool->isHidden()&&!row->isAncestorOf(tool))controls+=tool->sizeHint().width()+4;
   auto fit=[&](int count){
    int total=captureGap();
    for(auto* button:buttons){
     if(button->isHidden())continue;
     const auto mode=count-->0?Qt::ToolButtonTextBesideIcon:Qt::ToolButtonIconOnly;
     if(button->toolButtonStyle()!=mode)button->setToolButtonStyle(mode);
     total+=button->sizeHint().width();
    }
    return total;
   };
   const bool wrap=fit(1)+nav+controls>width();
   const int inset=space(Space::l);
   const int budget=width()-(wrap?2*inset:nav+controls);
   // Keep Edit and Record together, then collapse the remaining secondary labels as a group.
   const int kept=editButton_->property("inlineOutput").isValid()?2:3;
   if(fit(int(buttons.size()))>budget&&fit(kept)>budget)fit(1);
   if(!row->property("stacked").isValid()||row->property("stacked").toBool()!=wrap){
    row->setProperty("stacked",wrap);
    header->setProperty("separateWindowButtons",!wrap);
    header->update();
    QPointer<QWidget> focused=commands->focusWidget();
    const bool restore=focused&&focused->hasFocus();
    if(wrap){
     commands->layout()->setContentsMargins(inset,0,inset,space(Space::s));
     static_cast<QVBoxLayout*>(chrome->layout())->addWidget(commands,0,Qt::AlignHCenter);
    }else{
     commands->layout()->setContentsMargins(0,0,0,0);
     bar->addWidget(commands,0,2);
    }
    commands->show();
    orderNavigation(header,tabs_,actionButtons_,band_);
    if(restore)focused->setFocus(Qt::OtherFocusReason);
   }
   header->setFixedHeight(qMax(tabs_->sizeHint().height(),wrap?Ui::scaled(32):commands->sizeHint().height())+inset);
  }
  fittingBand_=false;return;
 }
 // A short window keeps one 4 px inset around the measured navigation track.
 if(auto* header=findChild<Ui::WindowHeader*>("windowHeader"))header->setFixedHeight(height()<Ui::scaled(720)?qMax(Ui::scaled(48),tabs_->sizeHint().height()+2*space(Space::xs)):Ui::scaled(Ui::Metric::header));
 for(auto* button:std::as_const(actionButtons_))button->setMinimumWidth(button->sizeHint().width());
 const auto margins=bandBox_->contentsMargins();const int gap=space(Space::s),edges=margins.left()+margins.right();
 // A divider between two groups on one row, with a gap on each side of it.
 const int divider=gap+bandDividers_.first()->sizeHint().width()+gap;
 QList<int> groups;int widest=0,sum=0;for(auto* group:std::as_const(bandGroups_)){group->layout()->invalidate();const int w=group->sizeHint().width();groups<<w;widest=qMax(widest,w);sum+=w;}
 const int oneRow=edges+sum+int(groups.size()-1)*divider;
 setMinimumWidth(qMax(1060,widest+edges));
 const auto starts=bandPlan(groups,divider,qMax(band_->width(),width())-edges);
 if(starts!=bandStarts_){
  bandStarts_=starts;
  for(auto* row:std::as_const(bandRows_))while(auto* item=row->takeAt(0))delete item;
  for(auto* rule:std::as_const(bandDividers_))rule->hide();
  for(int row=0;row<starts.size();++row){
   const int end=row+1<starts.size()?starts[row+1]:int(bandGroups_.size());
   for(int group=starts[row];group<end;++group){
    if(group>starts[row]){auto* rule=bandDividers_[group-1];bandRows_[row]->addWidget(rule,0,Qt::AlignVCenter);rule->show();}
    bandRows_[row]->addWidget(bandGroups_[group]);
   }
   bandRows_[row]->addStretch(1);
  }
 }
 // What the catalog reports (command-band-measurements.json): the one-row width, the widest group and the rows.
 QVariantList measured;for(const int w:std::as_const(groups))measured<<w;
 band_->setProperty("bandWidths",QVariantMap{{"oneRow",oneRow},{"widestGroup",widest+edges},{"rows",int(starts.size())},{"groups",measured}});band_->setProperty("wrapped",starts.size()>1);band_->setProperty("bandRows",int(starts.size()));
 bandBox_->invalidate();fittingBand_=false;
}
void MainWindow::updateDelay(){
 if(!delay_)return;
 const auto preferences=session_.document()["preferences"].toObject();const int delay=preferences["captureDelaySeconds"].toInt();const bool hotkeys=preferences["captureDelayShortcuts"].toBool();
 const auto title=commandtext::delayTitle(delay);
 if(Theme::silver())delay_->menu()->setTitle(title);
 if(delay_->text()!=title)delay_->setText(title);
 // A set delay is the lead role's accent, so it is not missed; none is a quiet status control.
 if(delay_->property("delaySet")!=QVariant(delay>0)||!delay_->property("delaySet").isValid()){delay_->setProperty("delaySet",delay>0);delay_->setProperty("uiStatus",delay==0);Ui::role(delay_,delay>0?"lead":"quiet");}
 for(auto* choice:delay_->menu()->actions())if(choice->isCheckable())choice->setChecked(choice->data().toInt()==delay);
 if(auto* row=delay_->menu()->findChild<QAction*>("captureDelayHotkeys"))row->setVisible(delay>0&&!hotkeys);
 delay_->setAccessibleName(title);
 const auto tip=delay>0?(hotkeys?putgd::strings::ui::main_window::delay_wait_hotkeys(delay):putgd::strings::ui::main_window::delay_wait_not_hotkeys(delay)):putgd::strings::ui::main_window::add_a_countdown_before_captures();
 delay_->setToolTip(tip);delay_->setAccessibleDescription(putgd::strings::ui::main_window::delay_description(tip));
 delay_->setMinimumWidth(delay_->sizeHint().width());
}
// Each action button's state, tooltip and description: availability, its
// hotkey, its output line, the capture delay and a recording's phase.
void MainWindow::refreshCommands(){
 const auto document=session_.document();const auto summary=commandtext::outputSummary(document);const auto defaults=document["captureDefaults"].toObject();
 const int delay=document["preferences"].toObject()["captureDelaySeconds"].toInt();
 QString phase;if(history_)for(const auto& value:history_->activeOperations())if(const auto text=commandtext::recordingPhase(value.toObject());!text.isEmpty())phase=text;
 // Capture region's ▾ rows show their hotkeys in the menu's shortcut column (text after a tab; no
 // key handler is registered). Copy image from region (#2178) also says when the desktop can't select a region.
 // Capture scrolling region & edit (#2183) in Capture region & edit's ▾ likewise, and says when the desktop can't scroll-capture.
 for(const auto& [name,action]:{std::pair{"repeatLastRegion",Settings::repeatActionName()},std::pair{"copyRegionImage",Settings::imageCopyActionName()},std::pair{"editScrollingRegion",Settings::scrollEditActionName()},std::pair{"captureRegionEncrypted",Settings::regionEncryptedActionName()},std::pair{"uploadFiles",Settings::uploadFilesActionName()},std::pair{"uploadEncryptedFiles",Settings::uploadEncryptedActionName()},std::pair{"albumFromImages",Settings::albumImagesActionName()}})
  if(auto* row=findChild<QAction*>(QString::fromLatin1(name))){const auto key=commandtext::hotkeyText(shownHotkey(session_.diagnostics(),action,Settings::effectiveAction(document,action)["shortcut"].toString()));row->setText(Settings::actionLabel(action).replace('&',QStringLiteral("&&"))+(key.isEmpty()?QString{}:"\t"+key));}
 if(auto* copyImage=findChild<QAction*>("copyRegionImage")){
  const auto action=Settings::imageCopyActionName();const auto source=unavailableSource(session_.diagnostics(),action);copyImage->setEnabled(source.isEmpty());
  QStringList tip{explanations_.value(action)};if(!source.isEmpty())tip<<source;if(delay>0)tip<<commandtext::delayTooltip(delay);copyImage->setToolTip(tip.join('\n'));
 }
 if(auto* scrollEdit=findChild<QAction*>("editScrollingRegion")){
  const auto source=unavailableSource(session_.diagnostics(),"scroll");scrollEdit->setEnabled(source.isEmpty());scrollEdit->setToolTip(source);
 }
 // The encrypted entries show where the tray's do: Capture region (encrypted) (#2079/#2118) and the file manager's
 // Upload encrypted with put.gd (#2136), as the resident reports them.
 {const auto capabilities=session_.diagnostics()["capabilities"].toObject();
  if(auto* row=findChild<QAction*>("captureRegionEncrypted"))row->setVisible(capabilities["encryptedRegion"].toObject()["shown"].toBool());
  if(auto* row=findChild<QAction*>("uploadEncryptedFiles"))row->setVisible(capabilities["uploadFiles"].toObject()["encryptedEntry"].toObject()["shown"].toBool());}
 // The unfinished album (amendment 2): its count, or "•" for typed text only, on Make an album; the label stays.
 const int albumItems=session_.pageDraftRows();const bool unfinished=session_.pageDraftExists();
 const auto albumState=unfinished?(albumItems>0?putgd::strings::ui::main_window::unfinished_album(albumItems):putgd::strings::ui::main_window::unfinished_album_no_items_yet()):QString{};
 if(albumButton_){const auto badge=!unfinished?QString{}:albumItems>0?QString::number(albumItems):QStringLiteral("•");if(albumButton_->property("countBadge").toString()!=badge){albumButton_->setProperty("countBadge",badge);albumButton_->update();}}
 for(auto* button:std::as_const(actionButtons_)){
  const auto action=button->property("captureAction").toString();const bool routed=Settings::presentationOrder().contains(action);
  // Make an album has no output or capture: its tooltip and description say what it does (plus any hotkey), or that an album is unfinished.
  // With no destination that can show an album (OperationService::albumEntry), a new one can't start: the
  // button says why, and an unfinished album still opens.
  if(action=="album"){const auto key=commandtext::hotkeyText(shownHotkey(session_.diagnostics(),action,Settings::effectiveAction(document,action)["shortcut"].toString()));const auto entry=session_.diagnostics()["capabilities"].toObject()["album"].toObject();const bool refused=!unfinished&&entry.contains("available")&&!entry["available"].toBool();const auto text=refused?entry["reason"].toString():albumState.isEmpty()?explanations_.value(action):albumState;button->setEnabled(!refused);if(auto* images=findChild<QAction*>("albumFromImages"))images->setEnabled(!refused);button->setAccessibleDescription(text);button->setToolTip(button->accessibleName()+(key.isEmpty()?QString{}:QString(" · ")+key)+"\n"+text);continue;}
  const auto route=Settings::effectiveAction(document,action);const auto key=commandtext::hotkeyText(shownHotkey(session_.diagnostics(),action,route["shortcut"].toString()));
  const auto output=routed?unavailableOutput(document,action):QString{};const auto source=unavailableSource(session_.diagnostics(),action);
  const bool ownOutput=route["destination"]!=defaults["destination"]||route["profileId"]!=defaults["profileId"]||route["publicationMode"]!=defaults["publicationMode"];
  button->setEnabled(true);button->setProperty("captureUnavailable",!(output.isEmpty()?source:output).isEmpty());const bool exception=routed&&ownOutput&&!output.isEmpty()&&unavailableOutput(document,"region").isEmpty();
  button->setProperty("captureBadge",Theme::silver()?exception:!source.isEmpty()||(!output.isEmpty()&&ownOutput));
  if(button->property("inlineOutput").isValid()){
   const auto countdown=delay>0&&Settings::delayableAction(action)?commandtext::delayChoice(delay)+QStringLiteral(" · "):QString{};
   const auto full=commandtext::outputName(document,route);
   QString destination;
   if(route["destination"]=="upload")for(const auto& entry:document["profiles"].toArray()){
    const auto profile=entry.toObject();
    if(profile["id"]==route["profileId"]){destination=profile["label"].toString();break;}
   }
   button->setProperty("inlineOutput",countdown+full);
   button->setProperty("outputDestination",destination);
   button->setProperty("keepsLocal",document["archive"].toObject()["keepUploads"].toBool());
   button->updateGeometry();button->update();fitBand();
  }
  button->setIcon(Ui::icon(button->property("glyph").toString()));
  // Both gaps, as the tooltip lists them, so a screen reader hears why this action can't run.
  QStringList gapList;if(!output.isEmpty())gapList<<output;if(!source.isEmpty())gapList<<source;const auto gaps=gapList.join(' ');
  auto description=gaps.isEmpty()?explanations_.value(action):(action=="edit"?putgd::strings::ui::main_window::edit_unavailable(gaps):action==Settings::textActionName()&&unavailableSource(session_.diagnostics(),Settings::imageCopyActionName()).isEmpty()?putgd::strings::ui::main_window::text_unavailable(gaps):action=="clipboard"?putgd::strings::ui::main_window::clipboard_unavailable(gaps):putgd::strings::ui::main_window::unavailable_reasons(gaps));
  if(routed)description+="\n"+putgd::strings::ui::main_window::output_line(summary.output.value(action));
  // The label stays "Record screen" during a recording; the phase is said here.
  if(action==Settings::recordingActionName()&&!phase.isEmpty())description+="\n"+phase;
  button->setAccessibleDescription(description);
  QStringList tip{button->accessibleName()+(key.isEmpty()?QString{}:QString(" · ")+key)};
  // Copy text has no output line: its tooltip says what it does instead. Record screen says what it does above its output line.
  if(!routed)tip<<explanations_.value(action);else{if(action==Settings::recordingActionName())tip<<explanations_.value(action);tip<<summary.detail.value(action);}
  if(!output.isEmpty())tip<<output;if(!source.isEmpty())tip<<source;
  // Only when Copy image itself can run: the desktop can still refuse it (an older GNOME extension).
  if(action==Settings::textActionName()&&!source.isEmpty()&&unavailableSource(session_.diagnostics(),Settings::imageCopyActionName()).isEmpty())tip<<putgd::strings::ui::main_window::copy_image_from_region_still();
  if(delay>0&&Settings::delayableAction(action))tip<<commandtext::delayTooltip(delay);
  if(action==Settings::recordingActionName()&&!phase.isEmpty())tip<<phase;
  button->setToolTip(tip.join('\n'));
 }
}
void MainWindow::updateAvailability(){
 QStringList unavailable,reasons;int routed=0;bool onlyNoOutput=true;for(auto* button:actionButtons_){if(!Settings::presentationOrder().contains(button->property("captureAction").toString()))continue;++routed;const auto gap=outputGap(session_.document(),button->property("captureAction").toString());if(gap==OutputGap::None)continue;onlyNoOutput&=gap==OutputGap::NoOutput;const auto reason=outputGapText(gap);unavailable<<button->accessibleName();if(!reasons.contains(reason))reasons<<reason;}
 const auto message=unavailable.isEmpty()?QString{}:unavailable.size()==routed?reasons.join(" "):putgd::strings::ui::main_window::choose_output_for(putgd::strings::list(unavailable,putgd::strings::Conjunction::None));if(outputWarningText_->text()!=message)outputWarning_->setProperty("dismissed",false);outputWarningText_->setText(message);outputWarningText_->setAccessibleDescription(putgd::strings::ui::main_window::output_warning_description(message));auto* recovery=findChild<QWidget*>("actionRecoveryNotification");// #2151: Save & share shows the same no-output warning under Destination, so the band hides its pill there.
 const bool capture=tabs_&&tabs_->currentIndex()==2&&settings_&&settings_->currentPage()=="Output";// The band's warning and the recovery notice stay unless the page shows every reason inline: only the
 // no-output reason is said under Destination, never a failing action's own output. Read from the
 // accepted document, as the reasons are, so the page's own refresh order never matters.
 const auto document=session_.document();const auto defaults=document.contains("captureDefaults")?document["captureDefaults"].toObject():Settings::effectiveAction(document,"region");
 const bool defaultHasNoOutput=(defaults["destination"]!="upload"||defaults["profileId"].toString().isEmpty())&&!document["archive"].toObject()["keepUploads"].toBool();
 const bool explained=capture&&defaultHasNoOutput&&!reasons.isEmpty()&&!(settings_&&settings_->changesUnsaved())&&onlyNoOutput;
 if((explained||unavailable.isEmpty())&&recovery&&recovery->property("outputRecovery").toBool())recovery->hide();outputWarning_->setVisible(!outputWarning_->property("dismissed").toBool()&&!(settings_&&settings_->changesUnsaved())&&!explained&&!unavailable.isEmpty()&&!(recovery&&!recovery->isHidden()&&recovery->property("outputRecovery").toBool()));if(outputGroup_)outputGroup_->setVisible(!capture&&!Theme::silver());
}
void MainWindow::showActionFailure(const QString& action,const Error& error){
 const bool output=error.code=="output_required",local=error.code=="archive_failed";
 if(output)showCaptureSettings({action});else if(local)showLocalCopySettings();else {navigate("destinations");const auto route=Settings::effectiveAction(session_.document(),action);auto* profiles=findChild<QListWidget*>("destinationList");const auto destinations=session_.document()["profiles"].toArray();QString provider;for(int i=0;i<destinations.size();++i)if(destinations[i].toObject()["id"]==route["profileId"]){if(profiles)profiles->setCurrentRow(i);provider=destinations[i].toObject()["provider"].toString();}const auto target=(provider=="s3"||provider=="backblaze-b2"||provider=="cloudflare-r2"||provider=="gcs")?QString("s3Bucket"):provider=="proton-drive"?QString("protonFolder"):provider=="google-drive"?QString("gdriveFolder"):provider=="dropbox"?QString("dropboxFolder"):QString("destinationLabel");QTimer::singleShot(0,this,[this,target]{auto* control=findChild<QWidget*>(target);if(!control||!control->isVisible())control=findChild<QWidget*>("destinationLabel");if(control){if(auto* scroll=findChild<QScrollArea*>("destinationScroll"))scroll->ensureWidgetVisible(control,24,24);control->setFocus(Qt::OtherFocusReason);control->setAttribute(Qt::WA_KeyboardFocusChange);}});}
 // A notice like the others: a warning banner with its recovery action and ×, never danger-coloured text (council 22).
 auto* notice=findChild<QWidget*>("actionRecoveryNotification");if(!notice){notice=new Ui::Surface("bg",Qt::BottomEdge,centralWidget());notice->setObjectName("actionRecoveryNotification");auto* row=new QHBoxLayout(notice);row->setContentsMargins(space(Space::m),space(Space::s),space(Space::m),space(Space::s));auto* banner=new Ui::Banner(Ui::Banner::Tone::Warning,{},notice);banner->setObjectName("actionRecoveryBanner");row->addWidget(banner);auto* text=banner->textLabel();text->setObjectName("actionRecoveryError");banner->setAction(QStringLiteral(" "));auto* retry=banner->actionButton();retry->setObjectName("actionRecoveryLink");connect(retry,&QPushButton::clicked,this,[this,retry]{const auto action=retry->property("action").toString(),page=retry->property("page").toString();if(page=="capture")showCaptureSettings({action});else if(page=="local")showLocalCopySettings();else {const Error error{retry->property("code").toString(),retry->property("message").toString(),{}};showActionFailure(action,error);}});banner->setDismissible(true,putgd::strings::ui::main_window::dismiss_action_error());auto* dismiss=banner->dismissButton();dismiss->setObjectName("dismissActionRecovery");connect(dismiss,&QToolButton::clicked,this,[this,notice]{notice->hide();updateAvailability();});auto* box=static_cast<QVBoxLayout*>(centralWidget()->layout());box->insertWidget(box->indexOf(pages_),notice);connect(tabs_,&QTabBar::currentChanged,this,[this,notice]{notice->hide();updateAvailability();});}
 auto* banner=notice->findChild<Ui::Banner*>("actionRecoveryBanner");banner->setText(error.message);auto* retry=notice->findChild<QPushButton*>("actionRecoveryLink");banner->setAction(output?putgd::strings::ui::main_window::change_output():local?putgd::strings::ui::main_window::keep_local_copies():putgd::strings::ui::main_window::review_destination());retry->setProperty("action",action);retry->setProperty("code",error.code);retry->setProperty("message",error.message);retry->setProperty("page",output?"capture":local?"local":"destinations");notice->setProperty("outputRecovery",output);notice->show();updateAvailability();
}
void MainWindow::showErrorLog(const QJsonObject& target){settings();navigate("settings");settings_->showErrorLog(target);}
// Destinations, with this destination selected; the page as it is when it no longer exists.
void MainWindow::showDestination(const QString& profileId){settings();navigate("destinations");settings_->selectDestination(profileId);}
void MainWindow::showCaptureSettings(const QStringList& actions){navigate("settings");settings_->showCaptureSettings(actions);}
void MainWindow::showLocalCopySettings(){navigate("settings");settings_->showLocalCopySettings();}
MainWindow::~MainWindow(){
 if(settings_)disconnect(settings_,nullptr,this,nullptr);disconnect(history_,nullptr,this,nullptr);disconnect(tabs_,nullptr,this,nullptr);disconnect(&session_,nullptr,this,nullptr);
}
bool MainWindow::chooseImageToEdit(){
 auto folder=QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);if(folder.isEmpty())folder=QDir::homePath();
 return chooser_->open({FileDialog::Mode::Open,putgd::strings::core::window::title(putgd::strings::ui::main_window::edit_an_image_file_topic()),folder,{},{{putgd::strings::ui::main_window::images(),{"*.png","*.jpg","*.jpeg"}}}},[this](const FileDialog::Result& result){imageChooserFinished(result);});
}
void MainWindow::imageChooserFinished(const FileDialog::Result& result){
 chooserFinished(result,[this]{chooseImageToEdit();});
 if(result.chosen())emit editRequested("file",result.path);
}
bool MainWindow::chooseFilesToUpload(bool encrypt){
 if(uploadChooser_->isOpen())return false;uploadEncrypted_=encrypt;
 // A destination that takes only some types and sends the rest nowhere ("Other uploads go to"): the
 // picker starts on the files it takes, and All files stays a choice (the resident refuses the rest).
 QList<FileDialog::Filter> filters;
 {const auto route=session_.diagnostics()["capabilities"].toObject()["routes"].toObject().value(Settings::uploadFilesActionName()).toObject();
  if(!encrypt&&route.contains("reason")&&!route.value("acceptedTypes").toArray().isEmpty()){
   // Portal globs are case-sensitive: each type in lower and upper case (CodeRabbit), wildcards kept.
   QStringList patterns;for(const auto& type:route.value("acceptedTypes").toArray())if(const auto name=type.toString();!name.isEmpty()&&patterns.size()<128){patterns.append(QStringLiteral("*.")+name.toLower());patterns.append(QStringLiteral("*.")+name.toUpper());}
   filters={{putgd::strings::ui::main_window::files_destination_takes(),patterns},{putgd::strings::ui::main_window::all_files(),{"*"}}};
  }}
 return uploadChooser_->open({FileDialog::Mode::OpenMany,encrypt?putgd::strings::core::window::title(putgd::strings::ui::main_window::upload_encrypted_files_topic()):putgd::strings::core::window::title(putgd::strings::ui::main_window::upload_files_topic()),{},{},filters},[this,encrypt](const FileDialog::Result& result){
  chooserFinished(result,[this,encrypt]{chooseFilesToUpload(encrypt);});
  // Choosing the files is the consent: they upload at once, with no notice or confirmation.
  if(result.chosen())emit filesChosenForUpload(result.paths,encrypt);});
}
bool MainWindow::chooseAlbumImages(QWidget* owner){
 if(albumChooser_->isOpen())return false;albumChooser_->setOwner(owner?owner:this);
 auto folder=QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);if(folder.isEmpty())folder=QDir::homePath();
 // The image types the album viewer draws; the resident checks each file's content and leaves out the rest by name.
 return albumChooser_->open({FileDialog::Mode::OpenMany,putgd::strings::core::window::title(putgd::strings::ui::main_window::make_an_album_from_images()),folder,{},{{putgd::strings::ui::main_window::images(),{"*.png","*.jpg","*.jpeg","*.gif","*.webp","*.avif","*.bmp","*.svg"}},{putgd::strings::ui::main_window::all_files(),{"*"}}}},[this,owner=QPointer<QWidget>(owner)](const FileDialog::Result& result){
  // Sol L6: opened for the album window, its failure shows there, where the person is; put.gd's window may be hidden.
  if(owner&&owner!=this&&result.failed()){
   auto* notice=Ui::notice(owner,putgd::strings::core::window::title(putgd::strings::ui::main_window::error_topic()),chooserFailureText(result),Ui::DialogTone::Error);notice->setObjectName("errorNotice");notice->setWindowModality(Qt::NonModal);notice->show();return;}
  chooserFinished(result,[this,owner]{chooseAlbumImages(owner);});
  if(result.chosen())emit albumImagesChosen(result.paths);});
}
QString MainWindow::chooserFailureText(const FileDialog::Result& result){
 return result.clause.isEmpty()?putgd::strings::ui::main_window::chooser_failed():putgd::strings::ui::main_window::chooser_failed_with(result.clause);
}
void MainWindow::chooserFinished(const FileDialog::Result& result,std::function<void()> retry){
 retryChooser_=result.failed()?std::move(retry):std::function<void()>{};chooserFailure_->setVisible(result.failed());
 if(result.failed())Ui::feedback(chooserError_,chooserFailureText(result),true);
}
QStringList MainWindow::droppedFiles(const QMimeData* data){
 if(!data)return {};QStringList paths;
 for(const auto& url:data->urls())if(url.isLocalFile()){const QFileInfo file(url.toLocalFile());if(file.exists())paths.append(file.absoluteFilePath());}
 return paths;
}
QString MainWindow::droppedImage(const QMimeData* data){
 if(!data||data->urls().size()!=1||!data->urls().first().isLocalFile())return {};
 const QFileInfo file(data->urls().first().toLocalFile());
 return file.isFile()&&QStringList{"png","jpg","jpeg"}.contains(file.suffix().toLower())?file.absoluteFilePath():QString{};
}
bool MainWindow::eventFilter(QObject* watched,QEvent* event){
 if(watched==outputWarningText_&&(event->type()==QEvent::Move||event->type()==QEvent::Resize||event->type()==QEvent::Show||event->type()==QEvent::FontChange))if(auto* glyph=outputWarning_->findChild<QLabel*>("commandOutputWarningGlyph"))glyph->move(outputWarning_->layout()->contentsMargins().left(),outputWarningText_->y()+(outputWarningText_->fontMetrics().lineSpacing()-glyph->height())/2);
 if(watched->objectName()=="appVersionBrowserFeedback"&&(event->type()==QEvent::ShowToParent||event->type()==QEvent::HideToParent))static_cast<QWidget*>(watched)->parentWidget()->setVisible(event->type()==QEvent::ShowToParent);
 if(Theme::silver()&&(event->type()==QEvent::FontChange||event->type()==QEvent::StyleChange)&&watched->objectName()=="windowHeader")
  QTimer::singleShot(0,this,&MainWindow::fitBand);
 if((watched==this||watched==band_)&&event->type()==QEvent::Resize)fitBand();
 // Refit after Qt finishes the layout/font event, never inside its geometry update.
 if(watched->objectName()=="statusContent"&&(event->type()==QEvent::Resize||event->type()==QEvent::LayoutRequest||event->type()==QEvent::FontChange||event->type()==QEvent::StyleChange)&&!statusFitPending_){statusFitPending_=true;QTimer::singleShot(0,this,[this]{updateSaveStatus();statusFitPending_=false;});}
 // Make an album: dropped files go to the unfinished album; the resident leaves out what isn't an image. Every drop
 // here is a copy, never a move: the file manager must never delete what was dropped (Sol L2).
 if(watched==albumButton_&&albumButton_){
  const auto mark=[this](bool on){albumButton_->setProperty("dropTarget",on);albumButton_->style()->unpolish(albumButton_);albumButton_->style()->polish(albumButton_);};
  switch(event->type()){
  case QEvent::DragEnter:case QEvent::DragMove:{auto* drag=static_cast<QDragMoveEvent*>(event);const bool files=drag->possibleActions().testFlag(Qt::CopyAction)&&!droppedFiles(drag->mimeData()).isEmpty();if(files){drag->setDropAction(Qt::CopyAction);drag->accept();}else drag->ignore();if(event->type()==QEvent::DragEnter)mark(files);return true;}
  case QEvent::DragLeave:mark(false);return true;
  case QEvent::Drop:{auto* drop=static_cast<QDropEvent*>(event);mark(false);const auto paths=droppedFiles(drop->mimeData());if(paths.isEmpty()||!drop->possibleActions().testFlag(Qt::CopyAction)){drop->ignore();return true;}drop->setDropAction(Qt::CopyAction);drop->accept();emit albumImagesChosen(paths);return true;}
  default:return QMainWindow::eventFilter(watched,event);
  }
 }
 if(watched!=editButton_)return QMainWindow::eventFilter(watched,event);
 auto highlight=[this](bool on){editButton_->setProperty("dropTarget",on);editButton_->style()->unpolish(editButton_);editButton_->style()->polish(editButton_);};
 switch(event->type()){
 case QEvent::DragEnter:case QEvent::DragMove:{auto* drag=static_cast<QDragMoveEvent*>(event);const bool image=drag->possibleActions().testFlag(Qt::CopyAction)&&!droppedImage(drag->mimeData()).isEmpty();if(image){drag->setDropAction(Qt::CopyAction);drag->accept();}else drag->ignore();if(event->type()==QEvent::DragEnter)highlight(image);return true;}
 case QEvent::DragLeave:highlight(false);return true;
 case QEvent::Drop:{auto* drop=static_cast<QDropEvent*>(event);highlight(false);const auto path=droppedImage(drop->mimeData());if(path.isEmpty()||!drop->possibleActions().testFlag(Qt::CopyAction)){drop->ignore();return true;}drop->setDropAction(Qt::CopyAction);drop->accept();emit editRequested("file",path);return true;}
 default:return QMainWindow::eventFilter(watched,event);
 }
}
void MainWindow::navigate(const QString& name){tabs_->setCurrentIndex(name=="settings"?2:name=="destinations"?1:0);if(name=="activity"||name=="history")history_->refresh();}
QJsonObject MainWindow::saveViewState()const{return {{"page",tabs_->currentIndex()},{"geometry",QJsonArray{x(),y(),width(),height()}}};}
bool MainWindow::restoreViewState(const QJsonObject& state,bool restorePage){auto geometry=state["geometry"].toArray();if(geometry.size()!=4)return false;setGeometry(geometry[0].toInt(),geometry[1].toInt(),geometry[2].toInt(),geometry[3].toInt());if(restorePage)tabs_->setCurrentIndex(qBound(0,state["page"].toInt(),2));return true;}
}
