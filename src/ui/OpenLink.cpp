#include "OpenLink.h"
#include <QGuiApplication>
#ifdef PUTGD_XDG_ACTIVATION
#include <QtGui/qguiapplication_platform.h>
#if QT_VERSION >= QT_VERSION_CHECK(6,5,0)
#define PUTGD_WINDOW_TOKEN 1
#include "core/ActivationToken.h"
#include "xdg-activation-v1-client-protocol.h"
#include <QScopeGuard>
#include <cstring>
#include <unistd.h>
#include <wayland-client.h>
#endif
#endif

namespace putgd::Ui {
namespace {
#ifdef PUTGD_WINDOW_TOKEN
struct Asked {wl_surface* focused=nullptr;xdg_activation_v1* activation=nullptr;QString token;};
const wl_registry_listener globals{
 [](void* data,wl_registry* registry,uint32_t name,const char* interface,uint32_t){
  if(!std::strcmp(interface,xdg_activation_v1_interface.name))static_cast<Asked*>(data)->activation=static_cast<xdg_activation_v1*>(wl_registry_bind(registry,name,&xdg_activation_v1_interface,1));
 },
 [](void*,wl_registry*,uint32_t){}
};
const wl_keyboard_listener focus{
 [](void*,wl_keyboard*,uint32_t,int32_t fd,uint32_t){::close(fd);},
 [](void* data,wl_keyboard*,uint32_t,wl_surface* surface,wl_array*){static_cast<Asked*>(data)->focused=surface;},
 [](void* data,wl_keyboard*,uint32_t,wl_surface*){static_cast<Asked*>(data)->focused=nullptr;},
 [](void*,wl_keyboard*,uint32_t,uint32_t,uint32_t,uint32_t){},
 [](void*,wl_keyboard*,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t){},
 [](void*,wl_keyboard*,int32_t,int32_t){}
};
const xdg_activation_token_v1_listener given{[](void* data,xdg_activation_token_v1*,const char* token){static_cast<Asked*>(data)->token=QString::fromUtf8(token);}};
// The desktop checks the window and the last press, so both go with the request. Everything here is on a queue of
// its own, as in ShortcutKeyboard: Qt's events stay untouched, and each round trip only waits for the compositor.
QString windowToken(){
 auto* native=qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
 if(!native||!native->display()||!native->seat()||!native->keyboard()||!native->lastInputSerial())return {};
 Asked asked;auto* display=native->display();auto* queue=wl_display_create_queue(display);
 auto* onQueue=static_cast<wl_display*>(wl_proxy_create_wrapper(display));auto* seat=static_cast<wl_seat*>(wl_proxy_create_wrapper(native->seat()));
 wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(onQueue),queue);wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(seat),queue);
 auto* registry=wl_display_get_registry(onQueue);wl_registry_add_listener(registry,&globals,&asked);
 // Qt keeps its windows' surfaces private; a new keyboard is told which one has the focus.
 auto* keyboard=wl_seat_get_keyboard(seat);wl_keyboard_add_listener(keyboard,&focus,&asked);
 xdg_activation_token_v1* request=nullptr;
 const auto done=qScopeGuard([&]{
  if(request)xdg_activation_token_v1_destroy(request);
  if(asked.activation)xdg_activation_v1_destroy(asked.activation);
  if(wl_proxy_get_version(reinterpret_cast<wl_proxy*>(keyboard))>=WL_KEYBOARD_RELEASE_SINCE_VERSION)wl_keyboard_release(keyboard);else wl_keyboard_destroy(keyboard);
  wl_registry_destroy(registry);wl_proxy_wrapper_destroy(seat);wl_proxy_wrapper_destroy(onQueue);wl_display_flush(display);wl_event_queue_destroy(queue);
 });
 if(wl_display_roundtrip_queue(display,queue)<0||!asked.activation||!asked.focused)return {};
 request=xdg_activation_v1_get_activation_token(asked.activation);xdg_activation_token_v1_add_listener(request,&given,&asked);
 xdg_activation_token_v1_set_serial(request,native->lastInputSerial(),native->lastInputSeat()?native->lastInputSeat():native->seat());
 xdg_activation_token_v1_set_surface(request,asked.focused);xdg_activation_token_v1_commit(request);
 if(wl_display_roundtrip_queue(display,queue)<0||!validActivationToken(asked.token))return {};
 return asked.token;
}
#else
QString windowToken(){return {};}
#endif
}
void openLink(const QUrl& link,host::Opened done){host::openLink(link,std::move(done),windowToken());}
}
