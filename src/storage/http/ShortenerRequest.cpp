#include "ShortenerRequest.h"
#include "HttpCommon.h"
#include "RequestBody.h"
#include "core/BuildInfo.h"
#include "core/Shorteners.h"
#include "core/Operation.h"
#include "putgd/strings/resident.h"
#include <QEventLoop>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTimer>

namespace putgd::shorteners {
namespace {
namespace msg = strings::resident::shorteners;
Result refused() { return {{}, {"shortener_refused", msg::refused(), {}}}; }
Result uncertain(bool test) {
    return test ? Result{{}, {"shortener_unreachable", msg::unreachable(), {}}}
                : Result{{}, {"shortener_unknown", msg::unknown(), {}}, true};
}
Result limited() { return {{}, {"shortener_limit", msg::limit(), {}}}; }
constexpr int maxReply = 128 * 1024;
}
Result runRequest(const QJsonObject& def, const QString& token, const QString& target,
               const std::atomic_bool& cancelled) {
    if (!valid(def)) return refused();
    const auto id = def["service"].toString();
    const auto& api = *service(id);
    const bool test = target.isEmpty();
    if (api.auth != Auth::None && token.isEmpty())
        return {{}, {"shortener_locked", msg::locked(), {}}};
    if (cancelled.load()) return refused();
    const QUrl original(target, QUrl::StrictMode);
    if (!test && (!original.isValid() || original.host().isEmpty() || original.hasFragment() ||
                  original.authority().contains('@') || (original.scheme() != "http" && original.scheme() != "https")))
        return refused();

    auto base = def["baseUrl"].toString();
    if (!base.endsWith('/')) base += '/';
    QByteArray body;
    QJsonObject data;
    QString path, field;
    if (id == "isgd" || id == "vgd") {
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
        field = "shortUrl";
    } else if (id == "kutt") {
        path = test ? "api/v2/links?limit=1" : "api/v2/links";
        data["target"] = target;
        field = "link";
    } else if (id == "bitly") {
        path = test ? "v4/user" : "v4/shorten";
        data["long_url"] = target;
        if (def.contains("group")) data["group_guid"] = def["group"];
        field = "link";
    } else if (id == "tinyurl") {
        path = test ? "urls/available?limit=1" : "create";
        data["url"] = target;
        field = "tiny_url";
    } else if (id == "shortio") {
        path = test ? "api/domains" : "links";
        data["originalURL"] = target;
        field = "secureShortURL";
    } else return refused();
    if (def.contains("domain")) data["domain"] = def["domain"];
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
    auto* reply = manager.sendCustomRequest(req, body.isEmpty() ? "GET" : "POST", &once);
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
    return {link, {}};
}
}
