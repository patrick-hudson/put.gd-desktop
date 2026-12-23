#include "MinimizedWindow.h"
#include "EventPump.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"

#include <QGuiApplication>
#include <QSocketNotifier>
#include <QTimer>
#include <QWidget>
#include <QWindow>
#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

namespace putgd {
namespace {
// One short connection of its own: Qt 6.4 has no public way to its display.
class Restore final : public QObject {
public:
    Restore(QObject* parent, QString appId, QString title)
        : QObject(parent), appId_(std::move(appId)), title_(std::move(title)), display_(wl_display_connect(nullptr))
    {
        if (!display_) { end(); return; }
        registry_ = wl_display_get_registry(display_);
        static const wl_registry_listener listener{global, [](void*, wl_registry*, uint32_t) {}};
        wl_registry_add_listener(registry_, &listener, this);
        afterSync(&Restore::listed);
        notifier_ = new QSocketNotifier(wl_display_get_fd(display_), QSocketNotifier::Read, this);
        connect(notifier_, &QSocketNotifier::activated, this, &Restore::events);
        QTimer::singleShot(3000, this, &Restore::end);
        flush();
    }
    ~Restore() override
    {
        if (!display_) return;
        for (const auto& window : windows_) if (window->handle) zwlr_foreign_toplevel_handle_v1_destroy(window->handle);
        if (sync_) wl_callback_destroy(sync_);
        if (list_) zwlr_foreign_toplevel_manager_v1_destroy(list_);
        if (seat_) wl_seat_destroy(seat_);
        if (registry_) wl_registry_destroy(registry_);
        wl_display_disconnect(display_);
    }

private:
    struct Window {
        zwlr_foreign_toplevel_handle_v1* handle = nullptr;
        QString appId, title;
        bool minimized = false;
    };

    static void global(void* data, wl_registry* registry, uint32_t id, const char* interface, uint32_t version)
    {
        auto* self = static_cast<Restore*>(data);
        if (!self->seat_ && !std::strcmp(interface, wl_seat_interface.name)) {
            self->seat_ = static_cast<wl_seat*>(wl_registry_bind(registry, id, &wl_seat_interface, 1));
        } else if (!self->list_ && !std::strcmp(interface, zwlr_foreign_toplevel_manager_v1_interface.name)) {
            self->list_ = static_cast<zwlr_foreign_toplevel_manager_v1*>(
                wl_registry_bind(registry, id, &zwlr_foreign_toplevel_manager_v1_interface, std::min(version, 3u)));
            static const zwlr_foreign_toplevel_manager_v1_listener listener{toplevel, [](void*, zwlr_foreign_toplevel_manager_v1*) {}};
            zwlr_foreign_toplevel_manager_v1_add_listener(self->list_, &listener, self);
        }
    }
    static void toplevel(void* data, zwlr_foreign_toplevel_manager_v1*, zwlr_foreign_toplevel_handle_v1* handle)
    {
        using Handle = zwlr_foreign_toplevel_handle_v1;
        auto* self = static_cast<Restore*>(data);
        self->windows_.push_back(std::make_unique<Window>());
        auto* window = self->windows_.back().get();
        window->handle = handle;
        static const zwlr_foreign_toplevel_handle_v1_listener listener{
            [](void* data, Handle*, const char* title) { static_cast<Window*>(data)->title = QString::fromUtf8(title); },
            [](void* data, Handle*, const char* appId) { static_cast<Window*>(data)->appId = QString::fromUtf8(appId); },
            [](void*, Handle*, wl_output*) {}, [](void*, Handle*, wl_output*) {},
            [](void* data, Handle*, wl_array* states) {
                const auto* first = static_cast<const uint32_t*>(states->data);
                const auto* last = first + states->size / sizeof(uint32_t);
                static_cast<Window*>(data)->minimized = std::find(first, last, uint32_t(ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED)) != last;
            },
            [](void*, Handle*) {},
            [](void* data, Handle* handle) { // closed meanwhile
                static_cast<Window*>(data)->handle = nullptr;
                zwlr_foreign_toplevel_handle_v1_destroy(handle);
            },
            [](void*, Handle*, Handle*) {}};
        zwlr_foreign_toplevel_handle_v1_add_listener(handle, &listener, window);
    }

    // The desktop has the list, or not: ask for it, and it sends every window at once.
    void listed()
    {
        if (list_ && seat_) afterSync(&Restore::choose);
        else end();
    }
    void choose()
    {
        Window* found = nullptr;
        for (const auto& window : windows_) {
            if (!window->handle || !window->minimized || window->appId != appId_ || window->title != title_) continue;
            if (found) { end(); return; }
            found = window.get();
        }
        if (!found) { end(); return; }
        zwlr_foreign_toplevel_handle_v1_activate(found->handle, seat_);
        // A connection closed right after the request could take the request with it.
        afterSync(&Restore::end);
    }

    void afterSync(void (Restore::*next)())
    {
        next_ = next;
        sync_ = wl_display_sync(display_);
        static const wl_callback_listener listener{[](void* data, wl_callback* callback, uint32_t) {
            auto* self = static_cast<Restore*>(data);
            wl_callback_destroy(callback);
            self->sync_ = nullptr;
            (self->*self->next_)();
        }};
        wl_callback_add_listener(sync_, &listener, this);
    }
    void events()
    {
        if (!wayland::pump(display_)) end();
        else flush();
    }
    void flush()
    {
        // These few requests always fit in the socket's buffer.
        bool pending = false;
        if (!wayland::flush(display_, pending) || pending) end();
    }
    void end()
    {
        if (notifier_) notifier_->setEnabled(false);
        deleteLater();
    }

    const QString appId_, title_;
    wl_display* display_ = nullptr;
    wl_registry* registry_ = nullptr;
    wl_seat* seat_ = nullptr;
    zwlr_foreign_toplevel_manager_v1* list_ = nullptr;
    wl_callback* sync_ = nullptr;
    void (Restore::*next_)() = nullptr;
    QSocketNotifier* notifier_ = nullptr;
    std::vector<std::unique_ptr<Window>> windows_;
};
}

void restoreMinimized(QWidget* window)
{
    const auto* native = window ? window->window()->windowHandle() : nullptr;
    if (!native || native->title().isEmpty() || !QGuiApplication::platformName().startsWith(QLatin1String("wayland"))) return;
    new Restore(window, QGuiApplication::desktopFileName(), native->title());
}
}
