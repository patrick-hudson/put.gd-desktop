#include "X11ScrollInjector.h"
#include "DebugLog.h"
#include <QByteArray>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <thread>
#include <xcb/xcb.h>
#include <xcb/xinput.h>
#include <xcb/xtest.h>
#include "putgd/strings/record.h"

namespace putgd::record {
X11ScrollInjector::X11ScrollInjector() {
    int screen = 0;
    connection_ = xcb_connect(nullptr, &screen);
    if (!connection_ || xcb_connection_has_error(connection_)) { reason_ = putgd::strings::record::x11_scroll_injector::cannot_connect_to_the_x11(); return; }
    auto roots = xcb_setup_roots_iterator(xcb_get_setup(connection_));
    for (int i = 0; i < screen && roots.rem; ++i) xcb_screen_next(&roots);
    if (!roots.data) { reason_ = putgd::strings::record::x11_scroll_injector::the_x11_display_has_no(); return; }
    root_ = roots.data->root;
    const auto* extension = xcb_get_extension_data(connection_, &xcb_test_id);
    if (!extension || !extension->present) { reason_ = putgd::strings::record::x11_scroll_injector::the_x_server_has_no(); return; }
    std::unique_ptr<xcb_test_get_version_reply_t, decltype(&free)> version(xcb_test_get_version_reply(connection_, xcb_test_get_version(connection_, XCB_TEST_MAJOR_VERSION, XCB_TEST_MINOR_VERSION), nullptr), free);
    if (!version) { reason_ = putgd::strings::record::x11_scroll_injector::the_x_server_did_answer(); return; }
    // XInput 2 raw events, where the server has them (2.1 or later).
    const auto* input = xcb_get_extension_data(connection_, &xcb_input_id);
    if (!input || !input->present) return;
    std::unique_ptr<xcb_input_xi_query_version_reply_t, decltype(&free)> xi(xcb_input_xi_query_version_reply(connection_, xcb_input_xi_query_version(connection_, 2, 2), nullptr), free);
    if (!xi || xi->major_version < 2 || (xi->major_version == 2 && xi->minor_version < 1)) return;
    inputOpcode_ = input->major_opcode;
    std::unique_ptr<xcb_input_xi_query_device_reply_t, decltype(&free)> devices(xcb_input_xi_query_device_reply(connection_, xcb_input_xi_query_device(connection_, XCB_INPUT_DEVICE_ALL), nullptr), free);
    if (!devices) return;
    for (auto it = xcb_input_xi_query_device_infos_iterator(devices.get()); it.rem; xcb_input_xi_device_info_next(&it)) {
        const QByteArray name(xcb_input_xi_device_info_name(it.data), xcb_input_xi_device_info_name_length(it.data));
        if (name.contains("XTEST")) xtestDevices_.push_back(it.data->deviceid);
    }
    struct { xcb_input_event_mask_t head; uint32_t mask; } selection{{XCB_INPUT_DEVICE_ALL_MASTER, 1},
        XCB_INPUT_XI_EVENT_MASK_RAW_MOTION | XCB_INPUT_XI_EVENT_MASK_RAW_BUTTON_PRESS};
    auto* error = xcb_request_check(connection_, xcb_input_xi_select_events_checked(connection_, root_, 1, &selection.head));
    if (error) { free(error); return; }
    raw_ = true;
}
bool X11ScrollInjector::handMoved(bool discard) {
    bool moved = false;
    if (!raw_) return false;
    while (xcb_generic_event_t* event = xcb_poll_for_event(connection_)) {
        const auto* generic = reinterpret_cast<const xcb_ge_generic_event_t*>(event);
        if (!discard && (event->response_type & 0x7f) == XCB_GE_GENERIC && generic->extension == inputOpcode_ &&
            (generic->event_type == XCB_INPUT_RAW_MOTION || generic->event_type == XCB_INPUT_RAW_BUTTON_PRESS)) {
            const uint16_t source = reinterpret_cast<const xcb_input_raw_button_press_event_t*>(event)->sourceid;
            if (std::find(xtestDevices_.begin(), xtestDevices_.end(), source) == xtestDevices_.end()) moved = true;
        }
        free(event);
    }
    return moved;
}
X11ScrollInjector::~X11ScrollInjector() {
    if (connection_) xcb_disconnect(connection_);
}
void X11ScrollInjector::setArea(const QRect& desktop, const QSize&) {
    std::lock_guard lock(mutex_);
    area_ = desktop;  // root pixels are stream pixels: ximagesrc reads the root
}
bool X11ScrollInjector::query(int* x, int* y, unsigned* mask) {
    std::unique_ptr<xcb_query_pointer_reply_t, decltype(&free)> reply(xcb_query_pointer_reply(connection_, xcb_query_pointer(connection_, root_), nullptr), free);
    if (!reply) return false;
    if (x) *x = reply->root_x;
    if (y) *y = reply->root_y;
    if (mask) *mask = reply->mask;
    return true;
}
// A round trip: the server has handled every event sent before it.
bool X11ScrollInjector::sync() {
    std::unique_ptr<xcb_get_input_focus_reply_t, decltype(&free)> reply(xcb_get_input_focus_reply(connection_, xcb_get_input_focus(connection_), nullptr), free);
    return reply && !xcb_connection_has_error(connection_);
}
bool X11ScrollInjector::waitReady(const std::atomic<bool>& stop) {
    if (!reason_.isEmpty()) return false;
    std::lock_guard lock(mutex_);
    constexpr unsigned modifiers = XCB_MOD_MASK_SHIFT | XCB_MOD_MASK_CONTROL | XCB_MOD_MASK_1 | XCB_MOD_MASK_4;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(modifierWaitMs);
    for (;;) {
        unsigned mask = 0;
        if (!query(nullptr, nullptr, &mask)) return false;
        if (!(mask & modifiers)) return true;
        if (stop.load() || std::chrono::steady_clock::now() >= deadline) { debugLog(QStringLiteral("scroll xtest: modifier keys still down (mask %1)").arg(mask & modifiers)); return false; }
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
}
bool X11ScrollInjector::movePointer(QPoint streamPixel) {
    if (!reason_.isEmpty()) return false;
    std::lock_guard lock(mutex_);
    if (!saved_) {
        // Where the user had the pointer, for restorePointer.
        if (!query(&savedX_, &savedY_, nullptr)) return false;
        saved_ = true;
    }
    // Before the capture places the pointer (auto-scroll just turned on, or
    // back after the hand): what the hand did until now, the click on
    // Auto-scroll included, is not about this motion. The Gate does not ask
    // before it (skipCheck), so the queue is emptied here, or the next check
    // took the click for the hand and paused at once (Cinnamon, #1548).
    if (!placed_) handMoved(true);
    const QPoint root = area_.topLeft() + streamPixel;
    // detail 0: absolute root coordinates.
    xcb_test_fake_input(connection_, XCB_MOTION_NOTIFY, 0, XCB_CURRENT_TIME, root_, int16_t(root.x()), int16_t(root.y()), 0);
    placed_ = true;
    taken_ = false;
    placedX_ = root.x();
    placedY_ = root.y();
    return sync();
}
bool X11ScrollInjector::movedByUser() {
    // The hand's raw events first (they survive the capture's own absolute
    // moves), then the place, where the server has no raw events.
    if (handMoved(!placed_)) return true;
    int x = 0, y = 0;
    return placed_ && query(&x, &y, nullptr) && (std::abs(x - placedX_) > 1 || std::abs(y - placedY_) > 1);
}
bool X11ScrollInjector::userHasPointer() {
    if (!reason_.isEmpty()) return false;
    std::lock_guard lock(mutex_);
    const bool moved = movedByUser();
    // The next motion is the capture's again (after Resume): measured from there.
    if (moved) { placed_ = false; taken_ = true; }
    return moved;
}
bool X11ScrollInjector::scroll(int units) {
    if (!reason_.isEmpty() || units == 0) return false;
    std::lock_guard lock(mutex_);
    const uint8_t button = units > 0 ? 5 : 4;  // 5 = wheel down, 4 = wheel up
    for (int i = 0; i < std::abs(units); ++i) {
        xcb_test_fake_input(connection_, XCB_BUTTON_PRESS, button, XCB_CURRENT_TIME, XCB_NONE, 0, 0, 0);
        xcb_test_fake_input(connection_, XCB_BUTTON_RELEASE, button, XCB_CURRENT_TIME, XCB_NONE, 0, 0, 0);
    }
    return sync();
}
void X11ScrollInjector::restorePointer() {
    if (!reason_.isEmpty()) return;
    std::lock_guard lock(mutex_);
    if (!saved_) return;
    saved_ = false;
    // The user took the pointer during the capture: it stays where they put it.
    if (taken_ || movedByUser()) return;
    xcb_test_fake_input(connection_, XCB_MOTION_NOTIFY, 0, XCB_CURRENT_TIME, root_, int16_t(savedX_), int16_t(savedY_), 0);
    sync();
}
}
