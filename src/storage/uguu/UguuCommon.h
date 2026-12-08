#pragma once
#include "core/Error.h"
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QUrl>

namespace putgd::uguu {
// Uguu destination: a self-hosted nokonoko/Uguu server (there is no public Uguu service).
// The server names each upload and answers with its link. It has no deletion request, and
// its owner sets the largest file, how long files stay and which types it refuses in the
// server's own config.json, so put.gd assumes none of them and reports what the server says.
// Qt Core only: the resident and Settings link no network code; every request runs in
// putgd-uguu-worker.
inline const QString providerId = QStringLiteral("uguu");
inline QString serviceName() { return QStringLiteral("Uguu"); }

QJsonObject defaults();
const QStringList& settingKeys();
// A server address as typed or pasted: trimmed, https:// added when no scheme is given, and
// without a trailing "/", "/upload", "/upload.php" or the site's page names. Empty when it is
// not an address. "files.example.com/upload" becomes https://files.example.com.
QString serverAddress(const QString& typed);
// Pure: reads nothing and contacts nothing. `server` may be empty until the user enters it;
// readiness() refuses an upload then. Plain http:// needs allowInsecureHttp, except to a
// literal loopback host (a test fixture), as WebDAV and the custom uploader allow it.
Error validateSettings(const QJsonObject& settings);
// Whether Allow plain HTTP applies to an address as typed: http:// to another computer.
bool plainHttpAddress(const QString& typed);
// Where uploads are sent: <server>/upload.php, the script Uguu's own upload page posts to. The
// documented /upload is a rewrite some installs (such as Uguu's Docker image) don't have.
QUrl uploadUrl(const QJsonObject& settings);
// The text a message names the server by: its host (and port, when one is given).
QString serverLabel(const QJsonObject& settings);

// The link a successful upload's JSON reply carries, checked strictly. The reply must be
// {"success":true,"files":[{"url":…}]} with exactly one file; a reported size must match
// `bytes`. The link is https (plain http only where the server address itself may use it),
// with no user, query or fragment, on the server's host or one of its subdomains (Uguu's
// FILE_DOMAIN, such as files.example.com for example.com), never on this machine unless the
// server is, and its path ends in one stored file name. Empty when anything else; `why` then says what was wrong, in words that
// hold no reply text.
QString acceptedLink(const QJsonObject& settings, const QByteArray& reply, qint64 bytes, QString* why = nullptr);
// What an error reply said: Uguu's JSON "description", or short plain text. HTML pages and
// anything else give an empty string. One line, printable, at most `limit` characters.
QString replyDescription(const QByteArray& reply, int limit = 160);
// Whether the reply is Uguu's own JSON refusal ({"success":false,…}): the server decided
// not to store the file, so the upload did not happen.
bool isUguuRefusal(const QByteArray& reply);
// Whether the reply is Uguu's answer to a request without a file: {"success":false,
// "errorcode":400,"description":"No input file(s)"}, what Test connection looks for.
bool isNoFileRefusal(const QByteArray& reply);
}
