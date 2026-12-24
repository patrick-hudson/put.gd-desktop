#include "WindowActivation.h"
#ifdef PUTGD_WAYLAND_RESTORE
#include "platform/wayland/MinimizedWindow.h"
#endif
#ifdef PUTGD_HYPRLAND_ACTIVATION
#include "core/HostEnvironment.h"
#include "platform/NativeSession.h"
#include "platform/hyprland/HyprlandIpc.h"
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QRegularExpression>
#endif

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QTimer>
#include <QWidget>
#include <QWindow>
#include <memory>
#ifdef PUTGD_X11_ACTIVATION
#include "platform/x11/X11Reply.h"
#include <QtGui/qguiapplication_platform.h>
#include <algorithm>
#endif

namespace putgd {
namespace {
constexpr auto tokenVariable = "XDG_ACTIVATION_TOKEN";

#ifdef PUTGD_X11_ACTIVATION
xcb_connection_t* x11Connection()
{
    auto* native = qGuiApp ? qGuiApp->nativeInterface<QNativeInterface::QX11Application>() : nullptr;
    return native ? native->connection() : nullptr;
}
#endif

bool runningOnX11()
{
#ifdef PUTGD_X11_ACTIVATION
    return x11Connection() != nullptr;
#else
    return false;
#endif
}

// Qt asks an X11 window manager with the time of the last event this process saw. The hotkey went to another process,
// and its Ctrl and Shift to the window in use, so that request is the older one and is refused (#3536).
bool askedWithItsTime(QWidget* window, const QString& token)
{
#ifdef PUTGD_X11_ACTIVATION
    auto* connection = x11Connection();
    const auto time = x11ActivationTime(token);
    if (!connection || !time) return false;
    const auto id = xcb_window_t(window->window()->winId());
    const auto place = x11::reply(xcb_get_geometry_reply(connection, xcb_get_geometry(connection, id), nullptr));
    if (!place) return false;
    const auto active = x11::internAtom(connection, "_NET_ACTIVE_WINDOW");
    const auto supported = x11::reply(xcb_get_property_reply(connection, xcb_get_property(connection, 0, place->root,
        x11::internAtom(connection, "_NET_SUPPORTED"), XCB_ATOM_ATOM, 0, 1024), nullptr));
    if (!active || !supported || supported->format != 32) return false;
    const auto* atoms = static_cast<const xcb_atom_t*>(xcb_get_property_value(supported.get()));
    const auto* end = atoms + supported->value_len;
    if (std::find(atoms, end, active) == end) return false;
    xcb_client_message_event_t event{};
    event.response_type = XCB_CLIENT_MESSAGE;
    event.format = 32;
    event.window = id;
    event.type = active;
    event.data.data32[0] = 1; // from an application, not a taskbar
    event.data.data32[1] = *time;
    xcb_send_event(connection, 0, place->root, XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                   reinterpret_cast<const char*>(&event));
    xcb_flush(connection);
    return true;
#else
    Q_UNUSED(window);
    Q_UNUSED(token);
    return false;
#endif
}

#ifdef PUTGD_HYPRLAND_ACTIVATION
bool hyprlandDesktop()
{
    if (desktopNamesHyprland()) return true;
    if (!qEnvironmentVariableIsEmpty("XDG_CURRENT_DESKTOP")) return false;
    // putgd-ui --edit-image clears XDG_CURRENT_DESKTOP for Qt's generic theme after host::keep() (#3828).
    for (const auto& desktop : host::environment().value(QStringLiteral("XDG_CURRENT_DESKTOP")).split(':', Qt::SkipEmptyParts))
        if (desktop.compare(QLatin1String("Hyprland"), Qt::CaseInsensitive) == 0) return true;
    return false;
}

// Hyprland leaves misc:focus_on_activate off by default, so an xdg-activation request
// only marks the window urgent even with a click's token, and its global shortcuts carry
// no token (#3550). Ask Hyprland to focus this process's own window, only when a click or
// hotkey asked for it.
void focusOnHyprland(QWidget* window)
{
    if (!window || !hyprlandDesktop() || HyprlandIpc::requestSocket().isEmpty()) return;
    auto* top = window->window();
    if (!top) return;
    const bool wayland = QGuiApplication::platformName().startsWith(QLatin1String("wayland"));
    if (wayland && top->isActiveWindow()) return;
    const auto* native = top->windowHandle();
    const QString title = native && !native->title().isEmpty() ? native->title() : top->windowTitle();
    if (title.isEmpty()) return;
    const qint64 pid = QCoreApplication::applicationPid();
    QPointer<QWidget> guard(top);
    auto* ipc = new HyprlandIpc(top);
    ipc->json(QStringLiteral("j/clients"), [ipc, guard, wayland, pid, title](QJsonDocument document, Error error) {
        if (error || !guard || (wayland && guard->isActiveWindow()) || !document.isArray()) { ipc->deleteLater(); return; }
        static const QRegularExpression hexAddress(QStringLiteral("^0x[0-9a-fA-F]+$"));
        int matches = 0;
        QString address;
        bool floating = false;
        for (const auto& value : document.array()) {
            const auto client = value.toObject();
            if (!client["mapped"].toBool(false)) continue;
            if (client["pid"].toInteger(-1) != pid) continue;
            if (client["title"].toString() != title) continue;
            if (++matches > 1) { ipc->deleteLater(); return; }
            address = client["address"].toString();
            floating = client["floating"].toBool(false);
        }
        if (matches != 1 || !hexAddress.match(address).hasMatch()) { ipc->deleteLater(); return; }
        // Focusing a floating window does not raise it above another floating window on Hyprland.
        auto raiseFloating = [ipc, guard, address, floating](bool legacy) {
            if (!floating || !guard) { ipc->deleteLater(); return; }
            const QString command = legacy
                ? QStringLiteral("dispatch alterzorder top,address:%1").arg(address)
                : QStringLiteral("dispatch hl.dsp.window.alter_zorder({ mode = \"top\", window = \"address:%1\" })").arg(address);
            ipc->request(command, [ipc](QByteArray, Error) { ipc->deleteLater(); });
        };
        // Hyprland 0.56+ with a Lua configuration takes the dispatcher as Lua; older ones the legacy form.
        ipc->request(QStringLiteral("dispatch hl.dsp.focus({ window = \"address:%1\" })").arg(address),
                     [ipc, guard, wayland, address, raiseFloating](QByteArray reply, Error err) {
            if (!err && !HyprlandIpc::okReply(reply) && guard && !(wayland && guard->isActiveWindow())) {
                ipc->request(QStringLiteral("dispatch focuswindow address:%1").arg(address),
                             [ipc, raiseFloating](QByteArray legacyReply, Error legacyErr) {
                    if (!legacyErr && HyprlandIpc::okReply(legacyReply)) { raiseFloating(true); return; }
                    ipc->deleteLater();
                });
                return;
            }
            if (!err && HyprlandIpc::okReply(reply)) { raiseFloating(false); return; }
            ipc->deleteLater();
        });
    });
}
#endif
}

void activateWindow(QWidget* window, const QString& token)
{
    if (!window) return;
    const bool withToken = validActivationToken(token);
    // GNOME on Wayland with Xwayland running issues xdg-activation tokens ending in _TIME<number>;
    // treat _TIME as an X11 timestamp only when this process runs on X11 (#3822).
    const bool xdgToken = withToken && !isHyprlandActivationToken(token) && !(runningOnX11() && x11ActivationTime(token));
    // Never pass on a stale token from the environment this process started with.
    qunsetenv(tokenVariable);
    if (xdgToken) qputenv(tokenVariable, token.toLatin1());
    if (window->isMinimized()) window->showNormal();
    else window->show();
    window->raise();
    // Qt 6.8+ already activates a newly shown window, using and clearing the
    // token; ask again only when it is still there, or when there is none.
    if (withToken && askedWithItsTime(window, token)) { /* a second request with Qt's older time would be refused */ }
    else if (!xdgToken || qEnvironmentVariableIsSet(tokenVariable)) window->activateWindow();
    qunsetenv(tokenVariable);
    restoreIfMinimized(window);
#ifdef PUTGD_HYPRLAND_ACTIVATION
    if (withToken) focusOnHyprland(window);
#endif
}

void restoreIfMinimized(QWidget* window)
{
#ifdef PUTGD_WAYLAND_RESTORE
    restoreMinimized(window);
#else
    Q_UNUSED(window);
#endif
}

bool hasActiveWindow()
{
#ifdef PUTGD_X11_ACTIVATION
    // Here Qt takes a window for focused as soon as it asked for it, also when the window manager then refuses.
    if (auto* connection = x11Connection()) {
        const auto root = xcb_setup_roots_iterator(xcb_get_setup(connection)).data->root;
        const auto active = x11::reply(xcb_get_property_reply(connection, xcb_get_property(connection, 0, root,
            x11::internAtom(connection, "_NET_ACTIVE_WINDOW"), XCB_ATOM_WINDOW, 0, 1), nullptr));
        if (active && active->format == 32 && active->value_len == 1) {
            const auto id = *static_cast<const xcb_window_t*>(xcb_get_property_value(active.get()));
            const auto windows = QGuiApplication::allWindows();
            return std::any_of(windows.begin(), windows.end(), [id](QWindow* window) { return window->handle() && window->winId() == id; });
        }
    }
#endif
    return QGuiApplication::focusWindow();
}

void whenActivated(QWidget* window, int timeoutMs, std::function<void(bool)> done)
{
    if (!window) { done(false); return; }
    if (window->isActiveWindow() && !window->isMinimized()) { done(true); return; }
    // The window owns the timer, so a window destroyed first never answers.
    auto* timer = new QTimer(window);
    timer->setInterval(25);
    auto clock = std::make_shared<QElapsedTimer>();
    clock->start();
    QObject::connect(timer, &QTimer::timeout, timer, [timer, window, timeoutMs, clock, done] {
        const bool active = window->isActiveWindow() && !window->isMinimized();
        if (!active && clock->elapsed() < timeoutMs) return;
        timer->stop();
        timer->deleteLater();
        done(active);
    });
    timer->start();
}
}
