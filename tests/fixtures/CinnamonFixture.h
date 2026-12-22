#pragma once
#include "X11DesktopFixture.h"
#include "platform/x11/X11Reply.h"
#include <QDBusConnection>
#include <QImage>
#include <QObject>
#include <QTimer>
// Cinnamon on the disposable bus and display. A drawing reaches the screen only after
// its picture is written; until then the screen shows a window that has already closed.
class CinnamonFixture final:public QObject {
 Q_OBJECT
 Q_CLASSINFO("D-Bus Interface","org.Cinnamon")
public:
 explicit CinnamonFixture(X11DesktopFixture& closed):closed_(closed),c_(closed.connection){
  root_=xcb_setup_roots_iterator(xcb_get_setup(c_)).data->root;leader_=xcb_generate_id(c_);
  xcb_create_window(c_,XCB_COPY_FROM_PARENT,leader_,root_,-10,-10,1,1,0,XCB_WINDOW_CLASS_INPUT_OUTPUT,XCB_COPY_FROM_PARENT,0,nullptr);
  const auto supporting=putgd::x11::internAtom(c_,"_NET_SUPPORTING_WM_CHECK");
  for(const auto window:{root_,leader_})xcb_change_property(c_,XCB_PROP_MODE_REPLACE,window,supporting,XCB_ATOM_WINDOW,32,1,&leader_);
  xcb_change_property(c_,XCB_PROP_MODE_REPLACE,leader_,putgd::x11::internAtom(c_,"_MUFFIN_VERSION"),putgd::x11::internAtom(c_,"UTF8_STRING"),8,5,"6.6.0");
  xcb_set_selection_owner(c_,leader_,putgd::x11::internAtom(c_,"_NET_WM_CM_S0"),XCB_CURRENT_TIME);closed_.inputFocus();
  auto bus=QDBusConnection::sessionBus();registered=bus.registerObject("/org/Cinnamon",this,QDBusConnection::ExportAllSlots)&&bus.registerService("org.Cinnamon");
 }
 ~CinnamonFixture(){
  auto bus=QDBusConnection::sessionBus();bus.unregisterService("org.Cinnamon");bus.unregisterObject("/org/Cinnamon");
  xcb_delete_property(c_,root_,putgd::x11::internAtom(c_,"_NET_SUPPORTING_WM_CHECK"));xcb_destroy_window(c_,leader_);closed_.inputFocus();
 }
 bool registered=false,draws=true;
public slots:
 void ScreenshotArea(bool,int,int,int width,int height,bool,const QString& path){
  if(!draws)return;
  QTimer::singleShot(0,this,[this,width,height,path]{
   if(drawn_){xcb_unmap_window(c_,closed_.window);closed_.inputFocus();}
   drawn_=true;QImage picture(width,height,QImage::Format_RGB32);picture.fill(Qt::black);picture.save(path,"PNG");
  });
 }
private:
 X11DesktopFixture& closed_;xcb_connection_t* c_;xcb_window_t root_=0,leader_=0;bool drawn_=false;
};
