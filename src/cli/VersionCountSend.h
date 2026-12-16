#pragma once
#include "core/Error.h"
#include <QByteArray>
#include <QNetworkRequest>
namespace putgd {
// putgd-cli --send-version-count BODY: one POST of BODY, the anonymous version
// count the resident built (version_count::due), to app.put.gd. No retry and a
// 10 s limit; prints one JSON line. The resident runs it as a short-lived child,
// like the update check, so it never loads Qt Network or TLS itself.
bool isVersionCountMode(int argc,char** argv);
int runVersionCountMode(int argc,char** argv);
// The request, every header set explicitly. Exposed for the request contract test.
QNetworkRequest versionCountRequest(const QUrl&,const QByteArray& body);
// Checks BODY and sends it; needs a running QCoreApplication.
Error sendVersionCount(const QByteArray& body);
}
