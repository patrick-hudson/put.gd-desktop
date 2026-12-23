#include "platform/kde/KdeShortcuts.h"
#include "fixtures/Waits.h"
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVirtualObject>
#include <QJsonArray>
#include <QTest>
using namespace putgd;
// Plasma's hotkey service: it refuses a key that another action holds.
class HotkeyService : public QDBusVirtualObject {
public:
    QHash<QString, QList<int>> held;
    QString introspect(const QString&) const override { return {}; }
    bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
        if (message.member() == "Introspect") return connection.send(message.createReply("<node><interface name=\"org.kde.KGlobalAccel\"><method name=\"setShortcutKeys\"/></interface></node>"));
        const auto args = message.arguments();
        const auto action = args.value(0).toStringList().value(1);
        QList<KdeKeySequence> keys;
        if (message.member() == "setShortcutKeys") {
            keys = qdbus_cast<QList<KdeKeySequence>>(args.value(1));
            held.remove(action);
            for (auto& key : keys)
                if (held.values().contains(key.keys)) key.keys = {0, 0, 0, 0};
                else held[action] = key.keys;
        } else if (message.member() == "shortcutKeys") {
            if (held.contains(action)) keys = {{held[action]}};
        } else return connection.send(message.createReply());
        return connection.send(message.createReply(QVariant::fromValue(keys)));
    }
};
class KdeShortcutTradeTest : public QObject {
    Q_OBJECT
private slots:
    // #3160: actions that trade hotkeys in one settings change all have one afterwards, and again when they trade back.
    void everyActionKeepsAHotkey() {
        HotkeyService service;
        auto daemon = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "hotkey-service");
        QVERIFY(daemon.registerVirtualObject("/kglobalaccel", &service));
        QVERIFY(daemon.registerService("org.kde.kglobalaccel"));
        auto* context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        const xkb_rule_names names{"evdev", "pc105", "us", "", ""};
        auto* keymap = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
        xkb_context_unref(context);
        QVERIFY(keymap);
        KdeShortcuts shortcuts;
        shortcuts.setKeyboardMap(keymap);
        xkb_keymap_unref(keymap);
        const QStringList actions{"region", "window", "desktop", "record"};
        for (const int shift : {0, 1, 0}) {
            QHash<QString, QString> wanted;
            for (int i = 0; i < actions.size(); ++i) wanted[actions[i]] = QString("Ctrl+Alt+%1").arg(QChar(ushort('A' + (i + shift) % int(actions.size()))));
            bool answered = false;
            Error error;
            shortcuts.bind(wanted, [&](Error result) { error = result; answered = true; });
            PUTGD_TRY_VERIFY(answered);
            QVERIFY2(!error, qPrintable(error.message));
            for (const auto& action : actions) {
                const auto status = shortcuts.status()[action].toObject();
                QCOMPARE(status["state"].toString(), QString("bound"));
                QCOMPARE(status["actual"].toArray(), QJsonArray{wanted[action]});
            }
        }
    }
};
QTEST_GUILESS_MAIN(KdeShortcutTradeTest)
#include "test_kde_shortcut_trade.moc"
