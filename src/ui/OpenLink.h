#pragma once
#include "platform/HostOpen.h"

namespace putgd::Ui {
// host::openLink for a click in one of put.gd's windows. On Wayland a browser that is already open may only come
// forward with a token, which the desktop gives to the window the click was in (#3127).
void openLink(const QUrl& link,host::Opened done={});
}
