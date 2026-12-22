#include "KeyringState.h"
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVariant>
namespace putgd {
bool defaultKeyringLocked() {
    auto bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) return false;
    auto get = QDBusMessage::createMethodCall("org.freedesktop.secrets", "/org/freedesktop/secrets/aliases/default", "org.freedesktop.DBus.Properties", "Get");
    get.setArguments({QStringLiteral("org.freedesktop.Secret.Collection"), QStringLiteral("Locked")});
    get.setAutoStartService(false);
    const auto reply = bus.call(get, QDBus::Block, 2000);
    return reply.type() == QDBusMessage::ReplyMessage && !reply.arguments().isEmpty() && reply.arguments().first().value<QDBusVariant>().variant().toBool();
}
}
