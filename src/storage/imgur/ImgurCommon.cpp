#include "ImgurCommon.h"
#include <QDir>
#include <QFile>
#include <QHash>
#include <QFileInfo>
#include <QRegularExpression>
#include <QUrl>
#include "putgd/strings/storage.h"

namespace putgd::imgur {
const QStringList& acceptedTypes() {
    static const QStringList types{QStringLiteral("png"), QStringLiteral("apng"), QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("gif")};
    return types;
}
QJsonObject defaults() {
    return {{"account", "anonymous"}, {"browser", "auto"}, {"browserPath", ""}, {"uploadUrl", uploadUrl}, {"requestTimeoutMs", 180000}};
}
const QStringList& settingKeys() {
    static const QStringList keys{QStringLiteral("account"), QStringLiteral("browser"), QStringLiteral("browserPath"), QStringLiteral("uploadUrl"), QStringLiteral("requestTimeoutMs")};
    return keys;
}
bool isLoopbackUrl(const QString& urlText) {
    const QUrl url(urlText, QUrl::StrictMode);
    if (!url.isValid() || url.scheme() != QLatin1String("http") || !url.userInfo().isEmpty()) return false;
    // A literal loopback address only (Qt Core: no name lookup, no QHostAddress).
    const auto host = url.host();
    return host == QLatin1String("::1") || (host.startsWith(QLatin1String("127.")) && host.count('.') == 3);
}
Error validateSettings(const QJsonObject& s) {
    const auto bad = [](const QString& message, const QString& field) { return Error{"config_invalid", message, {{"field", field}}}; };
    for (auto it = s.begin(); it != s.end(); ++it)
        if (!settingKeys().contains(it.key())) return bad(putgd::strings::storage::imgur_common::imgur_settings_have_an_unsupported(), it.key());
    if (!QStringList{"anonymous", "signedIn"}.contains(s.value("account").toString())) return bad(putgd::strings::storage::imgur_common::choose_anonymous_in_the_imgur(), "account");
    if (!QStringList{"auto", "chromium", "firefox"}.contains(s.value("browser").toString())) return bad(putgd::strings::storage::imgur_common::choose_a_browser_imgur_uploads(), "browser");
    const auto path = s.value("browserPath");
    if (!path.isUndefined() && (!path.isString() || (!path.toString().isEmpty() && (!QDir::isAbsolutePath(path.toString()) || path.toString().size() > 4096 || path.toString().contains('\n')))))
        return bad(putgd::strings::storage::imgur_common::the_browser_path_must_be(), "browserPath");
    const auto upload = s.value("uploadUrl").toString(uploadUrl);
    if (upload != uploadUrl && !isLoopbackUrl(upload)) return bad(putgd::strings::storage::imgur_common::imgur_uploads_go_to_https(), "uploadUrl");
    const auto timeout = s.value("requestTimeoutMs");
    if (!timeout.isUndefined() && (!timeout.isDouble() || timeout.toDouble() < 30000 || timeout.toDouble() > 900000 || timeout.toDouble() != double(timeout.toInt())))
        return bad(putgd::strings::storage::imgur_common::the_imgur_request_timeout_is(), "requestTimeoutMs");
    return {};
}
QString kindName(Kind kind) { return kind == Kind::Chromium ? QStringLiteral("chromium") : kind == Kind::Firefox ? QStringLiteral("firefox") : QString(); }
const QList<Candidate>& browserNames() {
    static const QList<Candidate> names{
        {"chromium", Kind::Chromium}, {"chromium-browser", Kind::Chromium}, {"google-chrome-stable", Kind::Chromium}, {"google-chrome", Kind::Chromium},
        {"brave-browser", Kind::Chromium}, {"microsoft-edge-stable", Kind::Chromium}, {"microsoft-edge", Kind::Chromium}, {"vivaldi-stable", Kind::Chromium},
        {"vivaldi", Kind::Chromium}, {"firefox", Kind::Firefox}, {"firefox-esr", Kind::Firefox}};
    return names;
}
QString snapName(const QString& executable) {
    const QFileInfo info(executable);
    const auto dir = info.absolutePath();
    if (dir == QLatin1String("/snap/bin")) return info.fileName();
    const auto resolved = info.canonicalFilePath();
    // /snap/bin/<name> is a link to /usr/bin/snap, which runs the snap the link is named after.
    if (resolved == QLatin1String("/usr/bin/snap") && info.isSymLink()) return info.fileName();
    static const QRegularExpression snapPath(QStringLiteral("^/snap/([a-z0-9-]+)/"));
    const auto match = snapPath.match(resolved);
    return match.hasMatch() ? match.captured(1) : QString();
}
QString snapBehindWrapper(const QString& executable, const QString& snapRoot) {
    // Ubuntu's /usr/bin/firefox and /usr/bin/chromium-browser are small shell scripts that run the Snap (and
    // change the desktop's default-browser settings on the way). The Snap itself is what put.gd starts. Only such
    // a wrapper counts: an executable script named for a browser whose Snap it execs, the Snap installed.
    const QFileInfo info(executable);
    if (!info.isFile() || info.isSymLink() || !info.isExecutable() || info.size() > 65536) return {};
    static const QHash<QString, QString> snaps{{QStringLiteral("firefox"), QStringLiteral("firefox")}, {QStringLiteral("chromium-browser"), QStringLiteral("chromium")}, {QStringLiteral("chromium"), QStringLiteral("chromium")}};
    const auto snap = snaps.value(info.fileName());
    if (snap.isEmpty()) return {};
    QFile file(executable);
    if (!file.open(QIODevice::ReadOnly)) return {};
    const auto head = QString::fromUtf8(file.read(65536));
    if (!head.startsWith(QLatin1String("#!"))) return {};
    const auto target = snapRoot + "/" + snap;
    // The script's last command, unindented (so not inside an if or a fallback), execs the Snap.
    QString last;
    for (const auto& line : head.split(QLatin1Char('\n')))
        if (const auto t = line.trimmed(); !t.isEmpty() && !t.startsWith(QLatin1Char('#'))) last = line;
    const QRegularExpression launch(QStringLiteral("^exec\\s+\"?%1\"?(\\s|$)").arg(QRegularExpression::escape(target)));
    if (!launch.match(last).hasMatch()) return {};
    return QFileInfo(target).isExecutable() ? target : QString();
}
Kind kindOf(const QString& executable) {
    QStringList names{QFileInfo(executable).fileName()};
    if (const auto resolved = QFileInfo(executable).canonicalFilePath(); !resolved.isEmpty()) names.append(QFileInfo(resolved).fileName());
    if (const auto snap = snapName(executable); !snap.isEmpty()) names.prepend(snap);
    for (const auto& name : names) {
        const auto lower = name.toLower();
        if (lower.startsWith(QLatin1String("firefox"))) return Kind::Firefox;
        for (const auto* chromium : {"chrom", "google-chrome", "brave", "microsoft-edge", "msedge", "vivaldi"})
            if (lower.startsWith(QLatin1String(chromium))) return Kind::Chromium;
    }
    return Kind::None;
}
bool allowedHost(const QString& host, bool visible) {
    const auto h = host.toLower();
    if (h == QLatin1String("imgur.com") || h.endsWith(QLatin1String(".imgur.com"))) return true;
    // reCAPTCHA, for a person solving a challenge in the visible window.
    if (visible && (h == QLatin1String("www.google.com") || h == QLatin1String("www.gstatic.com") || h == QLatin1String("www.recaptcha.net"))) return true;
    return false;
}
QString acceptedLink(const QString& link, const QJsonObject& settings) {
    static const QRegularExpression path(QStringLiteral("^/([A-Za-z0-9]{5,12})\\.(png|apng|jpe?g|gif)$"));
    const QUrl url(link, QUrl::StrictMode);
    if (!url.isValid() || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment() || link.size() > 256) return {};
    const auto fixture = settings.value("uploadUrl").toString(uploadUrl);
    const bool loopback = fixture != uploadUrl && isLoopbackUrl(fixture);
    const bool ok = (url.scheme() == QLatin1String("https") && url.host() == QLatin1String("i.imgur.com") && url.port(-1) == -1)
        || (loopback && url.scheme() == QLatin1String("http") && url.host() == QUrl(fixture).host());
    if (!ok || !path.match(url.path()).hasMatch()) return {};
    return url.toString(QUrl::FullyEncoded);
}
QString imageId(const QString& link) {
    const auto name = QUrl(link).path().section('/', -1);
    return name.section('.', 0, 0);
}
QString quotable(const QString& text, int limit) {
    QString out;
    for (const auto c : text) {
        if (out.size() >= limit) break;
        if (c == '\n' || c == '\r' || c == '\t') { out += ' '; continue; }
        if (!c.isPrint()) continue;
        out += c;
    }
    return out.trimmed();
}
}
