#pragma once
#include <dlfcn.h>
#include <thread>
namespace putgd {
// Starts fontconfig's own set-up (every configuration file and font cache, 10 to
// 15 ms with a distribution's full set) on a worker before the selector's Qt
// exists. The pill font's preload, which waits for this worker, then finds it
// done and the hint is ready for the selector's first frame, not two frames
// later. FcInit is a dependency of QtGui, so it is looked up rather than linked;
// where it isn't there, nothing starts. The caller joins the thread.
[[nodiscard]] inline std::thread warmFontconfig() {
 using Init=int(*)();
 const auto init=reinterpret_cast<Init>(dlsym(RTLD_DEFAULT,"FcInit"));
 if(!init)return {};
 return std::thread([init]{init();});
}
}
