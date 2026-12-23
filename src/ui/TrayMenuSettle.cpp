#include "TrayMenuSettle.h"
#include <QPointer>
#include <QStringList>
#include <QTimer>
#include <utility>
#ifdef Q_OS_LINUX
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusVariant>
#endif

namespace putgd::traysettle {
bool readsScreen(const QString& command) {
 // "edit" is Capture region & edit; the Edit image submenu's clipboard and file rows read no screen.
 return QStringList{"region", "region-encrypted", "repeat", "window", "monitor", "desktop", "scroll", "edit", "scrolledit", "record", "text", "copyimage"}.contains(command);
}
}

namespace putgd {
using namespace traysettle;
TrayMenuSettle::TrayMenuSettle(QObject* parent) : QObject(parent) { refreshFade(); }
void TrayMenuSettle::refreshFade() {
 if (fixedFade_) return;
 const auto known = inputs_;
 inputs_ = closingfade::readInputs();
 inputs_.gnomeAnimations = known.gnomeAnimations;
 fade_ = fade(inputs_);
 const auto names = inputs_.desktop.toLower().split(':', Qt::SkipEmptyParts);
#ifdef Q_OS_LINUX
 if (names.contains("gnome") || names.contains("ubuntu")) {
  // The desktop portal serves GNOME's interface settings; the reply lands long before a row is chosen.
  auto call = QDBusMessage::createMethodCall("org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop", "org.freedesktop.portal.Settings", "Read");
  call << QStringLiteral("org.gnome.desktop.interface") << QStringLiteral("enable-animations");
  auto* watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(call, 2000), this);
  connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher* w) {
   w->deleteLater(); const QDBusPendingReply<QVariant> reply = *w; if (reply.isError()) return;
   QVariant value = reply.value();
   // Read wraps the value in a second variant.
   while (value.userType() == qMetaTypeId<QDBusVariant>()) value = value.value<QDBusVariant>().variant();
   if (value.typeId() != QMetaType::Bool) return;
   inputs_.gnomeAnimations = value.toBool(); if (!fixedFade_) fade_ = fade(inputs_);
  });
 }
#endif
}
void TrayMenuSettle::menuShown(bool reportsEvents) { open_ = true; eventShowing_ = eventShowing_ || reportsEvents; refreshFade(); }
void TrayMenuSettle::menuClosed() {
 open_ = false; eventShowing_ = false; ++closes_; sinceClose_.start();
 // A fade timed from the click (no close reported yet, e.g. a host's first menu)
 // runs again from this close, so a late close still gets the whole fade.
 for (auto& fading : fading_)
  if (!fading.fromClose) {
   fading.fromClose = true;
   if (fading.timer->remainingTime() < fade_.ms) { fading.timer->start(fade_.ms); last_["rebasedOnClose"] = true; last_["waitMs"] = fading.clock.elapsed() + fade_.ms; }
  }
 for (auto& waiting : std::exchange(awaitingClose_, {})) startFade(std::move(waiting));
}
void TrayMenuSettle::afterMenu(const QString& command, std::function<void()> run) {
 Waiting waiting{++waits_, command, std::move(run), {}, false}; waiting.clock.start();
 // Only a host that has reported a close before, or an "opened" event for this menu, is
 // waited for: Cinnamon sends neither, Budgie sends "opened" and never "closed" (its
 // unmeasured 250 ms fade already covers the bounded wait).
 if (open_ && (closes_ > 0 || eventShowing_)) {
  waiting.awaitedClose = true;
  const auto id = waiting.id;
  awaitingClose_.append(std::move(waiting));
  QTimer::singleShot(closeWaitMs, this, [this, id] {
   for (int i = 0; i < awaitingClose_.size(); ++i)
    if (awaitingClose_[i].id == id) { startFade(awaitingClose_.takeAt(i)); return; }
  });
  return;
 }
 startFade(std::move(waiting));
}
void TrayMenuSettle::startFade(Waiting waiting) {
 // The fade starts when the host closed the menu; without a close report, at the click.
 const qint64 waited = waiting.clock.elapsed();
 const qint64 since = !open_ && sinceClose_.isValid() ? sinceClose_.elapsed() : waited;
 const int rest = remainingMs(fade_, since);
 last_ = {{"command", waiting.command}, {"awaitedClose", waiting.awaitedClose}, {"closeWaitMs", waiting.awaitedClose ? waited : 0},
          {"fadeMs", fade_.ms}, {"fadeSource", fade_.source}, {"waitMs", waited + rest}};
 // Precise: a coarse timer may fire 5 % early, and slow KWin animations run past 2 s.
 auto* timer = new QTimer(this); timer->setSingleShot(true); timer->setTimerType(Qt::PreciseTimer);
 fading_.append({timer, waiting.clock, !open_ && sinceClose_.isValid()});
 connect(timer, &QTimer::timeout, this, [this, timer, run = std::move(waiting.run)] {
  fading_.removeIf([timer](const Fading& f) { return f.timer == timer; }); timer->deleteLater(); run();
 });
 timer->start(rest);
}
QJsonObject TrayMenuSettle::state() const { return last_; }
}
