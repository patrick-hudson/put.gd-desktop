#include "ShortenerRequest.h"
#include "HttpCommon.h"
#include "RequestBody.h"
#include "core/BuildInfo.h"
#include "core/Shorteners.h"
#include "core/Operation.h"
#include "putgd/strings/resident.h"
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonArray>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTimer>
#include <QRegularExpression>
#include <QUuid>

namespace putgd::shorteners {
namespace {
namespace msg = strings::resident::shorteners;
Result refused() { return {{}, {"shortener_refused", msg::refused(), {}}}; }
Result uncertain(bool test) {
    return test ? Result{{}, {"shortener_unreachable", msg::unreachable(), {}}}
                : Result{{}, {"shortener_unknown", msg::unknown(), {}}, true};
}
Result limited() { return {{}, {"shortener_limit", msg::limit(), {}}}; }
// Only the returned identifier crosses the worker boundary. Build the
// DELETE path locally so a response can never choose a host or endpoint.
QString deletionPath(const QString& service, const QString& identity) {
    static const QRegularExpression key(QStringLiteral(R"(\A[A-Za-z0-9_-]{1,256}\z)"));
    static const QRegularExpression pair(QStringLiteral(R"(\A([A-Za-z0-9.-]{1,253})/([A-Za-z0-9_-]{1,256})\z)"));
    if (key.match(identity).hasMatch()) {
        // Short.io documents lnk_ IDs and also returns link_ IDs on live accounts.
        if (service == "shortio" && (identity.startsWith("lnk_") || identity.startsWith("link_")))
            return "links/" + identity;
        if (service == "kutt" && !QUuid(identity).isNull()) return "api/v2/links/" + identity;
        if (service == "shlink") return "rest/v3/short-urls/" + identity;
    }
    const auto parts = pair.match(identity);
    if (!parts.hasMatch() || parts.captured(1).startsWith('.') || parts.captured(1).contains("..")) return {};
    if (service == "shlink") return "rest/v3/short-urls/" + parts.captured(2) + "?domain=" + parts.captured(1);
    if (service == "tinyurl") return "alias/" + identity;
    if (service == "bitly") return "v4/bitlinks/" + identity;
    return {};
}
// The domain is case-insensitive, but the alias is case-sensitive.
QString linkIdentity(const QString& id) {
    const auto slash = id.indexOf('/');
    return slash > 0 ? id.left(slash).toLower() + id.mid(slash) : QString{};
}
constexpr int maxReply = 128 * 1024;
}
Result runRequest(const QJsonObject& def, const QString& token, const QString& target,
               const std::atomic_bool& cancelled, bool clipboard, const QString& deletionId) {
    if (!valid(def)) return refused();
    const auto id = def["service"].toString();
    const auto& api = *service(id);
    const bool removing = !deletionId.isEmpty();
    const bool test = !removing && target.isEmpty();
    if (api.auth != Auth::None && token.isEmpty())
        return {{}, {"shortener_locked", msg::locked(), {}}};
    if (cancelled.load()) return refused();
    const QUrl original(target, QUrl::StrictMode);
    if (!test && !removing && (!original.isValid() || original.host().isEmpty() || (!clipboard && original.hasFragment()) ||
                  original.authority().contains('@') || (original.scheme() != "http" && original.scheme() != "https")))
        return refused();

    auto base = def["baseUrl"].toString();
    if (!base.endsWith('/')) base += '/';
    QByteArray body;
    QJsonObject data;
    QString path, field;
    if (removing) {
        path = deletionPath(id, deletionId);
        if (path.isEmpty() || !target.isEmpty()) return refused();
    } else if (id == "isgd" || id == "vgd") {
        path = test ? QStringLiteral("apishorteningreference.php")
                    : "create.php?format=json&url=" + QString::fromLatin1(QUrl::toPercentEncoding(target));
        field = "shorturl";
    } else if (id == "yourls") {
        path = "yourls-api.php";
        body = "format=json&signature=" + QUrl::toPercentEncoding(token);
        body += test ? QByteArray("&action=version")
                     : "&action=shorturl&title=put.gd&url=" + QUrl::toPercentEncoding(target);
        field = "shorturl";
    } else if (id == "shlink") {
        path = test ? "rest/v3/short-urls?itemsPerPage=1" : "rest/v3/short-urls";
        data["longUrl"] = target;
        if (clipboard) data["findIfExists"] = false;
        field = "shortUrl";
    } else if (id == "kutt") {
        path = test ? "api/v2/links?limit=1" : "api/v2/links";
        data["target"] = target;
        if (clipboard) data["reuse"] = false;
        field = "link";
    } else if (id == "bitly") {
        path = test ? "v4/user" : "v4/shorten";
        data["long_url"] = target;
        if (def.contains("group")) data["group_guid"] = def["group"];
        field = "link";
    } else if (id == "tinyurl") {
        path = test ? "urls/available?limit=1" : "create";
        data["url"] = target;
        if (clipboard) data["alias"] = QUuid::createUuid().toString(QUuid::Id128).left(10);
        field = "tiny_url";
    } else if (id == "shortio") {
        path = test ? "api/domains" : "links";
        data["originalURL"] = target;
        if (clipboard) data["allowDuplicates"] = true;
        field = "secureShortURL";
    } else return refused();
    if (!removing && def.contains("domain")) data["domain"] = def["domain"];
    if (!test && !data.isEmpty()) body = QJsonDocument(data).toJson(QJsonDocument::Compact);

    QNetworkRequest req{QUrl(base + path, QUrl::StrictMode)};
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    req.setRawHeader("Accept", (test && api.auth == Auth::None) ? "text/html" : "application/json");
    if (api.auth == Auth::Bearer) req.setRawHeader("Authorization", "Bearer " + token.toUtf8());
    if (api.auth == Auth::ApiKey) req.setRawHeader(id == "shortio" ? "Authorization" : "X-Api-Key", token.toUtf8());
    if (!body.isEmpty()) req.setRawHeader("Content-Type", id == "yourls" ? "application/x-www-form-urlencoded" : "application/json");
    QNetworkAccessManager manager;
    // Even create.php (GET) changes state. Keep Qt from replaying it after a disconnect.
    http::Body once(body, {}, 0, {});
    if (!once.open(QIODevice::ReadOnly)) return refused();
    req.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    req.setAttribute(QNetworkRequest::DoNotBufferUploadDataAttribute, true);
    req.setHeader(QNetworkRequest::ContentLengthHeader, once.total());
    req.setRawHeader("User-Agent", QByteArray("put.gd/") + buildVersion());
    req.setRawHeader("Accept-Encoding", "identity");
    auto* reply = manager.sendCustomRequest(req, removing ? "DELETE" : body.isEmpty() ? "GET" : "POST", &once);
    reply->setReadBufferSize(maxReply + 1);
    QEventLoop loop;
    QTimer deadline, stop;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, reply, &QNetworkReply::abort);
    QObject::connect(&stop, &QTimer::timeout, reply, [&] { if (cancelled.load()) reply->abort(); });
    QObject::connect(reply, &QNetworkReply::readyRead, reply, [reply] {
        if (reply->bytesAvailable() > maxReply) reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    deadline.start(8000);
    stop.start(100);
    if (!reply->isFinished()) loop.exec();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (removing) {
        // Preserve only protocol values. A server error may quote the target or the key.
        QJsonObject details;
        if (status) details["httpStatus"] = status;
        const auto response = QJsonDocument::fromJson(reply->read(maxReply)).object();
        const int code = response["code"].toInt(-1);
        if (id == "tinyurl" && code >= 0 && code <= 7) details["serviceCode"] = code;
        if (status == 429) return limited();
        if (id == "tinyurl" && (status == 401 || status == 403 ||
                (status == 200 && (code == 1 || code == 3 || code == 4))))
            return {{}, {"shortener_delete_refused", msg::tinyurl_permission(), details}};
        if ((status >= 400 && status < 500 && status != 408) ||
            (id == "tinyurl" && status == 200 && code > 0 && code < 7))
            return {{}, {"shortener_delete_refused", msg::delete_refused(), details}};
        if (reply->error() == QNetworkReply::NoError && (status == 204 || status == 200)) {
            if (status == 204 && (id == "shlink" || id == "kutt" || id == "shortio")) return {};
            // A proxy's HTML sign-in page can also have a 200 status.
            // Kutt v2 returns a fixed protocol message (server/handlers/links.handler.js).
            if (id == "kutt" && response["message"] == "Link has been deleted successfully.") return {};
            if (id == "shortio" && response["success"].toBool() &&
                (!response.contains("idString") || response["idString"] == deletionId)) return {};
            if (id == "tinyurl" && response["code"].toInt(-1) == 0) {
                const auto data = response["data"].toObject();
                if (data["archived"].toBool())
                    return {{}, {"shortener_archived", msg::archived(), details}, true};
                if (data["deleted"].toBool() &&
                    data["domain"].toString().toLower() + "/" + data["alias"].toString() == deletionId) return {};
            }
            if (id == "bitly") {
                for (const auto& item : response["links_deleted"].toArray())
                    if (linkIdentity(item.toObject()["id"].toString(item.toString())) == deletionId) return {};
            }
        }
        return {{}, {"shortener_delete_unknown", msg::delete_unknown(), details}, true};
    }
    if (status == 429 || (api.auth == Auth::None && status == 502)) return limited();
    if (reply->bytesAvailable() > maxReply || !status || status >= 500 || status == 408) return uncertain(test);
    const auto doc = QJsonDocument::fromJson(reply->readAll());
    const auto json = doc.object();
    if (api.auth == Auth::None && json.contains("errorcode"))
        return json["errorcode"].toVariant().toInt() == 3 ? limited() : refused();
    const bool existing = id == "yourls" && json["statusCode"].toVariant().toInt() == 409 && !test;
    if (!existing && (status < 200 || status >= 300)) return refused();
    if (!existing && reply->error() != QNetworkReply::NoError) return uncertain(test);
    if (test && api.auth == Auth::None) return {};
    if (doc.isNull()) return uncertain(test);
    if (id == "yourls" && !existing && json["status"] == "fail") return refused();
    if (test) {
        const bool ok = (id == "yourls" && json.contains("version")) ||
            (id == "shlink" && json["shortUrls"].isObject()) ||
            (id == "kutt" && json["data"].isArray()) ||
            (id == "bitly" && json["login"].isString()) ||
            (id == "tinyurl" && json["data"].isArray()) ||
            (id == "shortio" && doc.isArray());
        return ok ? Result{} : refused();
    }
    const auto out = id == "tinyurl" ? json["data"].toObject() : json;
    const auto link = out[field].toString();
    const QUrl url(link, QUrl::StrictMode);
    if (link.size() > 4096 || !OperationItem::safePageLink(link) || url.authority().contains('@') ||
        url.hasFragment() || (!token.isEmpty() && (QUrl::fromPercentEncoding(link.toUtf8()).contains(token, Qt::CaseInsensitive) || !http::storedValueIn(link, {{"token", token}}).isEmpty())) ||
        (api.auth == Auth::None && url.host() != QUrl(base).host())) return uncertain(test);
    QString identity;
    // Bitly returns 200 for a reused link. TinyURL must echo our fresh
    // alias. The other writers request a new mapping rather than reuse.
    if (clipboard) {
        if (id == "shlink") {
            const auto domain = out["domain"].toString();
            identity = (domain.isEmpty() ? QString{} : domain + "/") + out["shortCode"].toString();
        } else if (id == "kutt") identity = out["id"].toString();
        else if (id == "shortio") identity = out["idString"].toString();
        else if (id == "tinyurl" && out["alias"] == data["alias"] && url.path() == "/" + data["alias"].toString()) identity = url.host() + url.path();
        else if (id == "bitly" && status == 201 && linkIdentity(out["id"].toString()) == url.host() + url.path()) identity = url.host() + url.path();
        if (deletionPath(id, identity).isEmpty() || (!token.isEmpty() && identity.contains(token, Qt::CaseInsensitive))) identity.clear();
    }
    return {link, {}, false, identity};
}
}
