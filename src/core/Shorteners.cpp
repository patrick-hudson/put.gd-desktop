#include "Shorteners.h"
#include "putgd/strings/core.h"
#include <QCryptographicHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QUrl>
#include <algorithm>

namespace putgd::shorteners {
const QList<Service>& services() {
    namespace labels = strings::core::shorteners;
    static const QList<Service> all{
        {"isgd", labels::isgd(), "https://is.gd", Auth::None},
        {"vgd", labels::vgd(), "https://v.gd", Auth::None},
        {"bitly", labels::bitly(), "https://api-ssl.bitly.com", Auth::Bearer, false, true},
        {"tinyurl", labels::tinyurl(), "https://api.tinyurl.com", Auth::Bearer, false, true},
        {"shortio", labels::shortio(), "https://api.short.io", Auth::ApiKey, false, true},
        {"shlink", labels::shlink(), {}, Auth::ApiKey, true},
        {"yourls", labels::yourls(), {}, Auth::Signature, true},
        {"kutt", labels::kutt(), "https://kutt.to", Auth::ApiKey, true}
    };
    return all;
}
const Service* service(const QString& id) {
    for (const auto& s : services()) if (s.id == id) return &s;
    return nullptr;
}
// Kutt lost its old domain. Never send a key there, even from a saved
// definition, a draft or another service using a custom base address.
bool retiredHost(const QJsonObject& def) {
    static const QRegularExpression retired(QStringLiteral(R"((?:^|\.)kutt\.it\.*\z)"),
                                            QRegularExpression::CaseInsensitiveOption);
    return retired.match(QUrl(def["baseUrl"].toString(), QUrl::StrictMode).host()).hasMatch();
}
bool validKey(const QString& key) {
    return !key.isEmpty() && key.size() <= 1024 && std::all_of(key.cbegin(), key.cend(),
        [](QChar c) { return c.unicode() >= 33 && c.unicode() <= 126; });
}
bool valid(const QJsonObject& def) {
    const auto* s = service(def["service"].toString());
    static const QRegularExpression id(QStringLiteral(R"(\A[A-Za-z0-9][A-Za-z0-9._-]{0,63}\z)"));
    if (!s || retiredHost(def) || !id.match(def["id"].toString()).hasMatch() || def["label"].toString().size() > 128) return false;
    const auto base = def["baseUrl"].toString();
    const QUrl url(base, QUrl::StrictMode);
    if ((!s->customBase && base != s->base) || base.size() > 2048 || !url.isValid() ||
        url.host().isEmpty() || url.authority().contains('@') || url.hasQuery() || url.hasFragment() ||
        (url.scheme() != "https" && !(url.scheme() == "http" &&
           QStringList{"localhost", "127.0.0.1", "::1"}.contains(url.host())))) return false;
    QStringList keys{"id", "label", "service", "baseUrl"};
    if (def.contains("domain") || s->id == "shortio") {
        const auto domain = def["domain"].toString();
        static const QRegularExpression host(QStringLiteral(R"(\A(?:[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?\.)+[a-zA-Z]{2,63}\z)"));
        if (!s->domain || domain.size() > 253 || !host.match(domain).hasMatch()) return false;
        keys.append("domain");
    }
    if (def.contains("group")) {
        static const QRegularExpression group(QStringLiteral(R"(\A[A-Za-z0-9_-]{1,128}\z)"));
        if (s->id != "bitly" || !group.match(def["group"].toString()).hasMatch()) return false;
        keys.append("group");
    }
    for (const auto& key : keys) if (!def[key].isString()) return false;
    return def.size() == keys.size() && !def["label"].toString().trimmed().isEmpty();
}
bool eligible(const QJsonObject& profile) {
    const auto provider = profile["provider"].toString();
    const auto settings = profile["settings"].toObject();
    // Proton share URLs carry access material in their fragment.
    if (provider == "proton-drive") return false;
    if (provider == "sftp") return !settings["publicUrlBase"].toString().isEmpty();
    if (provider == "webdav") return !settings["linkBase"].toString().isEmpty();
    return !provider.isEmpty() && settings["linkMode"].toString("public") == "public";
}
QJsonObject find(const QJsonObject& document, const QString& id) {
    if (!id.isEmpty()) for (const auto& value : document["shorteners"].toArray())
        if (value.toObject()["id"] == id) return value.toObject();
    return {};
}
QString targetId(const QString& url) {
    return QString::fromLatin1(QCryptographicHash::hash(url.toUtf8(), QCryptographicHash::Sha256).toHex());
}
QJsonObject reference(const QJsonObject& def) {
    const auto binding = def["id"].toString() + "/" + def["service"].toString() + "/" + def["baseUrl"].toString();
    return {{"mode", "keychain"}, {"reference", "putgd/shorteners/" + targetId(binding)}};
}
QString preferred(const QJsonObject& result, const QString& original) {
    if (original.isEmpty() || result["status"] != "shortened" || result["target"] != targetId(original)) return original;
    return result["url"].toString(original);
}
}
