#include "KeyringState.h"
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVariant>
namespace putgd {
namespace {
QVariant ask(const QString& service, const QString& path, const QString& interface, const QString& method, const QVariantList& arguments = {}) {
    auto message = QDBusMessage::createMethodCall(service, path, interface, method);
    message.setArguments(arguments);
    message.setAutoStartService(false);
    const auto reply = QDBusConnection::sessionBus().call(message, QDBus::Block, 2000);
    return reply.type() == QDBusMessage::ReplyMessage ? reply.arguments().value(0) : QVariant();
}
// KWallet 6.13 (Debian 13) calls its wallet locked on the Secret Service although it is open.
// QtKeychain reads through KWallet on Plasma 6, so KWallet's own answer counts there.
bool walletOpen() {
    if (qgetenv("XDG_CURRENT_DESKTOP") != "KDE") return false;
    const auto wallet = [](const QString& method, const QVariantList& arguments = {}) {
        return ask("org.kde.kwalletd6", "/modules/kwalletd6", "org.kde.KWallet", method, arguments);
    };
    const auto name = wallet("networkWallet").toString();
    return !name.isEmpty() && wallet("isOpen", {name}).toBool();
}
}
bool defaultKeyringLocked() {
    if (!QDBusConnection::sessionBus().isConnected()) return false;
    const auto locked = ask("org.freedesktop.secrets", "/org/freedesktop/secrets/aliases/default", "org.freedesktop.DBus.Properties", "Get",
                            {QStringLiteral("org.freedesktop.Secret.Collection"), QStringLiteral("Locked")});
    return locked.value<QDBusVariant>().variant().toBool() && !walletOpen();
}
}
