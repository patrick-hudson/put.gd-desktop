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
#include "putgd/strings/core.h"
#include "putgd/strings/ui.h"

namespace putgd {
using Ui::Space;using Ui::space;
QJsonObject SensitiveFindings::json() const {
 QJsonObject counts;for(const auto& [category,count]:found)if(count>0)counts[category]=count;
 QJsonObject out{{"found",counts},{"complete",complete}};if(!complete)out["reason"]=reason;return out;
}
QString sensitiveReasonText(const QString& reason){
 if(reason=="truncated")return putgd::strings::ui::sensitive_prompt::recognition_stopped_at_its_time();
 if(reason=="too_large")return putgd::strings::ui::sensitive_prompt::the_image_is_over_24();
 if(reason=="patterns_skipped")return putgd::strings::ui::sensitive_prompt::a_pattern_in_your_redaction();
 if(reason=="name_unchecked")return putgd::strings::ui::sensitive_prompt::couldnt_look_up_your_account();
 if(reason=="language_missing")return putgd::strings::ui::sensitive_prompt::a_language_chosen_in_settings();
 if(reason=="matching_unfinished")return putgd::strings::ui::sensitive_prompt::matching_didnt_finish_in_time();
 if(reason=="model_missing")return putgd::strings::ui::sensitive_prompt::the_paddleocr_model_isnt_downloaded();
 if(reason=="model_outdated")return putgd::strings::ui::sensitive_prompt::an_older_paddleocr_model_pack();
 if(reason=="model_corrupt")return putgd::strings::ui::sensitive_prompt::the_paddleocr_model_files_are();
 if(reason=="model_unsafe")return putgd::strings::ui::sensitive_prompt::the_paddleocr_model_folder_failed(paddleModel::displayDirectory());
 if(reason=="unavailable")return putgd::strings::ui::sensitive_prompt::text_recognition_is_not_available();
 return putgd::strings::ui::sensitive_prompt::text_recognition_failed();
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
 setWindowTitle(complete?putgd::strings::core::window::title(putgd::strings::ui::sensitive_prompt::sensitive_text_found_topic()):sharing?putgd::strings::core::window::title(putgd::strings::ui::sensitive_prompt::check_before_sharing_topic()):putgd::strings::core::window::title(putgd::strings::ui::sensitive_prompt::check_before_uploading_topic()));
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
 auto* title=Ui::label(complete?putgd::strings::ui::sensitive_prompt::sensitive_text_found():sharing?putgd::strings::ui::sensitive_prompt::couldnt_finish_checking_item_before():putgd::strings::ui::sensitive_prompt::couldnt_finish_checking_capture(),"sectionTitle",this);
 title->setObjectName("sensitiveTitle");title->setWordWrap(true);heading->addWidget(title,1);box->addLayout(heading);
 QStringList body;
 const auto subject=model_.file.isEmpty()?putgd::strings::ui::sensitive_prompt::capture():putgd::strings::ui::sensitive_prompt::image();
 if(any)body<<putgd::strings::ui::sensitive_prompt::subject_shows_codes(subject, describeSensitive(withCodes(model_.findings.found,model_.codes)));
 // #1820: what was covered on its own stays covered, whichever choice is made but Cancel.
 const auto covers=describeSensitive(withCodes(model_.covered,model_.codes));
 if(!covers.isEmpty())body<<putgd::strings::ui::sensitive_prompt::already_covered(covers);
 if(!complete)body<<sensitiveReasonText(model_.findings.reason);
 // #2179: a page is shared, not uploaded, as the person sees it.
 body<<(!model_.page.isEmpty()?putgd::strings::ui::sensitive_prompt::album_not_shared():model_.file.isEmpty()?putgd::strings::ui::sensitive_prompt::not_uploaded():putgd::strings::ui::sensitive_prompt::nothing_uploaded());
 // Whole sentences, one after another.
 auto* text=Ui::label(body.join(QLatin1Char(' ')).trimmed(),"body",this);text->setTextFormat(Qt::PlainText);text->setObjectName("sensitiveSummary");text->setWordWrap(true);box->addWidget(text);
 // A file-manager selection is answered as a whole: the editor edits one image.
 // A name with no spaces doesn't wrap: it is shortened in the middle to the panel's width.
 // #2179: a page's items are answered one by one ("Item 2 of 5: name"); Cancel shares nothing and the draft stays.
 const bool page=!model_.page.isEmpty();
 if(!model_.file.isEmpty()){auto* file=Ui::label(QString(),"meta",this);file->ensurePolished();
  const auto name=file->fontMetrics().elidedText(model_.file,Qt::ElideMiddle,inner);
  file->setText(page?name:model_.redactAllowed?putgd::strings::ui::sensitive_prompt::file_redact(name):putgd::strings::ui::sensitive_prompt::file_upload(name));file->setTextFormat(Qt::PlainText);file->setObjectName("sensitiveFile");file->setWordWrap(true);box->addWidget(file);}
 if(page){auto* note=Ui::label(model_.page=="row"?putgd::strings::ui::sensitive_prompt::your_choice_applies_to_item():putgd::strings::ui::sensitive_prompt::your_choice_applies_to_item_2(),"meta",this);
  note->setTextFormat(Qt::PlainText);note->setObjectName("sensitivePageNote");note->setWordWrap(true);box->addWidget(note);}
 if(!model_.preview.isNull()){
  // The capture as Redact and upload sends it (and Open in editor starts it), scaled down; no text is shown apart from the pixels.
  auto* preview=new QLabel(this);preview->setObjectName("sensitivePreview");preview->setAlignment(Qt::AlignCenter);
  const auto dpr=devicePixelRatioF();auto pixmap=QPixmap::fromImage(model_.preview.scaled(QSize(std::min(Ui::scaled(480),inner),Ui::scaled(300))*dpr,Qt::KeepAspectRatio,Qt::SmoothTransformation));pixmap.setDevicePixelRatio(dpr);
  preview->setPixmap(pixmap);preview->setAccessibleName(any?putgd::strings::ui::sensitive_prompt::the_capture_with_the_suggested():putgd::strings::ui::sensitive_prompt::the_capture());box->addWidget(preview,1);
 }
 auto* caution=Ui::label(page?putgd::strings::ui::sensitive_prompt::check_the_image_before_sharing():putgd::strings::ui::sensitive_prompt::check_the_image_before_uploading(),"secondary",this);caution->setObjectName("sensitiveCaution");caution->setWordWrap(true);
 if(model_.falseAlarmAllowed){
  // #2134: a quiet way to say the check was wrong. It saves a report for diagnostics and leaves the choices as they are.
  auto* line=new QHBoxLayout;line->setSpacing(space(Space::s));line->addWidget(caution,1);
  falseAlarm_=new QPushButton(putgd::strings::ui::sensitive_prompt::not_sensitive(),this);falseAlarm_->setObjectName("sensitiveFalseAlarm");Ui::role(falseAlarm_,"quiet");falseAlarm_->setAutoDefault(false);
  falseAlarm_->setToolTip(page?putgd::strings::ui::sensitive_prompt::save_a_report_diagnostics_that():putgd::strings::ui::sensitive_prompt::save_a_report_diagnostics_that_2());falseAlarm_->setAccessibleDescription(falseAlarm_->toolTip());
  connect(falseAlarm_,&QPushButton::clicked,this,[this]{if(!decided_&&falseAlarmState_!="saving"&&falseAlarmState_!="saved")emit falseAlarmRequested();});
  line->addWidget(falseAlarm_,0,Qt::AlignVCenter);box->addLayout(line);
  falseAlarmLine_=Ui::label(QString(),"secondary",this);falseAlarmLine_->setObjectName("sensitiveFalseAlarmLine");falseAlarmLine_->setTextFormat(Qt::PlainText);falseAlarmLine_->setWordWrap(true);falseAlarmLine_->hide();box->addWidget(falseAlarmLine_);
 }else box->addWidget(caution);
 if(!model_.destination.isEmpty()){auto* where=Ui::label(QString(),"meta",this);where->ensurePolished();where->setText(where->fontMetrics().elidedText(model_.destination,Qt::ElideMiddle,inner));where->setTextFormat(Qt::PlainText);where->setObjectName("sensitiveDestination");where->setWordWrap(true);box->addWidget(where);}
 // #1898: four choices. Cancel and Open in editor on the left, Upload anyway and the primary Redact and upload on
 // the right: one row where it fits the screen, else the right pair on a row of its own under the left pair, else
 // one button a row.
 cancel_=new QPushButton(putgd::strings::ui::sensitive_prompt::cancel(),this);cancel_->setObjectName("sensitiveCancel");cancel_->setToolTip(page?(model_.page=="row"?putgd::strings::ui::sensitive_prompt::cancel_sharing_album_it_stays():putgd::strings::ui::sensitive_prompt::cancel_sharing_album_your_unfinished()):putgd::strings::ui::sensitive_prompt::cancel_upload_saves_locally_keep());
 if(model_.editAllowed&&!page){
  edit_=new QPushButton(Ui::icon("edit"),putgd::strings::ui::sensitive_prompt::open_in_editor(),this);edit_->setObjectName("sensitiveEdit");
  edit_->setToolTip(putgd::strings::ui::sensitive_prompt::edit_suggested_redactions_before_uploading());
  connect(edit_,&QPushButton::clicked,this,[this]{choose("edit");});
 }
 // A page's item isn't uploaded on its own: the choice is about this item, and the page goes on to the next.
 upload_=new QPushButton(page?QIcon():Ui::icon("upload"),page?(covers.isEmpty()?putgd::strings::ui::sensitive_prompt::without_redacting():putgd::strings::ui::sensitive_prompt::with_automatic_redactions_only()):putgd::strings::ui::sensitive_prompt::upload_anyway(),this);upload_->setObjectName("sensitiveUpload");
 upload_->setToolTip(page?(covers.isEmpty()?putgd::strings::ui::sensitive_prompt::keep_item_as_it_is():putgd::strings::ui::sensitive_prompt::keep_only_the_automatic_redactions()):covers.isEmpty()?putgd::strings::ui::sensitive_prompt::upload_capture_without_redactions():putgd::strings::ui::sensitive_prompt::upload_with_only_automatic_redactions());
 if(model_.redactAllowed){
  redact_=new QPushButton(Ui::icon("redact"),page?putgd::strings::ui::sensitive_prompt::redact():putgd::strings::ui::sensitive_prompt::redact_upload(),this);redact_->setObjectName("sensitiveRedact");
  redact_->setToolTip(page?putgd::strings::ui::sensitive_prompt::cover_the_suggested_text_in():putgd::strings::ui::sensitive_prompt::apply_suggested_redactions_upload_now());Ui::role(redact_,"primary");redact_->setDefault(true);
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
