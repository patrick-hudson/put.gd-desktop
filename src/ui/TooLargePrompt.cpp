#include "TooLargePrompt.h"
#include "FileDialog.h"
#include "Ui.h"
#include "Theme.h"
#include <QCloseEvent>
#include <QCursor>
#include <QDateTime>
#include <QFileDialog>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QLocale>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QStackedLayout>
#include <QScreen>
#include <QStandardPaths>
#include <QVBoxLayout>
#include <QWindow>
#include <algorithm>
#include <cmath>
#include "putgd/strings/core.h"
#include "putgd/strings/ui.h"

namespace putgd {
using Ui::Space;using Ui::space;
namespace {
// Megapixels to one decimal, rounded up, so a capture just over the limit never reads as the limit itself.
double megapixelValue(qint64 pixels){return std::ceil(double(pixels)/100000.0)/10.0;}
QString megapixels(qint64 pixels){return QLocale(QLocale::English).toString(megapixelValue(pixels),'f',1);}
}
QString TooLargePrompt::summary(int width,int height,qint64 limitPixels,bool warnUnchecked){
 const QLocale english(QLocale::English);
 const auto limit=english.toString(double(limitPixels)/1000000.0,'g',3);
 // With Check captures for sensitive text on and an upload route, what matters most before the upload sits
 // with the facts (council, #2190); with the check off there is nothing to warn about.
 return warnUnchecked?putgd::strings::ui::too_large_prompt::summary_unchecked(english.toString(width),english.toString(height),megapixels(qint64(width)*height),limit)
  :putgd::strings::ui::too_large_prompt::summary(english.toString(width),english.toString(height),megapixels(qint64(width)*height),limit);
}
QString TooLargePrompt::hint(int width,qint64 limitPixels){
 // The next step, in numbers: how tall a capture of this width the editor takes.
 const auto fits=width>0?limitPixels/width:0;
 return putgd::strings::ui::too_large_prompt::to_edit_capture_a_shorter(QLocale(QLocale::English).toString(fits));
}
TooLargePrompt::TooLargePrompt(Model model,QWidget* parent)
 :QWidget(parent,Qt::Window|Qt::FramelessWindowHint),model_(std::move(model)){
 setObjectName("tooLargePrompt");setAttribute(Qt::WA_TranslucentBackground);
 setWindowTitle(putgd::strings::core::window::title(putgd::strings::ui::too_large_prompt::too_large_to_edit_topic()));
 Ui::styleWindow(*this);
 chooser_=new FileDialog(this);
 auto* box=new QVBoxLayout(this);box->setContentsMargins(space(Space::xl),space(Space::xl),space(Space::xl),space(Space::l));box->setSpacing(space(Space::m));
 const auto* screen=QGuiApplication::screenAt(QCursor::pos());if(!screen)screen=QGuiApplication::primaryScreen();
 room_=screen?screen->availableGeometry().width()*9/10:Ui::scaled(1200);
 const int inner=room_-box->contentsMargins().left()-box->contentsMargins().right();
 auto* heading=new QHBoxLayout;heading->setSpacing(space(Space::s));
 auto* glyph=new QLabel(this);glyph->setObjectName("tooLargeGlyph");const int glyphSize=Ui::scaled(24);
 // Drawn again when the scheme changes while the panel is open.
 const auto paintGlyph=[glyph,glyphSize]{glyph->setPixmap(Ui::icon("alert",Theme::current().warning).pixmap(glyphSize,glyphSize));};
 paintGlyph();connect(&Theme::Notifier::instance(),&Theme::Notifier::changed,glyph,paintGlyph);glyph->setFixedSize(glyphSize,glyphSize);heading->addWidget(glyph,0,Qt::AlignTop);
 auto* title=Ui::label(putgd::strings::ui::too_large_prompt::too_large_to_edit(),"sectionTitle",this);title->setObjectName("tooLargeTitle");title->setWordWrap(true);heading->addWidget(title,1);box->addLayout(heading);
 auto* text=Ui::label(summary(model_.width,model_.height,model_.limitPixels,model_.uploads&&model_.sensitiveCheck),"body",this);text->setTextFormat(Qt::PlainText);text->setObjectName("tooLargeSummary");text->setWordWrap(true);box->addWidget(text);
 // The hint, and in its place once Save a copy… has something to say, the saved copy's name or why it
 // couldn't be saved. They share one area, so the fixed-size panel never resizes (GNOME and Plasma kept it at
 // its first height and clipped the text above, #2190) and no empty line waits for a status.
 hint_=Ui::label(this->hint(model_.width,model_.limitPixels),"secondary",this);
 hint_->setObjectName("tooLargeHint");hint_->setTextFormat(Qt::PlainText);hint_->setWordWrap(true);hint_->setAlignment(Qt::AlignLeft|Qt::AlignTop);
 // One line, shortened to fit (a name in the middle, a failure at its end, opened in full from the keyboard
 // or a click), so a long status never needs more than the hint's room.
 line_=new Ui::ElidedLabel(this);Ui::role(line_,"secondary");line_->setObjectName("tooLargeSaveLine");line_->setTextFormat(Qt::PlainText);line_->setElideMode(Qt::ElideMiddle);line_->setAlignment(Qt::AlignLeft|Qt::AlignVCenter);
 auto* area=new QWidget(this);status_=new QStackedLayout(area);status_->setContentsMargins(0,0,0,0);status_->addWidget(hint_);status_->addWidget(line_);box->addWidget(area);
 if(!model_.destination.isEmpty()){auto* where=Ui::label(QString(),"meta",this);where->ensurePolished();where->setText(where->fontMetrics().elidedText(model_.destination,Qt::ElideMiddle,inner));where->setToolTip(model_.destination);where->setAccessibleName(model_.destination);where->setTextFormat(Qt::PlainText);where->setObjectName("tooLargeDestination");where->setWordWrap(true);box->addWidget(where);}
 cancel_=new QPushButton(putgd::strings::ui::too_large_prompt::discard(),this);cancel_->setObjectName("tooLargeDiscard");cancel_->setToolTip(putgd::strings::ui::too_large_prompt::discard_the_capture());
 save_=new QPushButton(Ui::icon("save"),putgd::strings::ui::too_large_prompt::save_a_copy(),this);save_->setObjectName("tooLargeSaveCopy");save_->setToolTip(putgd::strings::ui::too_large_prompt::save_the_capture_to_a());
 upload_=new QPushButton(Ui::icon(model_.uploads?"upload":"history"),model_.uploads?putgd::strings::ui::too_large_prompt::upload_without_editing():putgd::strings::ui::too_large_prompt::keep_in_archive(),this);upload_->setObjectName("tooLargeUpload");
 upload_->setToolTip(model_.uploads?putgd::strings::ui::too_large_prompt::upload_the_capture_as_it():putgd::strings::ui::too_large_prompt::keep_the_capture_in_the());
 // Never the default (council, #2190): Enter on its own must not publish an unedited page the person meant
 // to redact. Upload stays one click and asks nothing more; Keep, which stays local, keeps the primary look.
 if(!model_.uploads)Ui::role(upload_,"primary");upload_->setAutoDefault(false);save_->setAutoDefault(false);cancel_->setAutoDefault(false);
 if(!model_.canSubmit)upload_->hide();
 for(auto* button:{cancel_,save_,upload_})button->setAccessibleDescription(button->toolTip());
 connect(upload_,&QPushButton::clicked,this,[this]{choose("upload");});
 connect(cancel_,&QPushButton::clicked,this,[this]{choose("cancel");});
 connect(save_,&QPushButton::clicked,this,[this]{openSaveDialog();});
 connect(chooser_,&FileDialog::stateChanged,this,&TooLargePrompt::refresh);
 {
  // Discard on the left, Save a copy… and the primary on the right; a narrow screen at large text stacks them.
  // Discard stays apart from the two that keep the capture even when the row is tight.
  const int width=cancel_->sizeHint().width()+save_->sizeHint().width()+(model_.canSubmit?upload_->sizeHint().width()+space(Space::s):0)+space(Space::s)+space(Space::l);
  if(width<=inner){auto* row=new QHBoxLayout;row->setSpacing(space(Space::s));row->addWidget(cancel_);row->addSpacing(space(Space::l));row->addStretch();row->addWidget(save_);if(model_.canSubmit)row->addWidget(upload_);box->addLayout(row);}
  else for(auto* button:{cancel_,save_,upload_}){if(button==upload_&&!model_.canSubmit)continue;auto* row=new QHBoxLayout;row->addStretch();row->addWidget(button);box->addLayout(row);}
 }
 fit();
}
void TooLargePrompt::fit(){
 // A fixed size, so tiling compositors float the panel; wrapped text takes the height it needs.
 const int least=std::min(Ui::scaled(460),room_);
 setMinimumSize(least,0);setMaximumSize(QWIDGETSIZE_MAX,QWIDGETSIZE_MAX);
 adjustSize();const int width=std::min(std::max(sizeHint().width(),least),room_);
 setFixedSize(width,hasHeightForWidth()?heightForWidth(width):sizeHint().height());
}
void TooLargePrompt::refresh(){
 const bool open=chooser_->isOpen();
 for(auto* button:{upload_,save_,cancel_})button->setEnabled(!decided_&&!saving_&&!open);
 cancel_->setText(saved_.isEmpty()?putgd::strings::ui::too_large_prompt::discard():putgd::strings::ui::too_large_prompt::close());
 cancel_->setToolTip(saved_.isEmpty()?putgd::strings::ui::too_large_prompt::discard_the_capture():model_.uploads?putgd::strings::ui::too_large_prompt::close_without_uploading_the_saved():putgd::strings::ui::too_large_prompt::close_the_saved_copy_stays());cancel_->setAccessibleDescription(cancel_->toolTip());
 QString text;const char* role="secondary";
 if(saving_)text=putgd::strings::ui::too_large_prompt::saving_a_copy();
 else if(!saveError_.isEmpty()){text=putgd::strings::ui::too_large_prompt::save_failed(saveError_);role="danger";}
 else if(!saved_.isEmpty()){text=putgd::strings::ui::too_large_prompt::saved(QFileInfo(saved_).fileName());role="success";}
 // A failure can be opened in full; a saved copy's tooltip names its whole path.
 const bool failed=!saveError_.isEmpty();
 line_->setElideMode(failed?Qt::ElideRight:Qt::ElideMiddle);line_->setRevealable(failed);if(failed){line_->setRevealText(text);line_->setRevealTitle(putgd::strings::ui::too_large_prompt::save_a_copy_failed());}
 line_->setText(text);line_->setToolTip(!saved_.isEmpty()&&!failed&&!saving_?saved_:text);Ui::role(line_,role);line_->setAccessibleName(text);
 if(failed)line_->setAccessibleDescription(putgd::strings::ui::too_large_prompt::save_a_copy_failed_press());

 status_->setCurrentWidget(text.isEmpty()?hint_:line_);
}
bool TooLargePrompt::openSaveDialog(){
 if(decided_||saving_||chooser_->isOpen())return false;
 auto folder=QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);if(folder.isEmpty())folder=QDir::homePath();
 return chooseCopy(QDir(folder).filePath(QStringLiteral("put.gd-scroll-")+QDateTime::currentDateTime().toString("yyyy-MM-dd-HH-mm-ss")+QStringLiteral(".png")));
}
bool TooLargePrompt::chooseCopy(const QString& suggested){
 const QFileInfo target(suggested);
 const bool opened=chooser_->open({FileDialog::Mode::Save,putgd::strings::core::window::title(putgd::strings::ui::too_large_prompt::save_a_copy_topic()),target.absolutePath(),target.fileName(),{{putgd::strings::ui::too_large_prompt::png_image(),{QStringLiteral("*.png")}}}},[this](const FileDialog::Result& result){
  if(decided_||saving_)return;
  if(result.failed()){showSaveFailed(result.error);return;}
  if(!result.chosen()){takeFocus();return;}
  auto path=result.path;if(!path.endsWith(QStringLiteral(".png"),Qt::CaseInsensitive))path+=QStringLiteral(".png");
  // The chooser confirmed the name it was given; a changed name that exists is confirmed there too, as the editor does.
  if(path!=result.path&&QFileInfo::exists(path)){chooseCopy(path);return;}
  emit saveRequested(path);
 });
 if(auto* dialog=chooser_->fallbackDialog())dialog->setDefaultSuffix(QStringLiteral("png"));
 refresh();return opened;
}
void TooLargePrompt::showSaving(){saving_=true;saveError_.clear();refresh();}
void TooLargePrompt::showSaved(const QString& path){saving_=false;saveError_.clear();saved_=path;refresh();takeFocus();}
void TooLargePrompt::showSaveFailed(const QString& reason){saving_=false;saveError_=reason;refresh();takeFocus();}
// After a chooser closes or a save ends, the keyboard comes back where the panel now points: the failure line
// after a failed save, Close after a saved copy, Save a copy… after a cancel. Disabling the buttons dropped it.
void TooLargePrompt::takeFocus(){
 if(!isVisible()||decided_)return;
 (!saveError_.isEmpty()?static_cast<QWidget*>(line_):!saved_.isEmpty()?static_cast<QWidget*>(cancel_):static_cast<QWidget*>(save_))->setFocus(Qt::OtherFocusReason);
}
bool TooLargePrompt::choose(const QString& choice){
 if(decided_||saving_||(choice!="upload"&&choice!="cancel")||(choice=="upload"&&!model_.canSubmit))return false;
 if(chooser_->isOpen())chooser_->cancel();
 decided_=true;refresh();emit chosen(choice);return true;
}
QJsonObject TooLargePrompt::state() const {
 QJsonObject out{{"phase","too_large"},{"width",model_.width},{"height",model_.height},{"megapixels",megapixelValue(qint64(model_.width)*model_.height)},
  {"limitMegapixels",double(model_.limitPixels)/1000000.0},{"destination",model_.destination},{"uploadLabel",model_.canSubmit?QJsonValue(upload_->text()):QJsonValue()},{"shown",isVisible()},
  {"choices",decided_||saving_?QJsonArray{}:model_.canSubmit?QJsonArray{"upload","saveCopy","cancel"}:QJsonArray{"saveCopy","cancel"}},{"saving",saving_},{"fileDialog",chooser_->state()}};
 if(!saved_.isEmpty())out["saved"]=saved_;
 if(!saveError_.isEmpty())out["saveError"]=saveError_;
 return out;
}
void TooLargePrompt::paintEvent(QPaintEvent*){
 const auto& tokens=Theme::current();QPainter painter(this);painter.setRenderHint(QPainter::Antialiasing);
 const QRectF card=rect();const qreal radius=Ui::scaled(12);
 Ui::paintRoundedBox(&painter,card,tokens.surfaceRaised,{},radius);
 painter.save();painter.setClipPath(Ui::roundedClip(&painter,card,radius));painter.fillRect(QRectF(card.left(),card.top(),card.width(),Ui::scaled(4)),tokens.accent);painter.restore();
 Ui::paintRoundedBox(&painter,card,{},tokens.borderStrong,radius);
}
void TooLargePrompt::mousePressEvent(QMouseEvent* event){
 if(event->button()==Qt::LeftButton&&windowHandle()&&windowHandle()->startSystemMove()){event->accept();return;}
 QWidget::mousePressEvent(event);
}
void TooLargePrompt::showEvent(QShowEvent* event){
 QWidget::showEvent(event);
 if(auto* screen=QGuiApplication::screenAt(QCursor::pos())){const auto area=screen->availableGeometry();move(area.center()-QPoint(width()/2,height()/2));}
 save_->setFocus(Qt::ActiveWindowFocusReason);
}
void TooLargePrompt::closeEvent(QCloseEvent* event){
 // A copy still being written finishes first; the panel stays.
 if(saving_){event->ignore();return;}
 if(!decided_)choose("cancel");event->accept();
}
void TooLargePrompt::keyPressEvent(QKeyEvent* event){
 if(event->key()==Qt::Key_Escape){choose("cancel");return;}
 if(event->key()==Qt::Key_Return||event->key()==Qt::Key_Enter){
  // Only the focused button: Enter alone never picks Upload.
  auto* button=qobject_cast<QPushButton*>(focusWidget());
  if(button&&button->isEnabled())button->click();return;
 }
 QWidget::keyPressEvent(event);
}
}
