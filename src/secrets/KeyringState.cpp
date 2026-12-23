#include "KeyringState.h"
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVariant>
#include <optional>
namespace putgd {
namespace {
QVariant ask(const QString& service, const QString& path, const QString& interface, const QString& method, const QVariantList& arguments = {}) {
    auto message = QDBusMessage::createMethodCall(service, path, interface, method);
    message.setArguments(arguments);
    message.setAutoStartService(false);
    const auto reply = QDBusConnection::sessionBus().call(message, QDBus::Block, 2000);
    return reply.type() == QDBusMessage::ReplyMessage ? reply.arguments().value(0) : QVariant();
}
QString ownerOf(const QString& service) {
    return ask("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetNameOwner", {service}).toString();
}
bool lockedOn(const QString& service) {
    return ask(service, "/org/freedesktop/secrets/aliases/default", "org.freedesktop.DBus.Properties", "Get",
               {QStringLiteral("org.freedesktop.Secret.Collection"), QStringLiteral("Locked")}).value<QDBusVariant>().variant().toBool();
}
// What KWallet itself says about its wallet. Nothing when it is switched off: it still runs, but QtKeychain doesn't use it.
std::optional<bool> openIn(const QString& owner, const QString& daemon) {
    const auto wallet = [&](const QString& method, const QVariantList& arguments = {}) {
        return ask(owner, "/modules/" + daemon, "org.kde.KWallet", method, arguments);
    };
    const auto name = wallet("networkWallet").toString();
    if (name.isEmpty()) return std::nullopt;
    return wallet("isOpen", {name}).toBool();
}
// Debian 13's KWallet (6.13) serves the Secret Service itself and calls its wallet locked there even
// while it is open; KWallet's own answer is right. A newer KWallet leaves the Secret Service to another
// process, ksecretd: there "locked" is right, and KWallet may call a locked wallet open.
bool walletOpen() {
    const auto owner = ownerOf("org.kde.kwalletd6");
    return !owner.isEmpty() && owner == ownerOf("org.freedesktop.secrets") && openIn(owner, "kwalletd6").value_or(false);
}
}
bool defaultKeyringLocked() {
    if (!QDBusConnection::sessionBus().isConnected()) return false;
    return lockedOn("org.freedesktop.secrets") && !walletOpen();
}
bool loginKeyringLocked() {
    if (qgetenv("XDG_CURRENT_DESKTOP") == "KDE" && QDBusConnection::sessionBus().isConnected()) {
        // QtKeychain uses KWallet on KDE. ksecretd answers for it under this name even when another keyring,
        // such as GNOME's, has the common one. An older KWallet has no ksecretd, and answers itself.
        const QString own = "org.kde.secretservicecompat";
        if (!ownerOf(own).isEmpty()) return lockedOn(own);
        const QString daemon = qgetenv("KDE_SESSION_VERSION") == "5" ? "kwalletd5" : "kwalletd6";
        if (const auto owner = ownerOf("org.kde." + daemon); !owner.isEmpty())
            if (const auto open = openIn(owner, daemon)) return !*open;
    }
    return defaultKeyringLocked();
}
}
