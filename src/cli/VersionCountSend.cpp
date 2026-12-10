#include "VersionCountSend.h"
#include "UpdateCheck.h"
#include "core/BuildInfo.h"
#include "core/CaBundle.h"
#include "core/VersionCount.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QEventLoop>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTimer>
#include <cstdio>
#include <cstring>
#include "putgd/strings/cli.h"
namespace putgd {
namespace {
constexpr int transferTimeoutMs=10000;
int finish(const Error& error,const QJsonObject& result={}) {
 const auto bytes=QJsonDocument(QJsonObject{{"schemaVersion",1},{"ok",!error},{"result",error?QJsonObject{}:result},{"error",error.toJson()}}).toJson(QJsonDocument::Compact)+'\n';
 std::fwrite(bytes.constData(),1,bytes.size(),stdout);std::fflush(stdout);
 return error?1:0;
}
}
bool isVersionCountMode(int argc,char** argv) {return argc==3&&std::strcmp(argv[1],"--send-version-count")==0;}
QNetworkRequest versionCountRequest(const QUrl& url,const QByteArray& body) {
 // Every header is set here, so nothing about this computer goes with the
 // body: Qt would otherwise add Accept-Language from the system's locale.
 QNetworkRequest request(url);
 request.setHeader(QNetworkRequest::UserAgentHeader,"put.gd-version-count/1");
 request.setHeader(QNetworkRequest::ContentTypeHeader,"application/json");
 request.setRawHeader("Accept","*/*");request.setRawHeader("Accept-Language","en");
 // CloudFront signs the request to the function for its origin access
 // control, which needs the body's SHA-256 for a POST. It is derived from the
 // body and says nothing more.
 request.setRawHeader("x-amz-content-sha256",QCryptographicHash::hash(body,QCryptographicHash::Sha256).toHex());
 request.setAttribute(QNetworkRequest::CookieLoadControlAttribute,QNetworkRequest::Manual);
 request.setAttribute(QNetworkRequest::CookieSaveControlAttribute,QNetworkRequest::Manual);
 request.setAttribute(QNetworkRequest::CacheLoadControlAttribute,QNetworkRequest::AlwaysNetwork);
 request.setAttribute(QNetworkRequest::CacheSaveControlAttribute,false);
 request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
 request.setTransferTimeout(transferTimeoutMs);
 return request;
}
Error sendVersionCount(const QByteArray& body) {
 if(!version_count::validBody(body))return {"invalid_request",putgd::strings::cli::version_count_send::the_version_count_is_not(),{}};
 Error error;const auto url=version_count::endpoint(error);if(error)return error;
 QNetworkAccessManager network;QEventLoop loop;
 auto* reply=network.post(versionCountRequest(url,body),body);
 // The transfer timeout only stops a silent connection; this ends the whole request.
 QTimer::singleShot(transferTimeoutMs,reply,[reply]{reply->abort();});
 QObject::connect(reply,&QNetworkReply::finished,&loop,&QEventLoop::quit);
 if(!reply->isFinished())loop.exec();
 reply->deleteLater();
 const auto status=reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
 if(reply->error()!=QNetworkReply::NoError||status<200||status>299)
  return {"version_count_unavailable",putgd::strings::cli::version_count_send::app_put_gd_did_not(),
   {{"httpStatus",status?QJsonValue(status):QJsonValue()},{"network",reply->error()==QNetworkReply::NoError?QString():networkErrorText(*reply)}}};
 return {};
}
int runVersionCountMode(int argc,char** argv) {
 QCoreApplication app(argc,argv);QCoreApplication::setOrganizationName("putgd");QCoreApplication::setApplicationName("putgd-cli");
 // The resident checks the setting; the build and environment are checked
 // again here, so no other caller sends from a build or session that must not.
 const auto build=update::build(QJsonDocument::fromJson(buildManifestJson()).object());
 if(!version_count::built()||!build.supported||version_count::disabledByEnvironment()||version_count::disabledOnThisComputer())
  return finish({"version_count_off",putgd::strings::cli::version_count_send::this_build_or_session_does(),{}});
 useHostCaBundle();
 return finish(sendVersionCount(QByteArray(argv[2])),{{"sent",true}});
}
}
