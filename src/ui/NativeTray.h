#pragma once
#include <functional>
#include "IconArt.h"
#include "TrayMenu.h"
#include <QDBusConnection>
#include <QJsonObject>
#include <QObject>
#include <QColor>
#include <QUrl>
#include <QHash>
#include <memory>

namespace putgd {
class NativeTrayPrivate;
// A notification button: `label` is shown; invoking it emits notificationAction(key, value).
// onClick: a click on the notification itself does the same (a notification without a link).
struct NotificationAction {QString key, label, value; bool onClick = false;};
// StatusNotifier and dbusmenu transport; no windowing application is required.
// Rendering to a QImage is software-only. Native desktop acceptance is separate
// from tests of these wire methods.
class NativeTray final : public QObject {
 Q_OBJECT
public:
 explicit NativeTray(QObject* parent = nullptr);
 NativeTray(const QDBusConnection& bus, QObject* parent = nullptr);
 ~NativeTray() override;
 bool available() const;
 bool availabilityKnown() const;
 void setActivity(const QColor& color, const QString& description, int percent = -1,int recording = 0,const QString& title = {},IconArt::TrayGlyph glyph = IconArt::TrayGlyph::Mark,bool done = false);
 // Shows the "update" menu entry with this label; empty hides it (#293).
 void setUpdateLabel(const QString& label);
 // The menu's live state (TrayMenu's table): the live block, shortcuts,
 // capture delay, output rows and update label. The host hears what changed.
 void setMenu(const traymenu::State& state);
 // Closes put.gd's own open tray menu when the StatusNotifier host supports
 // replacing the menu path (Cinnamon's xapp-sn-watcher, #3884); no-op elsewhere.
 bool closeMenu();
 // What tray hosts asked of the menu, for agents and the lab (ui.snapshot
 // diagnostics.trayMenu): `shows` counts AboutToShow or AboutToShowGroup calls
 // for the root menu, `opened` and `closed` its "opened" and "closed" events (not
 // every host sends them), `clicked` the last eight rows a host reported clicked
 // ({id, name, label}), and `rows` the top-level rows served now, in order,
 // separators left out ({id, name, label, visible, enabled, submenu}, with
 // `children` carrying submenu descendants in the same shape).
 QJsonObject menuActivity() const;
 // `undelivered`: called when no notification server answered (none on the bus, or it never
 // replied) or too many notifications were already waiting, so the caller can say it another way.
 void notify(const QString& title, const QString& message, bool warning = false, const QUrl& link = {},
             const QList<NotificationAction>& actions = {}, std::function<void()> undelivered = {});
 // Closes every notification this tray sent that its server has not reported
 // closed (CloseNotification), buttons and links with them; how many it asked for,
 // those whose Notify has not been answered yet included (they are closed when
 // their ids arrive). Where the server leaves a closed notification on screen
 // it is dismissed there as well (notifications::dismissCommand).
 // A scroll capture clears the screen of put.gd's own notices this way (#1376).
 // `gone` is called once, when the server has reported all of them closed and
 // every dismissal has run, or closeConfirmMs after the call; never when
 // there was nothing to close.
 int closeNotifications(std::function<void()> gone = {});
 static constexpr int closeConfirmMs = 1000;
 // Closes only recent routine notifications (no warning, no action buttons) whose
 // banner may still be on screen, waiting for NotificationClosed (bounded by
 // recentCloseConfirmMs) before calling `gone`. Returns 0 without calling `gone`
 // when none is open, so captures with no banner on screen pay nothing (#3763).
 int closeRecentBanners(std::function<void()> gone = {}, int maxAgeMs = recentBannerWindowMs);
 static constexpr int recentBannerWindowMs = 8000;
 static constexpr int recentCloseConfirmMs = 400;
 // Live notification IDs sent by this tray and not yet reported closed.
 QList<uint> openNotificationIds() const;
 // Name reported by org.freedesktop.Notifications.GetServerInformation, empty until answered.
 QString notificationServer() const;
 // Closes the notifications that carry a button with this key, one still on its way to the server included.
 void closeNotificationsWith(const QString& actionKey);
 // expire_timeout for a notification on this server (GetServerInformation name):
 // 10 s, or 0 (until used or dismissed) for buttons the server would otherwise lose.
 static int notificationTimeoutMs(const QString& server, bool actions);
signals:
 void menuAboutToShow();
 // The host is showing the root menu (AboutToShow, AboutToShowGroup or an
 // "opened" event), and the host says it closed it (a "closed" event; not every
 // host sends one). #2081: a capture chosen from the menu waits for it to go.
 // `opened` is true for the host's "opened" event: a host that sends it reports events.
 void menuShown(bool opened);
 void menuClosed();
 // `token`: the notification server's xdg-activation token for the click, when it sent one.
 void notificationActivated(const QUrl& link, const QString& token);
 void notificationAction(const QString& key, const QString& value, const QString& token);
 // activationToken: the host's xdg-activation token for this click, or empty (#657).
 void actionActivated(const QString& action, const QString& activationToken);
 void availabilityChanged(bool available);
 void availabilityResolved();
private:
 friend class NativeTrayPrivate;
 std::unique_ptr<NativeTrayPrivate> d_;
};
}
