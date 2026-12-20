#include "ShortenerClient.h"
#include "secrets/CredentialStore.h"
#include "storage/worker/ProviderExchange.h"
#include "putgd/strings/resident.h"
#include <QCoreApplication>
#include <QDir>
#include <QSemaphore>

namespace putgd::shorteners {
namespace msg = strings::resident::shorteners;
QString key(const QJsonObject& def, const CredentialStore& store) {
    auto value = store.cached("shortener:" + def["id"].toString(), reference(def));
    return value ? value->values.value("token") : QString{};
}
Result request(const QJsonObject& def, const QString& token, const QString& target,
               const std::shared_ptr<std::atomic_bool>& cancelled) {
    const bool test = target.isEmpty();
    const auto* api = service(def["service"].toString());
    if (!api || !valid(def) || (cancelled && cancelled->load()))
        return {{}, {"shortener_refused", msg::refused(), {}}};
    if (api->auth != Auth::None && token.isEmpty())
        return {{}, {"shortener_locked", msg::locked(), {}}};
    static QSemaphore publicSlots(5);
    QSemaphoreReleaser release;
    if (api->auth == Auth::None) {
        if (!publicSlots.tryAcquire()) return {{}, {"shortener_limit", msg::limit(), {}}};
        release = QSemaphoreReleaser(publicSlots);
    }
    const auto program = QDir(QCoreApplication::applicationDirPath()).filePath("putgd-http-worker");
    const auto message = test ? msg::unreachable() : msg::unknown();
    const worker::ExchangePolicy policy{"shortener", api->name, api->name, "shortener_unknown",
                                        msg::unreachable(), message, message, {}, !test};
    std::atomic_bool stopping{false};
    bool unknown = false;
    Error error;
    const QJsonObject reply = worker::exchange(program, "shorten",
        {{"schemaVersion", 1}, {"method", "shorten"}, {"definition", def}, {"token", token}, {"target", target}},
        8000, policy, stopping, error, &unknown, cancelled, {}, {}, cancelled);
    if (!error && reply["ok"].toBool()) {
        const auto url = reply["result"].toObject()["url"].toString();
        if (test || !url.isEmpty()) return {url, {}};
    }
    if (!error && reply["error"].isObject()) {
        const auto problem = reply["error"].toObject();
        return {{}, {problem["code"].toString(), problem["message"].toString(), {}}, reply["uncertain"].toBool()};
    }
    return {{}, {unknown ? "shortener_unknown" : "shortener_unreachable", unknown ? message : msg::unreachable(), {}}, unknown};
}
}
