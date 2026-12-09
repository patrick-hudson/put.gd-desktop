#include "EncryptCheck.h"
#include "core/Operation.h"
#include "OperationService.h"
#include "core/Log.h"
#include "core/EncryptJob.h"
#include "encrypt/EncryptPage.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QUuid>
#include "putgd/strings/resident.h"
namespace putgd {
namespace {
QJsonObject failed(const QString& reason,const QString& cleanup={}) {QJsonObject out{{"state","failed"},{"reason",reason}};if(!cleanup.isEmpty())out["cleanup"]=cleanup;return out;}
QString uuid() {return QUuid::createUuid().toString(QUuid::WithoutBraces);}
}
Destination encryptCheckDestination(const QString& profileId,const QJsonObject& profile,const QString& revision) {
 return {profile.value("provider").toString(),profileId,revision,profile.value("settings").toObject(),profile.value("credentials").toObject()};
}
QJsonObject runEncryptCheck(StorageProvider& provider,const Destination& destination,const QString& staging,const QString& cli,std::shared_ptr<std::atomic_bool> cancelled) {
 if(!cancelled)cancelled=std::make_shared<std::atomic_bool>(false);
 if(destination.profileRevision.isEmpty())return failed(putgd::strings::resident::encrypt_check::the_destinations_settings_revision_is());
 const auto caps=provider.capabilities(destination);
 if(!caps.encryptUnavailable.isEmpty())return failed(caps.encryptUnavailable);
 // The page, as a private file the provider uploads like any artifact.
 const auto page=encrypt::probePage();
 if(!QDir().mkpath(staging))return failed(putgd::strings::resident::encrypt_check::couldnt_write_the_test_page());
 Artifact artifact;artifact.id=uuid();artifact.path=staging+"/"+artifact.id;artifact.name=EncryptJob::randomName("html");artifact.mime="text/html";artifact.category="other";
 artifact.bytes=page.size();artifact.sha256=QString::fromLatin1(QCryptographicHash::hash(page,QCryptographicHash::Sha256).toHex());artifact.namingPrepared=true;
 // The test page goes again on every way out once this check made it, a failed write included.
 QFile file(artifact.path);if(!file.open(QIODevice::WriteOnly|QIODevice::NewOnly))return failed(putgd::strings::resident::encrypt_check::couldnt_write_the_test_page());
 const auto removeFile=qScopeGuard([&]{file.close();QFile::remove(artifact.path);});
 if(!file.setPermissions(QFile::ReadOwner|QFile::WriteOwner)||file.write(page)!=page.size()||!file.flush())return failed(putgd::strings::resident::encrypt_check::couldnt_write_the_test_page());
 file.close();
 auto check=awaitProvider<NameCheck>([&](auto cb){provider.checkName(destination,artifact.name,cb,cancelled);});
 if(cancelled->load())return {{"state","cancelled"}};
 if(check.error||check.status!="absent")return failed(check.error?check.error.message:putgd::strings::resident::encrypt_check::couldnt_find_a_free_name());
 UploadRequest request{destination,artifact,artifact.name,uuid(),"absent",check.objectReference,check.concurrencyToken,cancelled};
 // Providers that journal an upload (SFTP's temporary file, S3's multipart ID) ask before they
 // rely on remote state. The test page keeps no durable journal (a known limit), so each step
 // is acknowledged as it comes.
 request.checkpoint=[](const QJsonObject&,std::function<void(Error)> ack){ack({});};
 auto uploaded=awaitProvider<UploadResult>([&](auto cb){provider.upload(request,cb);});
 if(uploaded.status!="uploaded")return failed(uploaded.error?uploaded.error.message:putgd::strings::resident::encrypt_check::the_test_page_didnt_upload(),uploaded.status=="unknown"?QStringLiteral("unknown"):QString());
 const auto receipt=uploaded.receipt;const auto url=receipt.directUrl;
 // Removes the test page whatever the fetch found; the destination keeps nothing of it.
 const auto cleanup=[&]()->QString {
  if(!provider.receiptCapabilities(receipt).safeRemoval())return QStringLiteral("left");
  auto removed=awaitProvider<DeleteResult>([&](auto cb){provider.remove({uuid(),receipt,{},std::make_shared<std::atomic_bool>(false)},[](const QJsonObject&,std::function<void(Error)> ack){ack({});},cb);});
  return removed.status=="removed"||removed.status=="missing"?QStringLiteral("removed"):QStringLiteral("failed");
 };
 if(url.isEmpty()){const auto left=cleanup();return failed(putgd::strings::resident::encrypt_check::destination_gives_no_link_an(),left);}
 // On plain http anyone on the network path can swap a put.gd page, plain or encrypted (and read an
 // encrypted page's key), so the link recipients open must be https from its first request (or on this computer).
 // One rule with what uploads give out (OperationItem::safePageLink, #2436).
 if(!OperationItem::safePageLink(url)){const auto left=cleanup();return failed(putgd::strings::resident::encrypt_check::the_link_address_isnt_https(),left);}
 // Cancelled after the upload: the test page still goes, and nothing more is fetched.
 if(cancelled->load()){const auto left=cleanup();return QJsonObject{{"state","cancelled"},{"cleanup",left}};}
 // The link goes over standard input: a presigned link's signature never reaches a command line.
 QProcess probe;probe.setStandardErrorFile(QProcess::nullDevice());probe.start(cli,{"--encrypt-probe","-"});
 QJsonObject answer;
 if(probe.waitForStarted(10000)) {
  probe.write(url.toUtf8()+'\n');probe.closeWriteChannel();
  // Up to 90 s, but a cancel stops it at once.
  for(int waited=0;waited<90000&&!probe.waitForFinished(200);waited+=200)if(cancelled->load())break;
  if(probe.state()==QProcess::NotRunning)answer=QJsonDocument::fromJson(probe.readAllStandardOutput().trimmed()).object();
 }
 if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(2000);}
 if(cancelled->load()){const auto left=cleanup();return QJsonObject{{"state","cancelled"},{"cleanup",left}};}
 const auto got=answer["result"].toObject();
 QString reason;
 if(!answer["ok"].toBool())reason=putgd::strings::resident::encrypt_check::couldnt_open_the_test_pages();
 else if(!got["network"].toString().isEmpty()||got["httpStatus"].toInt()!=200)reason=got["httpStatus"].toInt()?QStringLiteral("The test page's link answered HTTP %1.").arg(got["httpStatus"].toInt()):putgd::strings::resident::encrypt_check::couldnt_open_the_test_pages();
 else if(got["contentType"].toString()!="text/html")reason=QStringLiteral("The destination serves .html files as %1, so browsers won't open put.gd's encrypted links or albums.").arg(got["contentType"].toString().isEmpty()?QStringLiteral("no type"):got["contentType"].toString());
 else if(got["attachment"].toBool())reason=putgd::strings::resident::encrypt_check::the_destination_makes_browsers_download();
 else if(!OperationItem::safePageLink(got["finalScheme"].toString()+QStringLiteral("://")+(got["finalHost"].toString().contains(':')?"["+got["finalHost"].toString()+"]":got["finalHost"].toString())+QStringLiteral("/")))reason=putgd::strings::resident::encrypt_check::the_link_ends_on_a();
 else if(got["tooLarge"].toBool()||qint64(got["bytes"].toDouble(-1))!=artifact.bytes||got["sha256"].toString()!=artifact.sha256)reason=putgd::strings::resident::encrypt_check::the_destination_changed_the_test();
 const auto left=cleanup();
 logging::info(logSettings(),"Encrypted-link check",{{"provider",destination.providerId},{"profileId",destination.profileId},{"passed",reason.isEmpty()},{"httpStatus",got["httpStatus"]},{"contentType",got["contentType"]},{"cleanup",left}});
 if(!reason.isEmpty())return failed(reason,left);
 return {{"state","passed"},{"cleanup",left}};
}
}
