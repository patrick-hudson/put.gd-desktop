#include "SensitivePrompt.h"
#include "Ui.h"
#include "Theme.h"
#include "core/PaddleModel.h"
#include <QCursor>
#include <algorithm>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QWindow>
#include <QCloseEvent>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QPixmap>
#include <QPushButton>
#include <QVBoxLayout>

namespace putgd {
using Ui::Space;using Ui::space;
QJsonObject SensitiveFindings::json() const {
 QJsonObject counts;for(const auto& [category,count]:found)if(count>0)counts[category]=count;
 QJsonObject out{{"found",counts},{"complete",complete}};if(!complete)out["reason"]=reason;return out;
}
QString sensitiveReasonText(const QString& reason){
 if(reason=="truncated")return QStringLiteral("Recognition stopped at its time or size limit, so part of the image was not read.");
 if(reason=="too_large")return QStringLiteral("The image is over 24 megapixels, too large to read.");
 if(reason=="patterns_skipped")return QStringLiteral("A pattern in your redaction list didn't finish in time.");
 if(reason=="name_unchecked")return QStringLiteral("Couldn't look up your account name in time.");
 if(reason=="language_missing")return QStringLiteral("A language chosen in Settings has no data installed, so text in it wasn't read.");
 if(reason=="matching_unfinished")return QStringLiteral("Matching didn't finish in time.");
 if(reason=="model_missing")return QStringLiteral("The PaddleOCR model isn't downloaded yet. Download it in Settings → Text & redaction, or switch to Tesseract.");
 if(reason=="model_outdated")return QStringLiteral("An older PaddleOCR model pack is installed. Download the updated model in Settings → Text & redaction, or switch to Tesseract.");
 if(reason=="model_corrupt")return QStringLiteral("The PaddleOCR model files are incomplete or damaged. Download them again in Settings → Text & redaction, or switch to Tesseract.");
 if(reason=="model_unsafe")return QStringLiteral("The PaddleOCR model folder failed safety checks. Check %1, or switch to Tesseract.").arg(paddleModel::displayDirectory());
 if(reason=="unavailable")return QStringLiteral("Text recognition is not available.");
 return QStringLiteral("Text recognition failed.");
}
QString sensitiveReasonFor(const Error& error){
 if(error.code=="language_unavailable")return QStringLiteral("language_missing");
 if(error.code=="engine_unavailable"&&error.details.value("engine").toString()=="paddle"){
  static const QStringList model{"model_missing","model_outdated","model_corrupt","model_unsafe"};
  if(const auto reason=error.details.value("reason").toString();model.contains(reason))return reason;
 }
 static const QStringList unavailable{"text_helper_missing","engine_unavailable","helper_sandbox_unavailable"};
 return unavailable.contains(error.code)?QStringLiteral("unavailable"):QStringLiteral("recognition_failed");
}
SensitivePrompt::SensitivePrompt(Model model,QWidget* parent)
 // A panel of its own drawing, with no title bar or frame from the desktop. An ordinary window: it opens raised
 // and focused, and another window can cover it; the tray or a notification brings it back (#1804).
 :QWidget(parent,Qt::Window|Qt::FramelessWindowHint),model_(std::move(model)){
 setObjectName("sensitivePrompt");setAttribute(Qt::WA_TranslucentBackground);
 const bool any=model_.findings.any(),complete=model_.findings.complete;
 // Nothing found (a check that couldn't finish) leaves nothing to cover in one step.
 model_.redactAllowed=model_.redactAllowed&&any;
 // #2179: a page's item is checked before sharing, not uploading.
 const bool sharing=!model_.page.isEmpty();
 setWindowTitle(complete?QStringLiteral("Sensitive text found — put.gd"):sharing?QStringLiteral("Check before sharing — put.gd"):QStringLiteral("Check before uploading — put.gd"));
 Ui::styleWindow(*this);
 auto* box=new QVBoxLayout(this);box->setContentsMargins(space(Space::xl),space(Space::xl),space(Space::xl),space(Space::l));box->setSpacing(space(Space::m));
 // #1898: the panel never outgrows 90% of the screen with the pointer: the preview, the minimum width and the
 // buttons' rows all fit inside it, at any text size.
 const auto* screen=QGuiApplication::screenAt(QCursor::pos());if(!screen)screen=QGuiApplication::primaryScreen();
 const int room=screen?screen->availableGeometry().width()*9/10:Ui::scaled(1200);
 const int inner=room-box->contentsMargins().left()-box->contentsMargins().right();
 auto* heading=new QHBoxLayout;heading->setSpacing(space(Space::s));
 auto* glyph=new QLabel(this);glyph->setObjectName("sensitiveGlyph");const int glyphSize=Ui::scaled(24);
 glyph->setPixmap(Ui::icon("alert",Theme::current().warning).pixmap(glyphSize,glyphSize));glyph->setFixedSize(glyphSize,glyphSize);heading->addWidget(glyph,0,Qt::AlignTop);
 auto* title=Ui::label(complete?QStringLiteral("Sensitive text found"):sharing?QStringLiteral("Couldn't finish checking this item before sharing"):QStringLiteral("Couldn't finish checking this capture"),"sectionTitle",this);
 title->setObjectName("sensitiveTitle");title->setWordWrap(true);heading->addWidget(title,1);box->addLayout(heading);
 QString body;
 const auto subject=model_.file.isEmpty()?QStringLiteral("This capture"):QStringLiteral("This image");
 if(any)body=QStringLiteral("%1 shows %2.").arg(subject,describeSensitive(withCodes(model_.findings.found,model_.codes)));
 // #1820: what was covered on its own stays covered, whichever choice is made but Cancel.
 const auto covers=describeSensitive(withCodes(model_.covered,model_.codes));
 if(!covers.isEmpty())body=(body.isEmpty()?QString():body+" ")+QStringLiteral("put.gd already covered %1.").arg(covers);
 if(!complete)body=(body.isEmpty()?QString():body+" ")+sensitiveReasonText(model_.findings.reason);
 // #2179: a page is shared, not uploaded, as the person sees it.
 body+=!model_.page.isEmpty()?QStringLiteral(" This album hasn't been shared yet."):model_.file.isEmpty()?QStringLiteral(" It hasn't been uploaded."):QStringLiteral(" Nothing has been uploaded yet.");
 auto* text=Ui::label(body.trimmed(),"body",this);text->setTextFormat(Qt::PlainText);text->setObjectName("sensitiveSummary");text->setWordWrap(true);box->addWidget(text);
 // A file-manager selection is answered as a whole: the editor edits one image.
 // A name with no spaces doesn't wrap: it is shortened in the middle to the panel's width.
 // #2179: a page's items are answered one by one ("Item 2 of 5: name"); Cancel shares nothing and the draft stays.
 const bool page=!model_.page.isEmpty();
 if(!model_.file.isEmpty()){auto* file=Ui::label(QString(),"meta",this);file->ensurePolished();
  const auto rest=page?QString()
   :(model_.redactAllowed?QStringLiteral(" · Redact and upload or Upload anyway accepts this file and checks the rest. Cancel uploads none of the selected files."):QStringLiteral(" · Upload anyway accepts this file and checks the rest. Cancel uploads none of the selected files."));
  file->setText(file->fontMetrics().elidedText(model_.file,Qt::ElideMiddle,inner)+rest);file->setTextFormat(Qt::PlainText);file->setObjectName("sensitiveFile");file->setWordWrap(true);box->addWidget(file);}
 if(page){auto* note=Ui::label(model_.page=="row"?QStringLiteral("Your choice applies to this item. Cancel shares nothing. The album stays on its History row behind Edit album."):QStringLiteral("Your choice applies to this item. Cancel shares nothing. Your unfinished album stays."),"meta",this);
  note->setTextFormat(Qt::PlainText);note->setObjectName("sensitivePageNote");note->setWordWrap(true);box->addWidget(note);}
 if(!model_.preview.isNull()){
  // The capture as Redact and upload sends it (and Open in editor starts it), scaled down; no text is shown apart from the pixels.
  auto* preview=new QLabel(this);preview->setObjectName("sensitivePreview");preview->setAlignment(Qt::AlignCenter);
  const auto dpr=devicePixelRatioF();auto pixmap=QPixmap::fromImage(model_.preview.scaled(QSize(std::min(Ui::scaled(480),inner),Ui::scaled(300))*dpr,Qt::KeepAspectRatio,Qt::SmoothTransformation));pixmap.setDevicePixelRatio(dpr);
  preview->setPixmap(pixmap);preview->setAccessibleName(any?QStringLiteral("The capture with the suggested redactions"):QStringLiteral("The capture"));box->addWidget(preview,1);
 }
 auto* caution=Ui::label(page?QStringLiteral("Check the image before sharing. Detection can miss text."):QStringLiteral("Check the image before uploading. Detection can miss text."),"secondary",this);caution->setObjectName("sensitiveCaution");caution->setWordWrap(true);
 if(model_.falseAlarmAllowed){
  // #2134: a quiet way to say the check was wrong. It saves a report for diagnostics and leaves the choices as they are.
  auto* line=new QHBoxLayout;line->setSpacing(space(Space::s));line->addWidget(caution,1);
  falseAlarm_=new QPushButton(QStringLiteral("Not sensitive"),this);falseAlarm_->setObjectName("sensitiveFalseAlarm");Ui::role(falseAlarm_,"quiet");falseAlarm_->setAutoDefault(false);
  falseAlarm_->setToolTip(page?QStringLiteral("Save a report for diagnostics that this item isn't sensitive. It changes nothing in the album. Sharing still waits for your choice."):QStringLiteral("Save a report for diagnostics that this isn't sensitive. The upload still waits for your choice."));falseAlarm_->setAccessibleDescription(falseAlarm_->toolTip());
  connect(falseAlarm_,&QPushButton::clicked,this,[this]{if(!decided_&&falseAlarmState_!="saving"&&falseAlarmState_!="saved")emit falseAlarmRequested();});
  line->addWidget(falseAlarm_,0,Qt::AlignVCenter);box->addLayout(line);
  falseAlarmLine_=Ui::label(QString(),"secondary",this);falseAlarmLine_->setObjectName("sensitiveFalseAlarmLine");falseAlarmLine_->setTextFormat(Qt::PlainText);falseAlarmLine_->setWordWrap(true);falseAlarmLine_->hide();box->addWidget(falseAlarmLine_);
 }else box->addWidget(caution);
 if(!model_.destination.isEmpty()){auto* where=Ui::label(QString(),"meta",this);where->ensurePolished();where->setText(where->fontMetrics().elidedText(model_.destination,Qt::ElideMiddle,inner));where->setTextFormat(Qt::PlainText);where->setObjectName("sensitiveDestination");where->setWordWrap(true);box->addWidget(where);}
 // #1898: four choices. Cancel and Open in editor on the left, Upload anyway and the primary Redact and upload on
 // the right: one row where it fits the screen, else the right pair on a row of its own under the left pair, else
 // one button a row.
 cancel_=new QPushButton(QStringLiteral("Cancel"),this);cancel_->setObjectName("sensitiveCancel");cancel_->setToolTip(page?(model_.page=="row"?QStringLiteral("Cancel sharing this album. It stays on its History row."):QStringLiteral("Cancel sharing this album. Your unfinished album stays.")):QStringLiteral("Cancel upload. Saves locally if Keep a local copy is on."));
 if(model_.editAllowed&&!page){
  edit_=new QPushButton(Ui::icon("edit"),QStringLiteral("Open in editor"),this);edit_->setObjectName("sensitiveEdit");
  edit_->setToolTip(QStringLiteral("Edit suggested redactions before uploading"));
  connect(edit_,&QPushButton::clicked,this,[this]{choose("edit");});
 }
 // A page's item isn't uploaded on its own: the choice is about this item, and the page goes on to the next.
 upload_=new QPushButton(page?QIcon():Ui::icon("upload"),page?(covers.isEmpty()?QStringLiteral("Continue without redacting"):QStringLiteral("Continue with automatic redactions only")):QStringLiteral("Upload anyway"),this);upload_->setObjectName("sensitiveUpload");
 upload_->setToolTip(page?(covers.isEmpty()?QStringLiteral("Keep this item as it is and go on"):QStringLiteral("Keep only the automatic redactions in this item and go on")):covers.isEmpty()?QStringLiteral("Upload capture without new redactions"):QStringLiteral("Upload with only automatic redactions applied"));
 if(model_.redactAllowed){
  redact_=new QPushButton(Ui::icon("redact"),page?QStringLiteral("Redact and continue"):QStringLiteral("Redact and upload"),this);redact_->setObjectName("sensitiveRedact");
  redact_->setToolTip(page?QStringLiteral("Cover the suggested text in this item and go on"):QStringLiteral("Apply suggested redactions and upload now"));Ui::role(redact_,"primary");redact_->setDefault(true);
  connect(redact_,&QPushButton::clicked,this,[this]{choose("redact_upload");});
 }
 connect(upload_,&QPushButton::clicked,this,[this]{choose("upload");});
 connect(cancel_,&QPushButton::clicked,this,[this]{choose("cancel");});
 {
  const auto row=[](std::initializer_list<QPushButton*> left,std::initializer_list<QPushButton*> right){
   auto* layout=new QHBoxLayout;layout->setSpacing(space(Space::s));
   for(auto* button:left)if(button)layout->addWidget(button);
   // Cancel stays clearly apart from the actions that go forward, even when the row is just wide enough.
   if(std::any_of(left.begin(),left.end(),[](auto* b){return b;})&&std::any_of(right.begin(),right.end(),[](auto* b){return b;}))layout->addSpacing(space(Space::xl));
   layout->addStretch();
   for(auto* button:right)if(button)layout->addWidget(button);
   return layout;
  };
  // Width of a row of these buttons with the spacing between them; the stretch needs none.
  const auto width=[](std::initializer_list<QPushButton*> buttons){int sum=0,count=0;for(auto* button:buttons)if(button){sum+=button->sizeHint().width();++count;}return sum+std::max(0,count-1)*space(Space::s);};
  // One row also holds Cancel's extra gap and the two layout gaps around it and the stretch.
  if(width({cancel_,edit_,upload_,redact_})+space(Space::xl)+2*space(Space::s)<=inner){rows_=1;box->addLayout(row({cancel_,edit_},{upload_,redact_}));}
  else if(std::max(width({cancel_,edit_}),width({upload_,redact_}))<=inner){rows_=2;box->addLayout(row({cancel_,edit_},{}));box->addLayout(row({},{upload_,redact_}));}
  // Not even a pair fits (a narrow screen at large text): one button a row, the primary last.
  else{rows_=0;for(auto* button:{cancel_,edit_,upload_,redact_})if(button){++rows_;box->addLayout(row({},{button}));}}
 }
 setMinimumWidth(std::min(Ui::scaled(460),room));room_=room;
 fit();
}
void SensitivePrompt::fit(){
 // A fixed size: tiling compositors (Hyprland, Budgie's labwc) float such a window instead of tiling it.
 // Never wider than the room; wrapped text takes the height it needs at that width.
 setMinimumSize(std::min(Ui::scaled(460),room_),0);setMaximumSize(QWIDGETSIZE_MAX,QWIDGETSIZE_MAX);
 adjustSize();const int width=std::min(sizeHint().expandedTo(minimumSize()).width(),room_);
 setFixedSize(width,hasHeightForWidth()?heightForWidth(width):sizeHint().height());
}
void SensitivePrompt::showFalseAlarm(const QString& state,const QString& text,const QString& name){
 if(!falseAlarm_)return;
 falseAlarmState_=state;if(!name.isEmpty())falseAlarmName_=name;falseAlarm_->setEnabled(state=="failed"&&!decided_);falseAlarm_->setVisible(state!="saved");
 falseAlarmLine_->setText(text);Ui::role(falseAlarmLine_,state=="failed"?"danger":"secondary");falseAlarmLine_->setVisible(!text.isEmpty());
 // The width stays; the panel grows by the line.
 const int width=this->width();setMinimumSize(0,0);setMaximumSize(QWIDGETSIZE_MAX,QWIDGETSIZE_MAX);
 setFixedSize(width,hasHeightForWidth()?heightForWidth(width):sizeHint().height());
}
QJsonObject SensitivePrompt::falseAlarmState() const {
 QJsonObject state{{"offered",falseAlarm_!=nullptr},{"state",falseAlarmState_}};
 if(falseAlarmLine_&&!falseAlarmLine_->text().isEmpty())state["message"]=falseAlarmLine_->text();
 if(!falseAlarmName_.isEmpty())state["name"]=falseAlarmName_;
 return state;
}
void SensitivePrompt::paintEvent(QPaintEvent*){
 const auto& tokens=Theme::current();QPainter painter(this);painter.setRenderHint(QPainter::Antialiasing);
 const QRectF card=rect();const qreal radius=Ui::scaled(12);
 Ui::paintRoundedBox(&painter,card,tokens.surfaceRaised,{},radius);
 // The accent edge says this is put.gd asking, before the text is read.
 painter.save();painter.setClipPath(Ui::roundedClip(&painter,card,radius));painter.fillRect(QRectF(card.left(),card.top(),card.width(),Ui::scaled(4)),tokens.accent);painter.restore();
 Ui::paintRoundedBox(&painter,card,{},tokens.borderStrong,radius);
}
void SensitivePrompt::mousePressEvent(QMouseEvent* event){
 // No title bar to hold: the panel moves by its body, through the desktop's own move.
 if(event->button()==Qt::LeftButton&&windowHandle()&&windowHandle()->startSystemMove()){event->accept();return;}
 QWidget::mousePressEvent(event);
}
void SensitivePrompt::showEvent(QShowEvent* event){
 QWidget::showEvent(event);
 // Centred on the screen with the pointer where the desktop lets a window choose (X11); Wayland places it itself.
 if(auto* screen=QGuiApplication::screenAt(QCursor::pos())){const auto area=screen->availableGeometry();move(area.center()-QPoint(width()/2,height()/2));}
 // Without Redact, nothing is chosen for the user: focus starts on Cancel.
 (redact_?redact_:cancel_)->setFocus(Qt::ActiveWindowFocusReason);
}
QJsonObject SensitivePrompt::state() const {
 const auto choices=QJsonArray::fromStringList(this->choices());
 auto out=model_.findings.json();out["shown"]=isVisible();
 {QJsonObject covers;for(const auto& [category,count]:model_.covered)if(count>0)covers[category]=count;if(!covers.isEmpty())out["covered"]=covers;}out["choices"]=choices;out["buttonRows"]=rows_;if(!model_.file.isEmpty())out["file"]=model_.file;if(!model_.page.isEmpty())out["page"]=model_.page;out["falseAlarm"]=falseAlarmState();return out;
}
QStringList SensitivePrompt::choices() const {
 QStringList out;if(redact_)out<<QStringLiteral("redact_upload");if(edit_)out<<QStringLiteral("edit");
 return out<<QStringLiteral("upload")<<QStringLiteral("cancel");
}
bool SensitivePrompt::choose(const QString& choice){
 if(decided_||!choices().contains(choice))return false;
 decided_=true;for(auto* button:{redact_,edit_,upload_,cancel_,falseAlarm_})if(button)button->setEnabled(false);
 emit chosen(choice);return true;
}
void SensitivePrompt::closeEvent(QCloseEvent* event){if(!decided_)choose("cancel");event->accept();}
void SensitivePrompt::keyPressEvent(QKeyEvent* event){
 if(event->key()==Qt::Key_Escape){choose("cancel");return;}
 // Not a dialog, so Return is ours: the focused choice, else the default one.
 if(event->key()==Qt::Key_Return||event->key()==Qt::Key_Enter){
  auto* button=qobject_cast<QPushButton*>(focusWidget());if(!button)button=redact_?redact_:upload_;
  if(button&&button->isEnabled())button->click();return;
 }
 QWidget::keyPressEvent(event);
}
}
