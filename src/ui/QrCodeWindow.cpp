#include "QrCodeWindow.h"
#include <QApplication>
#include <QTimer>
#include <QFileInfo>
#include "FileDialog.h"
#include "Ui.h"
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QVBoxLayout>
#include <cmath>
#include "putgd/strings/core.h"
#include "putgd/strings/ui.h"
namespace putgd {
using Ui::Space;using Ui::space;
namespace {
// The code area: white whatever the theme, the code centred at whole device
// pixels per module, so every module edge is sharp and the code scans.
class QrCodeView final:public QWidget {
public:
 QrCodeView(const qr::Matrix& matrix,QWidget* parent):QWidget(parent),matrix_(matrix) {
  setMinimumSize(qr::windowArea,qr::windowArea);setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
  setAccessibleName(putgd::strings::ui::qr_code_window::qr_code_of_the_link());setAttribute(Qt::WA_OpaquePaintEvent);
 }
 QSize sizeHint() const override {return {qr::windowArea,qr::windowArea};}
 // Device pixels a side the code may use, and pixels per module in them.
 int area() const {const auto dpr=devicePixelRatioF();return int(std::floor(qMin(width(),height())*dpr));}
 int modulePixels() const {return qr::modulePixels(matrix_,area());}
protected:
 void paintEvent(QPaintEvent*) override {
  QPainter p(this);p.fillRect(rect(),Qt::white);if(matrix_.isNull())return;
  const auto dpr=devicePixelRatioF();const int scale=modulePixels(),edge=matrix_.edge()*scale;
  p.scale(1/dpr,1/dpr);const QPoint origin((int(std::lround(width()*dpr))-edge)/2,(int(std::lround(height()*dpr))-edge)/2);
  p.fillRect(QRect(origin,QSize(edge,edge)),Qt::white);
  for(int y=0;y<matrix_.size;++y)for(int x=0;x<matrix_.size;++x)if(matrix_.dark(x,y))
   p.fillRect(QRect(origin.x()+(x+qr::quietZone)*scale,origin.y()+(y+qr::quietZone)*scale,scale,scale),Qt::black);
 }
private:
 const qr::Matrix& matrix_;
};
}
QrCodeWindow::QrCodeWindow(const QString& historyId,const QString& name,const QString& url,Actions actions,QWidget* parent):QDialog(parent),historyId_(historyId),name_(name),actions_(std::move(actions)) {
 setObjectName("historyQrCode");setAttribute(Qt::WA_DeleteOnClose);setWindowTitle(putgd::strings::core::window::title(putgd::strings::ui::qr_code_window::title(name)));Ui::styleWindow(*this);
 // This viewer is non-modal. Restore the opener on Escape without taking
 // focus back from an unrelated window the user switched to.
 if(parent){
  const QPointer<QWidget> opener=parent->window()->focusWidget();
  connect(this,&QDialog::finished,parent,[parent,opener]{
   QTimer::singleShot(0,parent,[parent,opener]{
    if(!parent->isVisible()||!opener||!opener->isVisible())return;
    if(auto* active=QApplication::activeWindow();active&&active!=parent->window())return;
    parent->window()->activateWindow();
    opener->setFocus(Qt::OtherFocusReason);
   });
  });
 }
 const auto error=qr::encode(url.toUtf8(),matrix_);
 auto* frame=new QVBoxLayout(this);frame->setContentsMargins(0,0,0,0);frame->setSpacing(0);
 Ui::WindowHeader::install(this,frame,nullptr,Ui::WindowHeader::Density::Compact)->setDocument(putgd::strings::ui::qr_code_window::title(name));
 auto* box=new QVBoxLayout;frame->addLayout(box,1);box->setContentsMargins(space(Space::l),space(Space::l),space(Space::l),space(Space::l));box->setSpacing(space(Space::m));

 code_=new QrCodeView(matrix_,this);code_->setObjectName("historyQrImage");box->addWidget(code_,1);
 // The link the code holds, in full, so it can be checked before scanning.
 auto* link=Ui::label(url,"meta",this);link->setObjectName("historyQrLink");link->setWordWrap(true);link->setTextInteractionFlags(Qt::TextSelectableByMouse);link->setMaximumWidth(qr::windowArea);box->addWidget(link);
 status_=Ui::label({},"meta",this);status_->setObjectName("historyQrStatus");status_->setWordWrap(true);status_->hide();box->addWidget(status_);
 if(error)Ui::feedback(status_,error.message,true);
 auto* buttons=new QHBoxLayout;buttons->setSpacing(space(Space::s));
 copy_=new QPushButton(Ui::icon("copy"),putgd::strings::ui::qr_code_window::copy_image(),this);copy_->setObjectName("historyQrCopy");copy_->setToolTip(putgd::strings::ui::qr_code_window::copy_the_qr_code_as());
 save_=new QPushButton(Ui::icon("download"),putgd::strings::ui::qr_code_window::save(),this);save_->setObjectName("historyQrSave");save_->setToolTip(putgd::strings::ui::qr_code_window::save_the_qr_code_as());save_->setAccessibleName(putgd::strings::ui::qr_code_window::save_qr_code());
 auto* close=new QPushButton(putgd::strings::ui::qr_code_window::close(),this);close->setObjectName("historyQrClose");close->setDefault(true);
 for(auto* button:{copy_,save_}){button->setEnabled(!error);buttons->addWidget(button);}
 buttons->addStretch();buttons->addWidget(close);box->addLayout(buttons);
 chooser_=new FileDialog(this);
 connect(copy_,&QPushButton::clicked,this,&QrCodeWindow::copyImage);connect(save_,&QPushButton::clicked,this,&QrCodeWindow::saveImage);connect(close,&QPushButton::clicked,this,&QDialog::accept);
}
int QrCodeWindow::modulePixels() const {return static_cast<const QrCodeView*>(code_)->modulePixels();}
QJsonObject QrCodeWindow::state() const {
 const int scale=modulePixels();
 return {{"shown",isVisible()},{"historyId",historyId_},{"modules",matrix_.size},{"modulePixels",scale},{"codePixels",matrix_.edge()*scale},{"exportPixels",matrix_.edge()*qr::exportScale(matrix_)},{"last",last_}};
}
void QrCodeWindow::copyImage() {
 if(!actions_.copy)return;copy_->setEnabled(false);
 actions_.copy([g=QPointer<QrCodeWindow>(this)](Error e,QJsonObject result){
  if(!g)return;g->copy_->setEnabled(true);g->last_={{"action","copy"},{"copyStatus",result["copyStatus"].toString(e?"failed":"copied")}};if(e)g->last_["error"]=e.code;
  const auto status=g->last_["copyStatus"].toString();
  Ui::feedback(g->status_,e?e.message:status=="suppressed"?putgd::strings::ui::qr_code_window::not_copied_because_your_clipboard():putgd::strings::ui::qr_code_window::qr_code_copied(),bool(e)||status!="copied");
 });
}
void QrCodeWindow::saveImage() {
 if(!actions_.save||chooser_->isOpen())return;
 auto file=name_;const auto dot=file.lastIndexOf('.');if(dot>0)file.truncate(dot);
 chooseSave(file.isEmpty()?putgd::strings::ui::qr_code_window::file_name_link():putgd::strings::ui::qr_code_window::file_name(file));
}
void QrCodeWindow::chooseSave(const QString& path){
 const QFileInfo target(path);
 chooser_->open({FileDialog::Mode::Save,putgd::strings::core::window::title(putgd::strings::ui::qr_code_window::save_qr_code_topic()),target.absolutePath(),target.fileName(),{{putgd::strings::ui::qr_code_window::png_image(),{"*.png"}}}},[g=QPointer<QrCodeWindow>(this)](const FileDialog::Result& chosen){
  if(!g)return;
  if(chosen.failed()){Ui::feedback(g->status_,chosen.error,true);return;}
  if(!chosen.chosen())return;
  auto path=chosen.path;const bool confirmed=path.endsWith(".png",Qt::CaseInsensitive);if(!confirmed)path+=".png";
  if(!confirmed&&(QFileInfo::exists(path)||QFileInfo(path).isSymLink())){g->chooseSave(path);return;}
  g->save_->setEnabled(false);
  g->actions_.save(path,confirmed,[g](Error e,QJsonObject result){
   if(!g)return;g->save_->setEnabled(true);g->last_={{"action","save"},{"saved",!e}};if(e)g->last_["error"]=e.code;else g->last_["path"]=result["path"];
   Ui::feedback(g->status_,e?e.message:putgd::strings::ui::qr_code_window::qr_code_saved(),bool(e));
  });
 });
}
}
