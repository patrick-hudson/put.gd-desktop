#include "core/ByteSize.h"
#include "S3Driver.h"
#include "S3Journal.h"
#include <QXmlStreamReader>
#include "S3SdkContext.h"
#include "PublicUrl.h"
#include "SdkRuntime.h"
#include "S3ErrorDiagnostics.h"
#include "S3Multipart.h"
#include "core/CaBundle.h"
#include <QElapsedTimer>
#include <atomic>
#include <aws/core/auth/AWSCredentials.h>
#include <aws/core/http/HttpClientFactory.h>
#include <aws/core/http/HttpClient.h>
#include <aws/core/http/HttpResponse.h>
#include <algorithm>
#include <array>
#include <aws/core/client/CoreErrors.h>
#include <aws/core/client/AWSError.h>
#include <aws/core/client/RetryStrategy.h>
#include <aws/core/utils/memory/stl/AWSStreamFwd.h>
#include <aws/core/utils/threading/PooledThreadExecutor.h>
#include <aws/s3/S3Client.h>
#include <aws/s3/model/HeadObjectRequest.h>
#include <aws/s3/model/PutObjectRequest.h>
#include <aws/s3/model/AbortMultipartUploadRequest.h>
#include <aws/s3/model/CompleteMultipartUploadRequest.h>
#include <aws/s3/model/CompletedMultipartUpload.h>
#include <aws/s3/model/CreateMultipartUploadRequest.h>
#include <aws/s3/model/ListPartsRequest.h>
#include <aws/s3/model/UploadPartRequest.h>
#include <aws/s3/model/DeleteObjectRequest.h>
#include <aws/s3/model/GetBucketVersioningRequest.h>
#include <aws/s3/model/ListObjectVersionsRequest.h>
#include <aws/s3/model/ObjectCannedACL.h>
#include <aws/s3/model/StorageClass.h>
#include <QCryptographicHash>
#include <QFile>
#include <QHostAddress>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QUuid>
#include <condition_variable>
#include <fstream>
#include <map>
#include <optional>
#include <mutex>
#include <QSet>
#include <thread>
#include <chrono>
namespace putgd {
namespace {
Aws::String aws(const QString& value) { return value.toStdString(); }
// The AppImage's bundled libcurl looks only for Debian's bundle file; AppRun names
// the host's own (#329). Other builds keep libcurl's default.
void useHostCaFile(Aws::Client::ClientConfiguration& config) {
    const auto bundle = hostCaBundle();
    if (!bundle.isEmpty()) config.caFile = aws(bundle);
}
QString qt(const Aws::String& value) { return QString::fromUtf8(value.data(), int(value.size())); }
QString objectKey(const Destination& destination, const QString& candidate) {
    return s3ObjectKey(destination.settings, candidate);
}
bool stopped(const std::shared_ptr<std::atomic_bool>& token) { return token && token->load(); }
// A "." or ".." folder makes libcurl send a path other than the one the SDK
// signed, and the object would land under a key other than the recorded one (#1582).
Error prefixError() {
    return {"s3_settings_invalid", "Folder in bucket can't contain \".\" or \"..\" segments because S3 would store the file under a different key than put.gd records. Remove them in Destinations.", {}};
}
Error unaddressableKey() {
    return {"s3_key_invalid", "The saved object key contains a \".\" or \"..\" segment that S3 requests can't address reliably, so put.gd left the object alone. Check the bucket with another tool.", {}};
}
Error cancelled() {
    return {"cancelled", "Cancelled. Requests already sent to S3 may still have taken effect.", {}};
}
Error accessError() { return {"credential_setup_required", "Credentials for this destination are locked or missing. Unlock saved credentials, or enter them and select Save to keychain or Use for this session.", {}}; }
// Which request was denied decides what to check. Every stage is named, so a new one cannot fall through.
QString deniedGuidance(S3Stage stage) {
    switch (stage) {
    case S3Stage::UploadPut: return "S3 denied the upload. Check s3:PutObject in IAM and the bucket policy. Request public read also needs s3:PutObjectAcl and bucket settings that permit public ACLs.";
    case S3Stage::UploadCreate:
    case S3Stage::UploadPart:
    case S3Stage::UploadComplete: return ByteSize::labels("S3 denied the multipart upload used for files over 64 MiB. Check s3:PutObject in IAM and the bucket policy (it covers every part). Request public read also needs s3:PutObjectAcl and bucket settings that permit public ACLs.");
    case S3Stage::UploadAbort: return "S3 denied removing an incomplete multipart upload, so its uploaded parts keep using storage. Check s3:AbortMultipartUpload in IAM and the bucket policy, or add a bucket lifecycle rule that aborts incomplete multipart uploads.";
    case S3Stage::UploadListParts: return "S3 denied listing the parts of an interrupted multipart upload, so put.gd sends every part again. Check s3:ListMultipartUploadParts in IAM and the bucket policy.";
    case S3Stage::DeleteVersioning: return "S3 denied the bucket versioning check required for safe cleanup. Check s3:GetBucketVersioning in IAM and the bucket policy.";
    case S3Stage::DeleteVersion: return "S3 denied deletion of the recorded object version. Check s3:DeleteObjectVersion in IAM and the bucket policy, plus Object Lock, retention and MFA restrictions.";
    case S3Stage::DeleteVersionList: return "S3 denied listing this file's versions, so put.gd can't tell whether its kept version was removed. Check s3:ListBucketVersions in IAM and the bucket policy.";
    case S3Stage::DeleteObject:
    case S3Stage::DeleteMarker: return "S3 denied object cleanup. Check s3:DeleteObject in IAM and the bucket policy, and s3:DeleteObjectVersion when targeting a recorded version (including the null version). Also check Object Lock, retention and MFA restrictions.";
    case S3Stage::NameHead:
    case S3Stage::ObjectHead:
    case S3Stage::CurrentHead:
    case S3Stage::DeleteCurrentHead: return "S3 denied the object check. Check your access keys and s3:GetObject in IAM and the bucket policy, plus s3:GetObjectVersion for versioned checks. A missing object can also return 403 without s3:ListBucket, and S3 didn't report the exact cause.";
    }
    Q_UNREACHABLE();
    return {};
}
// A 501 names the request the service refused (#1677). A refused If-None-Match or If-Match is
// checked by put.gd and the request sent without it (#2398), so a 501 here refused the request itself.
QString unsupportedGuidance(S3Stage stage) {
    QString request;
    switch (stage) {
    case S3Stage::NameHead: request = "the check for an existing file of this name (HEAD)"; break;
    case S3Stage::ObjectHead: request = "the check of the recorded object (HEAD, naming its version when one was recorded)"; break;
    case S3Stage::CurrentHead:
    case S3Stage::DeleteCurrentHead: request = "the check of the current object (HEAD)"; break;
    case S3Stage::UploadPut: request = "uploading a file in one request (PutObject)"; break;
    case S3Stage::UploadComplete: request = "completing a multipart upload (CompleteMultipartUpload)"; break;
    case S3Stage::UploadCreate: request = ByteSize::labels("starting the multipart upload that files over 64 MiB use (CreateMultipartUpload)"); break;
    case S3Stage::UploadPart: request = "uploading a part of a multipart upload (UploadPart)"; break;
    case S3Stage::UploadListParts: request = "listing the parts of an interrupted multipart upload (ListParts)"; break;
    case S3Stage::UploadAbort: request = "removing an incomplete multipart upload (AbortMultipartUpload)"; break;
    case S3Stage::DeleteVersioning: request = "the bucket versioning check (GetBucketVersioning) that safe cleanup needs"; break;
    case S3Stage::DeleteMarker: request = "hiding the object behind a delete marker (DeleteObject)"; break;
    case S3Stage::DeleteVersion: request = "deleting the recorded object version (DeleteObject with a version ID)"; break;
    case S3Stage::DeleteObject: request = "deleting the object (DeleteObject)"; break;
    case S3Stage::DeleteVersionList: request = "listing the file's versions (ListObjectVersions)"; break;
    }
    return "The storage service does not implement " + request + ", which put.gd needs here. Check that the endpoint supports it.";
}
QString requestGuidance(const QString& name, int status, S3Stage stage, int curlCode) {
    if (name == "InvalidAccessKeyId") return "S3 doesn't recognize the Access key ID. Check that it's right, active, and belongs to this storage service, then select Save to keychain or Use for this session.";
    if (name == "SignatureDoesNotMatch") return "S3 couldn't verify the request signature. Check that Secret access key matches Access key ID, then check Region, Endpoint, and your system clock.";
    if (name == "ExpiredToken" || name == "InvalidToken" || name == "TokenRefreshRequired") return "The temporary Session token is expired or invalid. Renew your credentials, enter Access key ID, Secret access key, and Session token together, then select Save to keychain or Use for this session.";
    if (name == "RequestTimeTooSkewed" || name == "RequestExpired") return "S3 rejected the request time. Synchronize the system clock and try again.";
    if (name == "NoSuchBucket") return "S3 couldn't find the bucket. Check Bucket, Region, and Endpoint, and make sure the bucket exists.";
    if (name == "InvalidBucketName") return "S3 rejected the bucket name. Enter only the existing bucket name, without a URL or folder path.";
    if (name == "AuthorizationHeaderMalformed" || name == "PermanentRedirect" || status == 301) return "S3 rejected Region or Endpoint. Check that both match the bucket's location.";
    if (name == "AccessControlListNotSupported") return "This bucket doesn't accept ACLs. Change Upload access request to Use bucket policy, and make sure the bucket policy allows public reads if you use public links.";
    if (name == "NoSuchUpload") return "S3 no longer has this multipart upload (it was completed, aborted, or expired by a lifecycle rule). Select Retry upload to send the file again.";
    if (name == "EntityTooLarge") return ByteSize::labels("The storage service rejected the file size. Check its object and part size limits (Amazon S3 accepts objects up to 5 TiB).");
    if (name == "EntityTooSmall" || name == "InvalidPart" || name == "InvalidPartOrder") return ByteSize::labels("The storage service rejected the uploaded parts. It may not support S3 multipart uploads with parts of 5 MiB or larger. Check its multipart limits.");
    if (name == "BadDigest" || name == "XAmzContentSHA256Mismatch") return "The storage service received different bytes than put.gd sent. Select Retry upload. If it keeps happening, check proxies or network equipment that alter request bodies.";
    if (name == "NotImplemented" || status == 501) return unsupportedGuidance(stage);
    if (status == 403) return deniedGuidance(stage);
    if (curlCode == 6) return "Couldn't resolve the S3 Endpoint hostname. Check Endpoint, DNS, and your network connection.";
    if (curlCode == 7) return "Couldn't connect to the S3 Endpoint. Check Endpoint, your network, proxy, and firewall.";
    // A request that sends a file has no request timeout (#1758): it ends on a stall.
    if (curlCode == 28 && (stage == S3Stage::UploadPut || stage == S3Stage::UploadPart))
        return "The upload stalled or couldn't connect in time. Check the network and endpoint, or lower Minimum transfer speed, lengthen Low-speed window or raise Connect timeout in Advanced connection settings.";
    if (curlCode == 28 || name == "RequestTimeout") return "The S3 request timed out. Check your network and Endpoint, or raise Connect timeout or Request timeout in Advanced connection settings.";
    if (curlCode == 35 || curlCode == 60) return "The secure connection to S3 failed. Check the endpoint, system clock and trusted certificates, including any proxy certificate.";
    if (name == "SlowDown" || status == 429) return "S3 is limiting requests. Wait before retrying and reduce concurrent uploads if this continues.";
    if (status >= 500) return "S3 returned a server error. Try again later. Any unconfirmed upload or deletion stays in History.";
    if (status < 200) return "Couldn't reach S3 reliably. Check Endpoint, your network, proxy, and TLS settings. Any unconfirmed upload or deletion stays in History.";
    return QString("S3 rejected the request (HTTP %1). Check Bucket, Region, Endpoint, and access permissions.").arg(status);
}
// S3's x-amz-request-id and x-amz-id-2 identify a failed request to AWS support.
// They carry no secret; anything outside their alphabet is dropped.
QString requestIdentifier(const QString& value, qsizetype maximum) {
    static const QRegularExpression pattern(QStringLiteral("\\A[A-Za-z0-9+/=._-]+\\z"));
    const auto text = value.trimmed();
    return !text.isEmpty() && text.size() <= maximum && pattern.match(text).hasMatch() ? text : QString();
}
template<class E> QString responseHeader(const E& error, const char* name) {
    for (const auto& header : error.GetResponseHeaders())
        if (qt(header.first).compare(QLatin1String(name), Qt::CaseInsensitive) == 0) return qt(header.second);
    return {};
}
template<class E> void addRequestIds(const E& error, QJsonObject& details) {
    auto requestId = requestIdentifier(qt(error.GetRequestId()), 128);
    if (requestId.isEmpty()) requestId = requestIdentifier(responseHeader(error, "x-amz-request-id"), 128);
    const auto extended = requestIdentifier(responseHeader(error, "x-amz-id-2"), 256);
    if (!requestId.isEmpty()) details["requestId"] = requestId;
    if (!extended.isEmpty()) details["extendedRequestId"] = extended;
}
// A successful response's IDs (#148): the SDK keeps only x-amz-request-id, so both
// are read from the response headers once they have all arrived.
struct ResponseIds { QString request, extended; };
template<class R> void watchIds(R& request, ResponseIds& ids) {
    request.SetHeadersReceivedEventHandler([&ids](const Aws::Http::HttpRequest*, Aws::Http::HttpResponse* response) {
        if (!response) return;
        if (response->HasHeader("x-amz-request-id")) ids.request = requestIdentifier(qt(response->GetHeader("x-amz-request-id")), 128);
        if (response->HasHeader("x-amz-id-2")) ids.extended = requestIdentifier(qt(response->GetHeader("x-amz-id-2")), 256);
    });
}
QJsonObject withIds(QJsonObject record, const ResponseIds& ids, const Aws::String& resultId) {
    auto requestId = requestIdentifier(qt(resultId), 128);
    if (requestId.isEmpty()) requestId = ids.request;
    if (!requestId.isEmpty()) record["requestId"] = requestId;
    if (!ids.extended.isEmpty()) record["extendedRequestId"] = ids.extended;
    return record;
}
// #1601: the SDK sends $ & , : = and @ in a key as they are but signs them percent-encoded.
// AWS and most servers accept that; Garage checks the path as sent and answers 403. put.gd
// can't tell that apart from a real denial, so the error stays as it is and gains a hint
// when the key (prefix and name) contains one of those characters.
Error withNameCharactersHint(Error error, const QString& key) {
    if (error.code != "s3_permission_denied" && error.code != "s3_authentication_failed") return error;
    for (const auto character : QStringLiteral("$&,:=@"))
        if (key.contains(character)) {
            error.message += " Some S3-compatible services, such as Garage, can't verify names containing $ & , : = or @. If the file name or Folder in bucket has any of these characters, try renaming it.";
            break;
        }
    return error;
}
// The SDK refused the request before sending it: it could not build an endpoint from
// Region and Endpoint, such as a Region it drops because it is not a DNS label (#1675).
template<class E> bool notSent(const E& error) {
    return int(error.GetErrorType()) == int(Aws::Client::CoreErrors::ENDPOINT_RESOLUTION_FAILURE);
}
// The SDK's reason in put.gd's words: its own text may quote the endpoint, which
// messages and diagnostics never carry.
template<class E> Error notSentError(const E& error, S3Stage stage) {
    const auto reason = qt(error.GetMessage());
    QString why = "invalid Region or Endpoint";
    if (reason.contains("region must be set", Qt::CaseInsensitive) || reason.contains("invalid region", Qt::CaseInsensitive) ||
        reason.contains("region was not a valid", Qt::CaseInsensitive))
        why = "Region isn't a valid region code";
    else if (reason.contains("endpoint", Qt::CaseInsensitive) || reason.contains("URI", Qt::CaseSensitive) || reason.contains("hostname", Qt::CaseInsensitive))
        why = "Endpoint isn't a valid S3 address";
    return {"s3_settings_invalid", "Couldn't build an S3 request from these settings, so nothing was sent (" + why +
            "). Check Region and Endpoint in Destinations. Region takes a code such as us-east-1.",
            {{"httpStatus", int(error.GetResponseCode())}, {"sdkErrorType", int(error.GetErrorType())}, {"requestStage", s3StageName(stage)}, {"requestSent", false}}};
}
template<class E> Error wireError(const E& error, S3Stage stage, qint64 elapsedMs) {
    if (notSent(error)) return notSentError(error, stage);
    const auto name = qt(error.GetExceptionName());
    const int status = int(error.GetResponseCode());
    const int curlCode = sdkCurlCode({error.GetMessage().data(), error.GetMessage().size()});
    QString code = "s3_request_failed";
    if (name == "AccessControlListNotSupported") code = "s3_acl_incompatible";
    else if (QStringList{"InvalidAccessKeyId", "SignatureDoesNotMatch", "ExpiredToken", "InvalidToken", "TokenRefreshRequired", "RequestTimeTooSkewed", "RequestExpired"}.contains(name)) code = "s3_authentication_failed";
    else if (name == "NoSuchBucket") code = "s3_bucket_not_found";
    else if (name == "NoSuchUpload") code = "s3_multipart_missing";
    else if (name == "EntityTooLarge") code = "s3_object_too_large";
    else if (name == "NotImplemented" || status == 501) code = "s3_unsupported_request";
    else if (name == "InvalidBucketName") code = "s3_bucket_invalid";
    else if (name == "AuthorizationHeaderMalformed" || name == "PermanentRedirect" || status == 301) code = "s3_region_mismatch";
    else if (name == "ObjectLocked" || qt(error.GetMessage()).contains("retention", Qt::CaseInsensitive) ||
             qt(error.GetMessage()).contains("legal hold", Qt::CaseInsensitive)) code = "s3_retention_blocked";
    else if (qt(error.GetMessage()).contains("MFA", Qt::CaseInsensitive)) code = "s3_mfa_required";
    else if (status == 403) code = "s3_permission_denied";
    else if (status == 409 || status == 412) code = "precondition_changed";
    else if (status < 200 || status >= 500) code = "s3_transport_unknown";
    QString message=requestGuidance(name,status,stage,curlCode);
    if(code=="s3_retention_blocked")message="S3 blocked deletion because of Object Lock, retention, or a legal hold. Review the object's protection settings with the bucket administrator. put.gd doesn't bypass them.";
    else if(code=="s3_mfa_required")message="S3 requires MFA to delete this object. Delete it using your bucket administrator's MFA workflow, since put.gd doesn't bypass MFA.";
    else if(code=="precondition_changed")message="The S3 object changed during the request, so put.gd stopped without overwriting or deleting it. Check its state in the bucket before retrying.";
    QJsonObject details{{"httpStatus", status}, {"sdkErrorType", int(error.GetErrorType())},
             {"curlCode", curlCode},
             {"sdkRetryable", error.ShouldRetry()}, {"requestStage", s3StageName(stage)},
             {"elapsedMs", qMin(elapsedMs, qint64(86400000))}, {"serviceCode", QStringList{"AccessControlListNotSupported", "AccessDenied", "InvalidAccessKeyId", "SignatureDoesNotMatch", "ExpiredToken", "PreconditionFailed", "ConditionalRequestConflict", "InvalidRequest", "ObjectLocked", "SlowDown", "RequestTimeout", "InternalError", "ServiceUnavailable", "InvalidToken", "TokenRefreshRequired", "RequestTimeTooSkewed", "RequestExpired", "NoSuchBucket", "InvalidBucketName", "AuthorizationHeaderMalformed", "PermanentRedirect", "NoSuchUpload", "EntityTooLarge", "EntityTooSmall", "InvalidPart", "InvalidPartOrder", "BadDigest", "XAmzContentSHA256Mismatch", "NotImplemented"}.contains(name) ? name : QString("Unclassified")}};
    addRequestIds(error, details);
    return {code, message, details};
}
template<class E> bool absent(const E& error) { return int(error.GetResponseCode()) == 404; }
// The connection for this request was never set up, so nothing of it reached the server (#2051).
template<class E> bool neverConnected(const E& error) {
    return s3ConnectionNeverSetUp(int(error.GetResponseCode()), {error.GetMessage().data(), error.GetMessage().size()});
}
template<class E> bool ambiguous(const E& error) {
    if (notSent(error)) return false;
    const int status = int(error.GetResponseCode());
    // 501 Not Implemented is a definite refusal of an unsupported request.
    return status < 200 || (status >= 500 && status != 501);
}
// A bucket versioning check denied to the key (an R2 token scoped to one bucket can't read
// bucket configuration) or not implemented by the service (#1677).
template<class E> bool versioningUnreadable(const E& error) {
    const int status = int(error.GetResponseCode());
    return status == 403 || status == 501;
}
// A DELETE always goes out on a fresh connection that is never reused (SdkRuntime.cpp), so libcurl
// never resends it by itself: one whose connection was never set up wasn't sent (#2051).
template<class E> bool deleteAmbiguous(const E& error) { return ambiguous(error) && !neverConnected(error); }
// The cancellation of the deletion whose DELETE this thread is sending: no attempt after it.
thread_local const std::atomic_bool* retryCancellation = nullptr;
// SDK retries are off, except for a request whose connection was never set up (#2051) and that
// libcurl can't have sent by itself before (SdkRuntime::lastRequestResendable(): a read, or a
// request on a fresh, never-reused connection). Each S3 call runs in a new helper process on new
// connections, and a handshake the network resets would otherwise end a deletion unknown, or a
// name check failed, with the file untouched. Two more attempts, after 0.25 s and 1 s; the SDK
// signs each one again. Every other failure is returned on the first attempt, for the driver's
// own bounded and reconciled attempts.
class UnsentRetryStrategy final : public Aws::Client::RetryStrategy {
public:
    static constexpr long extraAttempts = 2;
    bool ShouldRetry(const Aws::Client::AWSError<Aws::Client::CoreErrors>& error, long attemptedRetries) const override {
        if (attemptedRetries >= extraAttempts || !neverConnected(error) || !SdkRuntime::lastRequestResendable()) return false;
        // The wait is here, not in the SDK's own sleep (CalculateDelayBeforeNextRetry is 0): the SDK
        // asks this before it sleeps, so a deletion cancelled during the wait must stop it here.
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(attemptedRetries == 0 ? 250 : 1000);
        while (std::chrono::steady_clock::now() < until) {
            if (retryCancellation && retryCancellation->load()) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return !(retryCancellation && retryCancellation->load());
    }
    long CalculateDelayBeforeNextRetry(const Aws::Client::AWSError<Aws::Client::CoreErrors>&, long) const override { return 0; }
    long GetMaxAttempts() const override { return extraAttempts + 1; }
};
// Only Cloudflare R2 itself is trusted to keep no versions when it answers a request naming one
// with 501. A proxy or another S3-compatible front could answer so while the bucket behind it
// keeps versions, and an unversioned delete there would leave the recorded version behind a
// marker, or remove a null version for good. Elsewhere a denied versioning check stops.
bool cloudflareR2(const Destination& destination) {
    const auto endpoint = destination.settings["endpoint"].toString();
    return QUrl(endpoint).scheme() == QLatin1String("https") && s3CloudflareR2Endpoint(endpoint);
}
// Only the explicit synthetic destination test uses this unsigned GET. Keep
// its response bounded even when a public endpoint returns unexpected content.
class SyntheticResponseStream final : public Aws::IOStream {
    class Buffer final : public std::streambuf {
        std::array<char, 4096> bytes_{};
    protected:
        pos_type seekoff(off_type offset, std::ios_base::seekdir direction,
                         std::ios_base::openmode mode) override {
            // The SDK queries tellp() before each write. Allow position queries
            // without permitting writes to seek beyond the fixed response bound.
            if (offset == 0 && direction == std::ios_base::cur && mode == std::ios_base::out)
                return pos_type(pptr() - pbase());
            return pos_type(off_type(-1));
        }
    public:
        explicit Buffer(qsizetype limit) { setp(bytes_.data(), bytes_.data() + qMin(limit, qsizetype(bytes_.size()))); }
        QByteArray bytes() const { return QByteArray(pbase(), pptr() - pbase()); }
    } buffer_;
public:
    explicit SyntheticResponseStream(qsizetype limit) : Aws::IOStream(nullptr), buffer_(limit) { rdbuf(&buffer_); }
    QByteArray bytes() const { return buffer_.bytes(); }
};
bool publicFixtureMatches(const StorageReceipt& published, const QByteArray& expected, int* status = nullptr, bool* authorizationRequired = nullptr) {
    Aws::Client::ClientConfiguration config(false, "legacy", true);
    config.verifySSL = true;
    useHostCaFile(config);
    config.followRedirects = Aws::Client::FollowRedirectsPolicy::NEVER;
    config.connectTimeoutMs = published.destination.settings["connectTimeoutMs"].toInt();
    config.httpRequestTimeoutMs = published.destination.settings["requestTimeoutMs"].toInt();
    config.requestTimeoutMs = published.destination.settings["lowSpeedTimeSeconds"].toInt() * 1000L;
    config.lowSpeedLimit = published.destination.settings["lowSpeedBytesPerSecond"].toInt();
    auto client = Aws::Http::CreateHttpClient(config);
    const QUrl publicUrl(published.directUrl);
    Aws::Http::URI uri(aws(publicUrl.toString(QUrl::FullyEncoded)));
    // SDK URI takes decoded path segments and performs the wire encoding itself.
    // Passing the already encoded public path would escape each '%' twice.
    uri.SetPath(aws(publicUrl.path(QUrl::FullyDecoded)));
    auto request = Aws::Http::CreateHttpRequest(uri, Aws::Http::HttpMethod::HTTP_GET,
        [limit = authorizationRequired ? qsizetype(4096) : expected.size() + 1] { return Aws::New<SyntheticResponseStream>("putgd-public-fixture", limit); });
    // CreateHttpRequest/MakeRequest do not apply an AWS signer or credentials.
    auto response = client->MakeRequest(request);
    if(status)*status=response?int(response->GetResponseCode()):0;
    if(authorizationRequired){
        *authorizationRequired=false;
        if(response&&int(response->GetResponseCode())==400)if(auto* body=dynamic_cast<SyntheticResponseStream*>(&response->GetResponseBody())){
            QXmlStreamReader xml(body->bytes());QString code,message;
            while(!xml.atEnd()){xml.readNext();if(xml.isStartElement()&&xml.name()==QLatin1String("Code"))code=xml.readElementText();else if(xml.isStartElement()&&xml.name()==QLatin1String("Message"))message=xml.readElementText();}
            // R2's S3 API refuses an unauthenticated GET with this structured 400.
            *authorizationRequired=!xml.hasError()&&code=="InvalidArgument"&&message.contains("Authorization",Qt::CaseInsensitive);
        }
    }
    if (!response || response->GetResponseCode() != Aws::Http::HttpResponseCode::OK) return false;
    auto* body = dynamic_cast<SyntheticResponseStream*>(&response->GetResponseBody());
    return body && body->bytes() == expected;
}
using Client = Aws::S3::S3Client;
using Head = Aws::S3::Model::HeadObjectOutcome;
Head head(Client& client, const Destination& destination, const QString& key, const QString& version = {}, const std::shared_ptr<std::atomic_bool>& cancellation = {}) {
    Aws::S3::Model::HeadObjectRequest request;
    request.SetBucket(aws(destination.settings["bucket"].toString()));
    request.SetKey(aws(key));
    if (!version.isEmpty()) request.SetVersionId(aws(version));
    // SdkRuntime installs the SDK continuation handler as Curl progress, even
    // while a HEAD is waiting for response headers and transfers no body.
    if (cancellation) request.SetContinueRequestHandler([cancellation](const Aws::Http::HttpRequest*) { return !stopped(cancellation); });
    return client.HeadObject(request);
}
// Whether the service answers 501 to a HEAD naming a version, as Cloudflare R2 does: it keeps
// no versions, so a key holds one object. Asked only when GetBucketVersioning is denied, as
// it is to an R2 token scoped to one bucket (#1677). Amazon S3 answers such a HEAD with the
// version, 404 or 403, never 501, so a denied check there still stops deletion.
bool versionsRefused(Client& client, const Destination& destination, const QString& key, const QString& version) {
    const auto named = head(client, destination, key, version.isEmpty() ? QStringLiteral("null") : version);
    return !named.IsSuccess() && int(named.GetError().GetResponseCode()) == 501;
}
QString metadata(const Aws::S3::Model::HeadObjectResult& result, const char* name) {
    const auto it = result.GetMetadata().find(name);
    return it == result.GetMetadata().end() ? QString{} : qt(it->second);
}
StorageReceipt receipt(const Destination& destination, const QString& key, const QString& identity,
                       const QString& hash, qint64 bytes, const QString& etag, const QString& version) {
    StorageReceipt result;
    result.destination = destination;
    result.objectReference = {{"schemaVersion", 1}, {"key", key}, {"versionId", version},
                              {"sha256", hash}, {"bytes", double(bytes)}};
    result.publicationId = identity;
    result.concurrencyToken = etag;
    result.directUrl = publicObjectUrl(destination.settings, key);
    return result;
}
// Called only in the SDK worker, using the receipt's saved destination and identity.
// versionless: a check just made (see versionless()) found the key holds one object, so the
// link names the key alone without asking again.
void signLink(Client& client, StorageReceipt& value, bool versionless = false) {
    if (value.destination.settings.value("linkMode") != "presigned") return;
    const auto seconds = value.destination.settings.value("linkValidityDays").toInt(7) * 86400;
    auto version=value.objectReference.value("versionId").toString();
    if(versionless)version.clear();
    if(!version.isEmpty()&&version!="null") {
        Aws::S3::Model::GetBucketVersioningRequest request;request.SetBucket(aws(value.destination.settings["bucket"].toString()));
        const auto status=client.GetBucketVersioning(request);
        // R2 returns an opaque write ID but has no version addressing.
        if(status.IsSuccess()&&status.GetResult().GetStatus()==Aws::S3::Model::BucketVersioningStatus::NOT_SET)version.clear();
        // An R2 token scoped to one bucket can't read its versioning (#1677). A link naming
        // the version would then be refused, so ask for the version itself: a 501 means
        // the service keeps none, and the link names the key alone.
        else if(!status.IsSuccess()&&versioningUnreadable(status.GetError())&&cloudflareR2(value.destination)&&
                versionsRefused(client,value.destination,s3StoredKey(value.objectReference["key"].toString()),version))version.clear();
    }
    if(version.isEmpty())value.directUrl=qt(client.GeneratePresignedUrl(aws(value.destination.settings["bucket"].toString()),
        aws(s3StoredKey(value.objectReference["key"].toString())),Aws::Http::HttpMethod::HTTP_GET,seconds));
    else {
        auto settings=value.destination.settings;settings["publicUrlBase"]=QJsonValue::Null;
        const QUrl url(publicObjectUrl(settings,value.objectReference["key"].toString()));
        Aws::Http::URI uri(aws(url.toString(QUrl::FullyEncoded)));uri.SetPath(aws(url.path(QUrl::FullyDecoded)));
        uri.AddQueryStringParameter("versionId",aws(version));
        value.directUrl=qt(client.Aws::Client::AWSClient::GeneratePresignedUrl(uri,Aws::Http::HttpMethod::HTTP_GET,seconds));
    }
    value.objectReference["linkExpiresAt"] = QDateTime::currentDateTimeUtc().addSecs(seconds).toString(Qt::ISODateWithMs);
}
StatResult inspect(Client& client, const StorageReceipt& expected, bool current = false) {
    const auto key = expected.objectReference["key"].toString();
    if (!s3KeyAddressable(key)) return {"unknown", {}, unaddressableKey()};
    const auto version = current ? QString{} : expected.objectReference["versionId"].toString();
    QElapsedTimer requestTimer;
    requestTimer.start();
    // A receipt made before #1582 may hold the key as typed; the request names the stored key.
    const auto outcome = head(client, expected.destination, s3StoredKey(key), version);
    if (!outcome.IsSuccess()) {
        if (absent(outcome.GetError())) return {"missing", {}, {}};
        return {"unknown", {}, wireError(outcome.GetError(), current ? S3Stage::CurrentHead : S3Stage::ObjectHead, requestTimer.elapsed())};
    }
    const auto& result = outcome.GetResult();
    if (result.GetDeleteMarker()) return {"missing", {}, {}};
    if (metadata(result, "putgd-publication") != expected.publicationId ||
        metadata(result, "putgd-sha256") != expected.objectReference["sha256"].toString() ||
        result.GetContentLength() != qint64(expected.objectReference["bytes"].toDouble()) ||
        (!expected.concurrencyToken.isEmpty() && qt(result.GetETag()) != expected.concurrencyToken) ||
        (!version.isEmpty() && qt(result.GetVersionId()) != version)) return {"foreign", {}, {}};
    return {"own", receipt(expected.destination, key, expected.publicationId,
                            metadata(result, "putgd-sha256"), result.GetContentLength(),
                            qt(result.GetETag()), qt(result.GetVersionId())), {}};
}
// #2398: Backblaze B2's S3 API answers 501 NotImplemented to If-None-Match and If-Match on
// PutObject, CompleteMultipartUpload and DeleteObject, and implements the same requests without
// them. A refused condition means the request did nothing, so put.gd checks the condition itself
// with a HEAD of the key and sends the request again without it. That leaves the window between
// the HEAD and the request taking effect that Garage and Zenko, which ignore the headers, always
// have. Only S3's NotImplemented error that names a header counts ("A header you provided implies
// functionality that is not implemented", as B2 and AWS word it): a bare 501 from a proxy, or a
// NotImplemented about something else, keeps its own handling and never drops a condition.
template<class E> bool conditionRefused(const E& error) {
    return !notSent(error) && int(error.GetResponseCode()) == 501 && qt(error.GetExceptionName()) == "NotImplemented" &&
           qt(error.GetMessage()).contains(QLatin1String("header you provided"), Qt::CaseInsensitive);
}
// The key's current object against a write's condition. Own: put.gd's own upload is already
// there (an earlier send published it). Holds: the key is free ("absent") or still holds the
// object with the recorded ETag ("match"). Changed: anything else. Unknown: the HEAD failed.
struct ConditionCheck { enum Kind { Holds, Own, Changed, Unknown } kind = Unknown; StorageReceipt receipt = {}; Error error = {}; };
ConditionCheck checkCondition(Client& client, const StorageReceipt& expected, const QString& condition, const QString& concurrencyToken) {
    const auto key = s3StoredKey(expected.objectReference["key"].toString());
    QElapsedTimer timer;
    timer.start();
    const auto current = head(client, expected.destination, key);
    if (!current.IsSuccess() || current.GetResult().GetDeleteMarker()) {
        if (!current.IsSuccess() && !absent(current.GetError()))
            return {ConditionCheck::Unknown, {}, wireError(current.GetError(), S3Stage::CurrentHead, timer.elapsed())};
        return {condition == "absent" ? ConditionCheck::Holds : ConditionCheck::Changed};
    }
    const auto& result = current.GetResult();
    if (metadata(result, "putgd-publication") == expected.publicationId &&
        metadata(result, "putgd-sha256") == expected.objectReference["sha256"].toString() &&
        result.GetContentLength() == qint64(expected.objectReference["bytes"].toDouble()))
        return {ConditionCheck::Own, receipt(expected.destination, expected.objectReference["key"].toString(), expected.publicationId,
                                             metadata(result, "putgd-sha256"), result.GetContentLength(), qt(result.GetETag()), qt(result.GetVersionId()))};
    if (condition == "match" && !concurrencyToken.isEmpty() && qt(result.GetETag()) == concurrencyToken) return {ConditionCheck::Holds};
    return {ConditionCheck::Changed};
}
// The conditions an endpoint and bucket refused in this worker, so later requests of the
// operation go straight to the check and skip the refused request. A refusal is remembered only
// once the same request without the condition succeeded, and only for that request and header:
// a service may enforce If-None-Match on PutObject and refuse it on CompleteMultipartUpload, say.
// A worker lasts one operation (or one kept session), so a new one asks the service again.
class RefusedConditions {
public:
    enum Request { Put, Complete, Delete };
    bool has(const Destination& destination, Request request, const char* header) {
        const std::lock_guard lock(mutex_);
        return endpoints_.contains(name(destination, request, header));
    }
    void add(const Destination& destination, Request request, const char* header) {
        const std::lock_guard lock(mutex_);
        endpoints_.insert(name(destination, request, header));
    }
private:
    static QString name(const Destination& destination, Request request, const char* header) {
        return QString::number(request) + QChar(0) + QLatin1String(header) + QChar(0) +
               destination.settings["endpoint"].toString().toLower() + QChar(0) + destination.settings["bucket"].toString();
    }
    std::mutex mutex_;
    QSet<QString> endpoints_;
};
StorageReceipt withoutVersion(StorageReceipt receipt) {
    receipt.objectReference.remove("versionId");
    return receipt;
}
// After an unversioned delete was answered with a delete marker (#1690), whether the recorded
// upload is still kept as a version at its key (#1771). Read-only: it lists the key's versions
// and checks each one with the recorded ETag against the recorded identity, by its version ID.
// Kept: one of them is the upload. Gone: none is. Unknown: a read failed or didn't answer for
// what it asked, named by error.
struct Hidden { enum Kind { Kept, Gone, Unknown } kind = Unknown; Error error = {}; };
Hidden keptVersion(Client& client, const StorageReceipt& expected, const std::shared_ptr<std::atomic_bool>& cancellation) {
    const auto key = s3StoredKey(expected.objectReference["key"].toString());
    const auto& destination = expected.destination;
    const auto unquoted = [](QString etag) { return etag.remove(QLatin1Char('"')); };
    const auto etag = unquoted(expected.concurrencyToken);
    const Error unanswered{"delete_unknown", "The bucket didn't answer for the version put.gd asked about.", {}};
    Aws::S3::Model::ListObjectVersionsRequest request;
    request.SetBucket(aws(destination.settings["bucket"].toString()));
    request.SetPrefix(aws(key));
    // Whether the listing showed any version or marker at the key. A reply that isn't a
    // version listing (a service that ignored the request's versions query) shows none.
    bool listedAny = false;
    // Versions list in key order, so the key's own come before any longer key it prefixes.
    for (int page = 0; page < 100; ++page) {
        if (stopped(cancellation)) return {Hidden::Unknown, cancelled()};
        QElapsedTimer timer;
        timer.start();
        const auto listed = client.ListObjectVersions(request);
        if (!listed.IsSuccess()) return {Hidden::Unknown, wireError(listed.GetError(), S3Stage::DeleteVersionList, timer.elapsed())};
        const auto& result = listed.GetResult();
        for (const auto& marker : result.GetDeleteMarkers()) listedAny = listedAny || qt(marker.GetKey()) == key;
        for (const auto& version : result.GetVersions()) {
            if (qt(version.GetKey()) != key) continue;
            listedAny = true;
            if (unquoted(qt(version.GetETag())) != etag) continue;
            if (stopped(cancellation)) return {Hidden::Unknown, cancelled()};
            const auto id = qt(version.GetVersionId());
            timer.restart();
            const auto found = head(client, destination, key, id, cancellation);
            if (!found.IsSuccess()) return {Hidden::Unknown, absent(found.GetError()) ? unanswered : wireError(found.GetError(), S3Stage::ObjectHead, timer.elapsed())};
            // A service that ignores the version ID answers for the current object instead.
            const auto answered = qt(found.GetResult().GetVersionId());
            if (found.GetResult().GetDeleteMarker() || (answered != id && !(answered.isEmpty() && id == "null"))) return {Hidden::Unknown, unanswered};
            const auto& object = found.GetResult();
            if (metadata(object, "putgd-publication") == expected.publicationId &&
                metadata(object, "putgd-sha256") == expected.objectReference["sha256"].toString() &&
                object.GetContentLength() == qint64(expected.objectReference["bytes"].toDouble()) &&
                qt(object.GetETag()) == expected.concurrencyToken) return {Hidden::Kept};
        }
        if (result.GetIsTruncated() && qt(result.GetNextKeyMarker()) == key) {
            request.SetKeyMarker(result.GetNextKeyMarker());
            request.SetVersionIdMarker(result.GetNextVersionIdMarker());
            continue;
        }
        if (listedAny) return {Hidden::Gone};
        // Nothing listed: gone only if the key holds nothing at all, not even a marker.
        timer.restart();
        const auto current = head(client, destination, key, {}, cancellation);
        if (!current.IsSuccess() && absent(current.GetError()) && !current.GetError().GetResponseHeaders().count("x-amz-delete-marker")) return {Hidden::Gone};
        if (!current.IsSuccess() && !absent(current.GetError())) return {Hidden::Unknown, wireError(current.GetError(), S3Stage::CurrentHead, timer.elapsed())};
        return {Hidden::Unknown, {"delete_unknown", "The bucket listed no versions of this file, yet something is still at its name.", {}}};
    }
    return {Hidden::Unknown, {"delete_unknown", "This file has too many versions in the bucket for put.gd to check them all.", {}}};
}
// Cloudflare R2 (#145) returns a version ID on every write but implements no versioning:
// a request naming a version gets 501, and the bucket reports no versioning status. Garage
// returns an opaque version ID in the PutObject response header (its multipart completion
// omits it) and has no versioning either; it answers a request naming that version with
// the object and no version ID, which the identity check takes for another object. A
// bucket whose versioning was never enabled holds one object per key, so a receipt from it
// is checked and removed like an unversioned one.
// An R2 API token with Object Read & Write scoped to one bucket can't read bucket
// configuration, so GetBucketVersioning is denied (#1677). On R2's own endpoint the 501
// already shows the service keeps no versions; only a bucket that says its versioning is
// on overrides it.
// Yes: check and remove it unversioned. No: the first answer stands. Unknown: a read
// needed to tell a version-only mismatch from another object failed; the caller reports
// unknown with this error, so a Retry checks again instead of settling on "changed".
// refused: the service answered 501 to a request naming a version.
struct Versionless { enum Kind { No, Yes, Unknown } kind = No; Error error = {}; bool refused = false; };
Versionless versionless(Client& client, const StorageReceipt& expected, const StatResult& found) {
    const auto version = expected.objectReference["versionId"].toString();
    if (version.isEmpty() || version == "null") return {};
    const bool refused = found.status == "unknown" && found.error.details["httpStatus"].toInt() == 501;
    if (!refused && found.status != "foreign") return {};
    if (!refused) {
        // Everything but the version ID must match the object that is current at the key.
        const auto current = inspect(client, withoutVersion(expected), true);
        if (current.status == "unknown") return {Versionless::Unknown, current.error};
        if (current.status != "own") return {};
    }
    Aws::S3::Model::GetBucketVersioningRequest request;
    request.SetBucket(aws(expected.destination.settings["bucket"].toString()));
    QElapsedTimer timer;
    timer.start();
    const auto outcome = client.GetBucketVersioning(request);
    if (!outcome.IsSuccess()) {
        if (refused && versioningUnreadable(outcome.GetError()) && cloudflareR2(expected.destination)) return {Versionless::Yes, {}, true};
        return {Versionless::Unknown, wireError(outcome.GetError(), S3Stage::DeleteVersioning, timer.elapsed())};
    }
    const bool none = outcome.GetResult().GetStatus() == Aws::S3::Model::BucketVersioningStatus::NOT_SET;
    return {none ? Versionless::Yes : Versionless::No, {}, refused && none};
}
// stat() and refreshLink(): versionlessKey says the key was found to hold one object.
StatResult checkedStat(Client& client, const StorageReceipt& expected, bool& versionlessKey) {
    auto found = inspect(client, expected);
    const auto check = versionless(client, expected, found);
    if (check.kind == Versionless::Unknown) return {"unknown", {}, check.error};
    versionlessKey = check.kind == Versionless::Yes;
    if (versionlessKey) {
        found = inspect(client, withoutVersion(expected), true);
        // The recorded ID names the only object the key can hold; keep the receipt as recorded.
        if (found.status == "own") found.receipt.objectReference["versionId"] = expected.objectReference["versionId"];
    }
    if (found.status == "own" && expected.destination.settings.value("linkMode")=="presigned") found.receipt=expected;
    return found;
}
Error checkpoint(const DurableCheckpoint& save, const QJsonObject& progress) {
    std::mutex mutex;
    std::condition_variable condition;
    bool done = false;
    Error result;
    save(progress, [&](Error error) {
        std::lock_guard lock(mutex);
        result = error;
        done = true;
        condition.notify_one();
    });
    std::unique_lock lock(mutex);
    condition.wait(lock, [&] { return done; });
    return result;
}
// One part of the retained artifact as a seekable request body. Positions are
// relative to the part; reads never pass its end. The SDK reads it once for the
// signed payload hash and again for the request, so only this buffer is held.
class PartStream final : public Aws::IOStream {
    class Buffer final : public std::streambuf {
        std::filebuf file_;
        qint64 offset_ = 0, length_ = 0, end_ = 0; // end_: part position after the buffered bytes
        std::array<char, 64 * 1024> bytes_{};
    protected:
        int_type underflow() override {
            if (gptr() < egptr()) return traits_type::to_int_type(*gptr());
            const auto count = qMin<qint64>(qint64(bytes_.size()), length_ - end_);
            if (count <= 0 || file_.pubseekpos(offset_ + end_, std::ios::in) != pos_type(offset_ + end_)) return traits_type::eof();
            const auto read = file_.sgetn(bytes_.data(), count);
            if (read <= 0) return traits_type::eof();
            end_ += read;
            setg(bytes_.data(), bytes_.data(), bytes_.data() + read);
            return traits_type::to_int_type(*gptr());
        }
        pos_type seekoff(off_type delta, std::ios_base::seekdir direction, std::ios_base::openmode mode) override {
            if (!(mode & std::ios_base::in)) return pos_type(off_type(-1));
            const qint64 current = end_ - (egptr() - gptr());
            const qint64 target = (direction == std::ios_base::beg ? 0 : direction == std::ios_base::cur ? current : length_) + delta;
            if (target < 0 || target > length_) return pos_type(off_type(-1));
            if (target != current) {
                end_ = target;
                setg(bytes_.data(), bytes_.data(), bytes_.data());
            }
            return pos_type(target);
        }
        pos_type seekpos(pos_type position, std::ios_base::openmode mode) override {
            return seekoff(off_type(position), std::ios_base::beg, mode);
        }
    public:
        bool open(const QString& path, qint64 offset, qint64 length) {
            offset_ = offset;
            length_ = length;
            return file_.open(path.toStdString(), std::ios::in | std::ios::binary);
        }
    } buffer_;
    bool open_ = false;
public:
    PartStream(const QString& path, qint64 offset, qint64 length) : Aws::IOStream(nullptr) {
        open_ = buffer_.open(path, offset, length);
        rdbuf(&buffer_);
    }
    bool isOpen() const { return open_; }
};
QByteArray partDigest(const QString& path, qint64 offset, qint64 length) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || !file.seek(offset)) return {};
    QCryptographicHash md5(QCryptographicHash::Md5);
    for (qint64 left = length; left > 0;) {
        const auto chunk = file.read(qMin<qint64>(left, 1024 * 1024));
        if (chunk.isEmpty()) return {};
        md5.addData(chunk);
        left -= chunk.size();
    }
    return md5.result();
}
QString plainEtag(const QString& etag) {
    auto value = etag;
    if (value.startsWith('"') && value.endsWith('"') && value.size() >= 2) value = value.mid(1, value.size() - 2);
    return value.toLower();
}
template<class E> Error partError(const E& error, S3Stage stage, qint64 elapsedMs, int part) {
    auto result = wireError(error, stage, elapsedMs);
    if (part > 0) result.details["partNumber"] = part;
    return result;
}
// Aborts a multipart upload so S3 keeps none of its parts. An upload S3 no longer
// has (completed, aborted, or expired by a lifecycle rule) counts as aborted.
Error abortMultipart(Client& client, const Aws::String& bucket, const QString& key, const QString& uploadId) {
    Aws::S3::Model::AbortMultipartUploadRequest cancel;
    cancel.SetBucket(bucket);
    cancel.SetKey(aws(key));
    cancel.SetUploadId(aws(uploadId));
    Error last;
    for (int attempt = 0; attempt < 3; ++attempt) {
        QElapsedTimer timer;
        timer.start();
        const auto outcome = client.AbortMultipartUpload(cancel);
        if (outcome.IsSuccess() || int(outcome.GetError().GetResponseCode()) == 404) return {};
        last = wireError(outcome.GetError(), S3Stage::UploadAbort, timer.elapsed());
        if (!ambiguous(outcome.GetError())) break;
    }
    return last;
}
// Files above the multipart threshold upload in parts streamed from the retained
// artifact, so memory stays bounded by one read buffer per lane whatever the file size.
// Part requests never publish: an uncertain part is simply sent again under the
// same number. Only CompleteMultipartUpload, sent with the item's create or replace
// precondition, can publish. It is sent once. Any answer but a clear success (a
// refusal, a precondition failure, a vanished upload, a lost reply, or a reply to a
// request libcurl resent on its own) is settled by one HEAD of the key (#1627): our
// object there means uploaded; a definitely absent key means failed, and the upload
// is aborted; a HEAD that can't tell keeps the item unknown with its parts.
// Cancellation and every failure that ends this attempt abort the upload so no
// parts keep using storage. A durable journal of the upload ID lets an attempt that
// could not abort (a crash, or a lost worker) resume on retry from the parts S3 lists.
UploadResult multipartUpload(Client& client, const UploadRequest& request, const QString& key,
                             const std::function<void(const QString&, qint64)>& report, RefusedConditions& refused) {
    const auto& settings = request.destination.settings;
    const auto bucket = aws(settings["bucket"].toString());
    const qint64 bytes = request.artifact.bytes;
    const qint64 partBytes = request.resume["partBytes"].toInteger();
    if (!s3ValidPlan(bytes, partBytes))
        return {"failed", {}, {"s3_multipart_invalid", "The multipart upload plan doesn't meet S3's part size or count limits. No new upload started.", {}}};
    const int parts = int(s3PartCount(bytes, partBytes));
    const auto expected = receipt(request.destination, key, request.publicationId, request.artifact.sha256, bytes, {}, {});
    auto save = [&](const QJsonObject& journal) { return request.checkpoint ? checkpoint(request.checkpoint, journal) : Error{}; };
    QJsonObject journal{{"schemaVersion", 1}, {"partBytes", double(partBytes)}};
    QString uploadId;
    // Abort reports whether S3 still holds parts of this upload.
    auto abort = [&](const QString& id, const QString& target) {
        if (id.isEmpty()) return true;
        if (abortMultipart(client, bucket, target, id)) return false;
        save({});
        return true;
    };
    // Ends the attempt without publication: S3 keeps no parts unless abort failed.
    auto fail = [&](Error error, const QString& status = QStringLiteral("failed")) -> UploadResult {
        if (!abort(uploadId, key)) {
            error.details["incompleteUpload"] = true;
            error.message += " Couldn't clean up the unfinished multipart upload, so its parts keep using storage until a bucket lifecycle rule or a later Retry upload removes them.";
        }
        return {status, {}, error};
    };
    // Another object holds the key. A collision lets History rename, skip or fail the item, so
    // it is reported only once the upload is aborted: if S3 refuses the abort, the item stays
    // unknown with its journal, which still names the parts (M8).
    // The same for a definitely absent key and failed. While S3 keeps the parts, the item is
    // unresolved either way.
    auto unresolved = [](Error error) -> UploadResult {
        error.details["incompleteUpload"] = true;
        error.message += QString(error.message.isEmpty() ? "" : " ") + "Couldn't clean up the unfinished multipart upload, so this item stays unresolved. Select Retry upload to try again, or grant s3:AbortMultipartUpload.";
        return {"unknown", {}, error};
    };
    auto collided = [&](Error error) -> UploadResult {
        if (abort(uploadId, key)) return {"collision", {}, error};
        return unresolved(error);
    };
    auto absentKey = [&](Error error) -> UploadResult {
        if (abort(uploadId, key)) return {"failed", {}, error};
        return unresolved(error);
    };
    // What the key says once a completion's outcome is in doubt, or the upload vanished.
    auto settle = [&](const Error& error, bool conflict) -> UploadResult {
        const auto found = inspect(client, expected, true);
        if (found.status == "own") {
            save({});
            return {"uploaded", found.receipt, {}};
        }
        // The HEAD can't tell: the item stays unknown, keeping its journal and parts.
        if (found.status == "unknown") return {"unknown", {}, error};
        if (found.status == "foreign") return collided(conflict ? error : Error{"precondition_changed", "Another object now exists at this file's key.", {}});
        return absentKey(error);
    };
    std::map<int, Aws::String> done;
    qint64 completed = 0;
    const auto previous = request.resume["uploadId"].toString();
    // A created upload's journal names its phase. One this build cannot read is
    // never resumed: guessing could report a completed upload as a collision.
    bool completing = false;
    if (!previous.isEmpty()) {
        const auto phase = s3UploadPhase(request.resume["phase"]);
        if (!phase) return {"failed", {}, {"s3_multipart_invalid", "This build of put.gd can't read the saved multipart upload progress, so it didn't resume the upload.", {}}};
        completing = *phase == S3UploadPhase::Completing;
    }
    if (!previous.isEmpty() &&
        (s3StoredKey(request.resume["key"].toString()) != key || request.resume["bytes"].toInteger() != bytes ||
         request.resume["sha256"].toString() != request.artifact.sha256 || request.resume["partBytes"].toInteger() != partBytes)) {
        // A journal for another target or another artifact is never resumed. One whose key
        // has a "." or ".." part names nothing a request can reach, so it is left alone,
        // as the standalone abandon path refuses it.
        // If S3 refuses to abort it, nothing new is created: a new upload ID would replace the
        // journal, and with it the only record of the old upload's parts.
        if (s3KeyAddressable(request.resume["key"].toString()) && !abort(previous, s3StoredKey(request.resume["key"].toString()))) {
            Error error{"publication_unknown", "Couldn't clean up an unfinished multipart upload for this file, so no new upload started. Select Retry upload, or grant s3:AbortMultipartUpload.", {}};
            error.details["incompleteUpload"] = true;
            return {"unknown", {}, error};
        }
    } else if (completing) {
        // A completion was sent before and its outcome never settled. It is not sent again:
        // the key decides, and only a definitely absent key starts a new upload.
        uploadId = previous;
        const auto found = inspect(client, expected, true);
        if (found.status == "own") {
            save({});
            return {"uploaded", found.receipt, {}};
        }
        if (found.status == "unknown") return {"unknown", {}, found.error};
        if (found.status == "foreign") return collided({"precondition_changed", "Another object now exists at this file's key.", {}});
        if (!abort(previous, key)) return unresolved({"publication_unknown", "", {}});
        uploadId.clear();
    } else if (!previous.isEmpty()) {
        uploadId = previous;
        Aws::S3::Model::ListPartsRequest list;
        list.SetBucket(bucket);
        list.SetKey(aws(key));
        list.SetUploadId(aws(uploadId));
        list.SetMaxParts(1000);
        for (int page = 0; page < 11; ++page) {
            QElapsedTimer timer;
            timer.start();
            const auto outcome = client.ListParts(list);
            if (!outcome.IsSuccess()) {
                const int status = int(outcome.GetError().GetResponseCode());
                if (status == 404) {
                    // Completed or aborted: our object is either published or absent.
                    const auto found = inspect(client, expected, true);
                    if (found.status == "own") {
                        save({});
                        return {"uploaded", found.receipt, {}};
                    }
                    if (found.status == "unknown") return {"unknown", {}, found.error};
                    if (found.status == "foreign")
                        return {"collision", {}, {"precondition_changed", "Another object now exists at this file's key.", {}}};
                    save({});
                    uploadId.clear();
                } else if (status == 403) {
                    // Without the listing, every part is sent again under the same upload.
                    done.clear();
                } else {
                    const auto error = partError(outcome.GetError(), S3Stage::UploadListParts, timer.elapsed(), 0);
                    return {"failed", {}, error};
                }
                break;
            }
            for (const auto& part : outcome.GetResult().GetParts()) {
                const int number = part.GetPartNumber();
                if (number < 1 || number > parts) continue;
                const qint64 offset = qint64(number - 1) * partBytes;
                const qint64 length = qMin(partBytes, bytes - offset);
                // Keep a listed part only if S3 holds exactly these bytes.
                if (part.GetSize() == length && plainEtag(qt(part.GetETag())) == QString::fromLatin1(partDigest(request.artifact.path, offset, length).toHex()))
                    done[number] = part.GetETag();
            }
            if (!outcome.GetResult().GetIsTruncated()) break;
            list.SetPartNumberMarker(outcome.GetResult().GetNextPartNumberMarker());
        }
        for (const auto& [number, etag] : done) completed += qMin(partBytes, bytes - qint64(number - 1) * partBytes);
    }
    if (uploadId.isEmpty()) {
        // An Endpoint with a path is allowed here only to finish or abort an upload it started
        // (#1676): a new multipart upload there would land under the doubled key again.
        if (const auto problem = s3EndpointProblem(settings["endpoint"].toString()); !problem.isEmpty())
            return {"failed", {}, {"s3_settings_invalid", problem, {{"field", "endpoint"}}}};
        done.clear();
        completed = 0;
        Aws::S3::Model::CreateMultipartUploadRequest create;
        create.SetBucket(bucket);
        create.SetKey(aws(key));
        create.SetContentType(aws(request.artifact.mime));
        create.SetStorageClass(Aws::S3::Model::StorageClassMapper::GetStorageClassForName(aws(settings["storageClass"].toString())));
        if (settings.value("linkMode") != "presigned" && settings["aclMode"] == "public-read") create.SetACL(Aws::S3::Model::ObjectCannedACL::public_read);
        create.AddMetadata("putgd-publication", aws(request.publicationId));
        create.AddMetadata("putgd-sha256", aws(request.artifact.sha256));
        for (int attempt = 0; attempt < 3 && uploadId.isEmpty(); ++attempt) {
            if (stopped(request.cancellation)) return {"failed", {}, cancelled()};
            QElapsedTimer timer;
            timer.start();
            const auto outcome = client.CreateMultipartUpload(create);
            if (outcome.IsSuccess()) uploadId = qt(outcome.GetResult().GetUploadId());
            else if (!ambiguous(outcome.GetError()) || attempt == 2) return {"failed", {}, partError(outcome.GetError(), S3Stage::UploadCreate, timer.elapsed(), 0)};
        }
        if (uploadId.isEmpty()) return {"failed", {}, {"s3_multipart_invalid", "S3 started a multipart upload without returning an upload ID. Select Retry upload to try again.", {}}};
    }
    journal["uploadId"] = uploadId;
    journal["key"] = key;
    journal["bytes"] = double(bytes);
    journal["sha256"] = request.artifact.sha256;
    journal["phase"] = s3UploadPhaseName(S3UploadPhase::Parts);
    // The upload ID is durable before any part relies on it.
    if (auto error = save(journal)) return fail(error);
    report("uploading", completed);
    // Parts go out on one lane, plus one per idle upload slot the resident lends,
    // up to four (#174). Any order is safe: a part is retried under its own number,
    // the journal names only the upload, and completion lists parts in number order.
    // A lane past the lent width finishes its part in flight and starts no other.
    struct Lanes {
        std::mutex mutex;
        std::condition_variable changed;
        int next = 1, width = 1;
        std::array<bool, s3MaximumPartLanes> busy{};
        std::array<qint64, s3MaximumPartLanes> sending{}; // bytes read of each lane's part in flight
        Error error;           // the first error that ends this attempt
        bool vanished = false; // some lane found that S3 no longer has the upload
        Error vanishedError;
        std::atomic_bool ended{false}; // error is set: parts in flight stop (#203)
    } lanes;
    auto progress = [&] { // lanes.mutex held
        qint64 total = completed;
        for (const auto value : lanes.sending) total += value;
        report("uploading", qMin(total, bytes));
    };
    struct Sent { bool ok = false; Aws::String etag; Error error; bool vanished = false; };
    auto sendPart = [&](int number, int lane) -> Sent {
        const qint64 offset = qint64(number - 1) * partBytes;
        const qint64 length = qMin(partBytes, bytes - offset);
        const auto digest = partDigest(request.artifact.path, offset, length);
        if (digest.isEmpty()) return {false, {}, {"artifact_invalid", "Couldn't read the temporary upload file. Capture or select the file again.", {}}};
        Error last;
        for (int attempt = 1; attempt <= 3; ++attempt) {
            if (stopped(request.cancellation)) return {false, {}, cancelled()};
            {
                std::lock_guard lock(lanes.mutex);
                if (lanes.error) return {};
            }
            auto body = Aws::MakeShared<PartStream>("putgd-part", request.artifact.path, offset, length);
            if (!body->isOpen()) return {false, {}, {"artifact_invalid", "Couldn't read the temporary upload file. Capture or select the file again.", {}}};
            Aws::S3::Model::UploadPartRequest put;
            put.SetBucket(bucket);
            put.SetKey(aws(key));
            put.SetUploadId(aws(uploadId));
            put.SetPartNumber(number);
            put.SetContentLength(length);
            // S3 rejects a part whose bytes differ from this digest (BadDigest).
            put.SetContentMD5(aws(QString::fromLatin1(digest.toBase64())));
            put.SetBody(body);
            // Cancel, or another lane's error, cuts a part in flight instead of
            // letting it run to the end of its transfer (#203). A cut part never
            // published anything: it is simply sent again on Retry.
            put.SetContinueRequestHandler([&](const Aws::Http::HttpRequest*) {
                return !stopped(request.cancellation) && !lanes.ended.load();
            });
            put.SetRequestSignedHandler([&](const Aws::Http::HttpRequest&) {
                std::lock_guard lock(lanes.mutex);
                lanes.sending[lane] = 0;
                progress();
            });
            put.SetDataSentEventHandler([&](const Aws::Http::HttpRequest*, long long amount) {
                if (amount <= 0) return;
                const auto position = body->rdbuf()->pubseekoff(0, std::ios::cur, std::ios::in);
                if (position < 0 || position > length) return;
                std::lock_guard lock(lanes.mutex);
                lanes.sending[lane] = qint64(position);
                progress();
            });
            ResponseIds ids;
            watchIds(put, ids);
            QElapsedTimer timer;
            timer.start();
            const auto outcome = client.UploadPart(put);
            if (outcome.IsSuccess()) {
                if (request.trace) {
                    // Diagnostics only (#148): numbers and S3's request IDs, never the key or upload ID.
                    int width = 1;
                    { std::lock_guard lock(lanes.mutex); width = lanes.width; }
                    try {
                        request.trace(withIds({{"event", "part"}, {"partNumber", number}, {"bytes", double(length)}, {"attempt", attempt},
                                               {"elapsedMs", timer.elapsed()}, {"lane", lane}, {"lanes", width}}, ids, outcome.GetResult().GetRequestId()));
                    } catch (...) {}
                }
                return {true, outcome.GetResult().GetETag(), {}};
            }
            // The upload vanished (completed, aborted elsewhere, or a lifecycle rule): reported even
            // when another lane's error came first, because the key must then decide (#1627).
            if (int(outcome.GetError().GetResponseCode()) == 404)
                return {false, {}, partError(outcome.GetError(), S3Stage::UploadPart, timer.elapsed(), number), true};
            // A part cut on cancel or by another lane's error reports that, not its transport error.
            if (stopped(request.cancellation)) return {false, {}, cancelled()};
            if (lanes.ended.load()) return {};
            last = partError(outcome.GetError(), S3Stage::UploadPart, timer.elapsed(), number);
            if (!ambiguous(outcome.GetError())) return {false, {}, last};
        }
        return {false, {}, last};
    };
    auto sendParts = [&](int lane) {
        std::unique_lock lock(lanes.mutex);
        for (;;) {
            while (lanes.next <= parts && done.count(lanes.next)) ++lanes.next;
            if (lanes.error || lanes.next > parts || lane >= lanes.width) break;
            const int number = lanes.next++;
            lock.unlock();
            const auto sent = sendPart(number, lane);
            lock.lock();
            lanes.sending[lane] = 0;
            if (sent.ok) {
                done[number] = sent.etag;
                completed += qMin(partBytes, bytes - qint64(number - 1) * partBytes);
                progress();
            } else {
                if (sent.vanished && !lanes.vanished) {
                    lanes.vanished = true;
                    lanes.vanishedError = sent.error;
                }
                if (!lanes.error) {
                    // Another lane's error ends the attempt; this part is sent again on retry.
                    lanes.error = sent.error ? sent.error : Error{"s3_multipart_invalid", "A multipart upload part failed without a server reply. Select Retry upload to try again.", {}};
                    lanes.ended = true;
                }
            }
        }
        lanes.busy[lane] = false;
        lanes.changed.notify_all();
    };
    std::array<std::thread, s3MaximumPartLanes> threads;
    {
        std::unique_lock lock(lanes.mutex);
        for (;;) {
            // The lent width comes from the resident without this lock held.
            lock.unlock();
            const int width = 1 + (request.extraLanes ? qBound(0, request.extraLanes(qMin(s3MaximumPartLanes - 1, parts - 1)), s3MaximumPartLanes - 1) : 0);
            lock.lock();
            lanes.width = width;
            while (lanes.next <= parts && done.count(lanes.next)) ++lanes.next;
            const bool more = !lanes.error && lanes.next <= parts;
            for (int lane = 0; more && lane < width; ++lane) {
                if (lanes.busy[lane]) continue;
                // An idle lane's thread has already given up the lock: join it here.
                if (threads[lane].joinable()) threads[lane].join();
                try {
                    threads[lane] = std::thread(sendParts, lane);
                    lanes.busy[lane] = true;
                } catch (...) {
                    if (lane == 0 && !lanes.error) {
                        lanes.error = {"s3_multipart_invalid", "Couldn't start uploading parts for this file. Select Retry upload to try again.", {}};
                        lanes.ended = true;
                    }
                }
            }
            if (std::none_of(lanes.busy.begin(), lanes.busy.end(), [](bool busy) { return busy; })) break;
            lanes.changed.wait_for(lock, std::chrono::milliseconds(100));
        }
    }
    for (auto& thread : threads)
        if (thread.joinable()) thread.join();
    // S3 no longer has the upload, as any lane found: it may have been completed meanwhile,
    // so the key decides, whatever error another lane reported first.
    if (lanes.vanished) return settle(lanes.vanishedError, false);
    if (lanes.error) return fail(lanes.error);
    if (int(done.size()) != parts) return fail({"s3_multipart_invalid", "A multipart upload part failed without a server reply. Select Retry upload to try again.", {}});
    report("uploading", completed);
    journal["phase"] = s3UploadPhaseName(S3UploadPhase::Completing);
    if (auto error = save(journal)) return fail(error);
    report("finalizing", bytes);
    Aws::S3::Model::CompletedMultipartUpload manifest;
    QCryptographicHash composite(QCryptographicHash::Md5);
    bool digestEtags = true;
    for (const auto& [number, etag] : done) {
        Aws::S3::Model::CompletedPart part;
        part.SetPartNumber(number);
        part.SetETag(etag);
        manifest.AddParts(part);
        const auto plain = plainEtag(qt(etag));
        const auto raw = QByteArray::fromHex(plain.toLatin1());
        digestEtags = digestEtags && plain.size() == 32 && raw.size() == 16;
        composite.addData(raw);
    }
    Aws::S3::Model::CompleteMultipartUploadRequest finish;
    finish.SetBucket(bucket);
    finish.SetKey(aws(key));
    finish.SetUploadId(aws(uploadId));
    finish.SetMultipartUpload(manifest);
    finish.SetMpuObjectSize(bytes);
    ResponseIds ids;
    watchIds(finish, ids);
    QElapsedTimer timer;
    timer.start();
    // #2398: on a service that refuses the condition, which completes nothing, the key decides:
    // put.gd's own object means an earlier send published it, and a key that meets the condition
    // gets the same completion without it, right after the check.
    const char* header = request.condition == "absent" ? "If-None-Match" : "If-Match";
    bool conditional = !refused.has(request.destination, RefusedConditions::Complete, header);
    Aws::S3::Model::CompleteMultipartUploadOutcome outcome;
    if (conditional) {
        if (request.condition == "absent") finish.SetIfNoneMatch("*");
        else finish.SetIfMatch(aws(request.concurrencyToken));
        outcome = client.CompleteMultipartUpload(finish);
        if (!outcome.IsSuccess() && conditionRefused(outcome.GetError())) {
            conditional = false;
        }
    }
    if (!conditional) {
        const auto check = checkCondition(client, expected, request.condition, request.concurrencyToken);
        if (check.kind == ConditionCheck::Own) {
            save({});
            return {"uploaded", check.receipt, {}};
        }
        if (check.kind == ConditionCheck::Unknown) return {"unknown", {}, check.error};
        if (check.kind == ConditionCheck::Changed) return collided({"precondition_changed", "Another object now exists at this file's key.", {}});
        if (stopped(request.cancellation)) return fail(cancelled());
        Aws::S3::Model::CompleteMultipartUploadRequest unconditional;
        unconditional.SetBucket(bucket);
        unconditional.SetKey(aws(key));
        unconditional.SetUploadId(aws(uploadId));
        unconditional.SetMultipartUpload(manifest);
        unconditional.SetMpuObjectSize(bytes);
        ids = {};
        watchIds(unconditional, ids);
        timer.restart();
        outcome = client.CompleteMultipartUpload(unconditional);
        if (outcome.IsSuccess()) refused.add(request.destination, RefusedConditions::Complete, header);
    }
    if (outcome.IsSuccess()) {
        save({});
        if (request.trace) {
            try {
                request.trace(withIds({{"event", "complete"}, {"parts", int(done.size())}, {"bytes", double(bytes)}, {"attempt", 1},
                                       {"elapsedMs", timer.elapsed()}}, ids, outcome.GetResult().GetRequestId()));
            } catch (...) {}
        }
        const auto etag = qt(outcome.GetResult().GetETag());
        // Plain-MD5 part ETags (no SSE-KMS) fix the object's ETag: MD5 of the part MD5s, a dash, the count.
        const auto expectedEtag = QString::fromLatin1(composite.result().toHex()) + "-" + QString::number(done.size());
        if (digestEtags && plainEtag(etag).contains('-') && plainEtag(etag) != expectedEtag)
            return {"unknown", {}, {"s3_multipart_checksum_mismatch", "S3 stored the file, but a part checksum didn't match what put.gd sent. Verify the object on S3 before using it.", {}}};
        return {"uploaded", receipt(request.destination, key, request.publicationId, request.artifact.sha256, bytes, etag,
                                    qt(outcome.GetResult().GetVersionId())), {}};
    }
    const int status = int(outcome.GetError().GetResponseCode());
    return settle(partError(outcome.GetError(), S3Stage::UploadComplete, timer.elapsed(), 0), status == 412 || status == 409);
}
// Test connection proves the extra multipart permissions on a synthetic key,
// without sending a part: create (s3:PutObject), list (s3:ListMultipartUploadParts),
// abort (s3:AbortMultipartUpload). The journal names the upload before any later step.
QJsonObject multipartProbe(Client& client, const Destination& destination, const DurableCheckpoint& save, Error& error) {
    const auto bucket = aws(destination.settings["bucket"].toString());
    const auto key = objectKey(destination, "putgd-test-" + QUuid::createUuid().toString(QUuid::WithoutBraces) + "-multipart.txt");
    QJsonObject journal{{"schemaVersion", 1}, {"phase", "synthetic_multipart_intent"}, {"destination", destination.toJson()}, {"key", key}};
    if ((error = checkpoint(save, journal))) return {{"status", "failed"}, {"stage", s3StageName(S3Stage::UploadCreate)}};
    Aws::S3::Model::CreateMultipartUploadRequest create;
    create.SetBucket(bucket);
    create.SetKey(aws(key));
    create.SetContentType("text/plain");
    create.SetStorageClass(Aws::S3::Model::StorageClassMapper::GetStorageClassForName(aws(destination.settings["storageClass"].toString())));
    if (destination.settings.value("linkMode") != "presigned" && destination.settings["aclMode"] == "public-read") create.SetACL(Aws::S3::Model::ObjectCannedACL::public_read);
    create.AddMetadata("putgd-publication", aws(QUuid::createUuid().toString(QUuid::WithoutBraces)));
    QElapsedTimer timer;
    timer.start();
    std::optional<SdkRuntime::SingleSendScope> once(std::in_place);
    const auto created = client.CreateMultipartUpload(create);
    once.reset();
    if (!created.IsSuccess()) {
        error = wireError(created.GetError(), S3Stage::UploadCreate, timer.elapsed());
        const int status = int(created.GetError().GetResponseCode());
        // A 408 doesn't prove the service refused it: the upload may exist (#1690).
        return {{"status", status == 403 ? "denied" : ambiguous(created.GetError()) || status == 408 ? "unknown" : "failed"}, {"stage", s3StageName(S3Stage::UploadCreate)}};
    }
    const auto uploadId = qt(created.GetResult().GetUploadId());
    // A success without an upload ID created an upload nothing can name or abort (#1690).
    if (uploadId.isEmpty()) {
        error = {"s3_multipart_unconfirmed", "S3 started the test multipart upload without returning an upload ID, so an unfinished upload may remain. Check the bucket for incomplete multipart uploads.", {}};
        return {{"status", "unknown"}, {"stage", s3StageName(S3Stage::UploadCreate)}};
    }
    journal["phase"] = "synthetic_multipart_created";
    journal["uploadId"] = uploadId;
    QJsonObject result{{"status", "ok"}};
    if ((error = checkpoint(save, journal))) result = {{"status", "failed"}, {"stage", s3StageName(S3Stage::UploadCreate)}};
    Aws::S3::Model::ListPartsRequest list;
    list.SetBucket(bucket);
    list.SetKey(aws(key));
    list.SetUploadId(aws(uploadId));
    timer.restart();
    const auto listed = client.ListParts(list);
    if (!listed.IsSuccess() && !error) {
        error = wireError(listed.GetError(), S3Stage::UploadListParts, timer.elapsed());
        result = {{"status", int(listed.GetError().GetResponseCode()) == 403 ? "denied" : "failed"}, {"stage", s3StageName(S3Stage::UploadListParts)}};
    }
    Aws::S3::Model::AbortMultipartUploadRequest cancel;
    cancel.SetBucket(bucket);
    cancel.SetKey(aws(key));
    cancel.SetUploadId(aws(uploadId));
    timer.restart();
    const auto aborted = client.AbortMultipartUpload(cancel);
    result["abort"] = aborted.IsSuccess() ? "aborted" : ambiguous(aborted.GetError()) ? "unknown" : "failed";
    if (!aborted.IsSuccess() && (!error || result["status"] == "ok")) {
        error = wireError(aborted.GetError(), S3Stage::UploadAbort, timer.elapsed());
        result["status"] = int(aborted.GetError().GetResponseCode()) == 403 ? "denied" : "failed";
        result["stage"] = s3StageName(S3Stage::UploadAbort);
    }
    journal["phase"] = "synthetic_multipart_finished";
    journal["abort"] = result["abort"];
    if (auto saved = checkpoint(save, journal); saved && !error) error = saved;
    return result;
}
}
struct NetworkS3Driver::State {
    CredentialLookup credentials;
    ReadinessCheck readiness;
    std::shared_ptr<S3SdkContext> runtime;
    QHash<QByteArray, std::shared_ptr<Client>> clients;
    RefusedConditions refused;
    State(CredentialLookup lookup, ReadinessCheck check)
        : credentials(std::move(lookup)), readiness(std::move(check)), runtime(S3SdkContext::acquire()) {}
    std::shared_ptr<Client> client(const Destination& destination) {
        const auto credential = credentials(destination.profileId, destination.credentialReference);
        if (!credential) return {};
        // What the SDK is handed: the endpoint as classified (lowercase scheme and host; the SDK
        // matches the scheme case-sensitively) and the effective Region. Cloudflare R2 has no
        // regions and signs with auto; a saved dashboard location such as "Western North
        // America (WNAM)", or none, would otherwise make the SDK refuse every request (#1675).
        // Receipts, History and object locks keep the saved settings.
        // Only the scheme and host are lowercased; the rest goes to the SDK exactly as saved, so a
        // path an earlier version accepted is encoded once, by the SDK, as before.
        auto effective = destination.settings;
        auto endpointText = effective["endpoint"].toString();
        if (const auto schemeEnd = endpointText.indexOf(QLatin1String("://")); schemeEnd > 0) {
            const auto pathStart = endpointText.indexOf('/', schemeEnd + 3);
            const auto authorityEnd = pathStart < 0 ? endpointText.size() : pathStart;
            endpointText = endpointText.left(authorityEnd).toLower() + endpointText.mid(authorityEnd);
        }
        effective["endpoint"] = endpointText;
        const QUrl endpointUrl(endpointText);
        if (s3CloudflareR2Endpoint(effective["endpoint"].toString())) effective["region"] = QStringLiteral("auto");
        const auto key = QJsonDocument(effective).toJson(QJsonDocument::Compact) + QByteArray::number(credential->generation);
        if (clients.contains(key)) return clients[key];
        // Validation and credential lookup above are Qt-only. Initialize before
        // client configuration touches SDK endpoint, crypto and HTTP globals.
        SdkRuntime::ensureInitialized();
        Aws::S3::S3ClientConfiguration config(false, "legacy", true);
        config.region = aws(effective["region"].toString());
        config.endpointOverride = aws(effective["endpoint"].toString());
        config.scheme = endpointUrl.scheme() == "http" ? Aws::Http::Scheme::HTTP : Aws::Http::Scheme::HTTPS;
        config.verifySSL = true;
        // A signed request never follows a redirect to another host unless the endpoint is AWS (#1699).
        if (!s3FollowsRedirects(destination.settings)) config.followRedirects = Aws::Client::FollowRedirectsPolicy::NEVER;
        useHostCaFile(config);
        config.connectTimeoutMs = destination.settings["connectTimeoutMs"].toInt();
        config.httpRequestTimeoutMs = destination.settings["requestTimeoutMs"].toInt();
        config.requestTimeoutMs = destination.settings["lowSpeedTimeSeconds"].toInt() * 1000L;
        config.lowSpeedLimit = destination.settings["lowSpeedBytesPerSecond"].toInt();
        // A multipart upload sends up to four parts at once (#174); other calls use one.
        config.maxConnections = s3MaximumPartLanes;
        config.retryStrategy = Aws::MakeShared<UnsentRetryStrategy>("putgd");
        config.executor = Aws::MakeShared<Aws::Utils::Threading::PooledThreadExecutor>("putgd", 1);
        config.useVirtualAddressing = s3VirtualAddressing(effective);
        config.disableS3ExpressAuth = true;
        config.disableMultiRegionAccessPoints = true;
        config.payloadSigningPolicy = Aws::Client::AWSAuthV4Signer::PayloadSigningPolicy::Always;
        config.checksumConfig.requestChecksumCalculation = Aws::Client::RequestChecksumCalculation::WHEN_REQUIRED;
        auto value = std::make_shared<Client>(Aws::Auth::AWSCredentials(aws(credential->accessKey), aws(credential->secretKey), aws(credential->sessionToken)), nullptr, config);
        if (clients.size() >= 8) clients.erase(clients.begin());
        clients.insert(key, value);
        return value;
    }
};
NetworkS3Driver::NetworkS3Driver(CredentialLookup lookup, ReadinessCheck readiness)
    : state_(std::make_unique<State>(std::move(lookup), std::move(readiness))) {}
NetworkS3Driver::~NetworkS3Driver() = default;
void NetworkS3Driver::checkName(const Destination& destination, const QString& candidate, std::function<void(NameCheck)> reply, std::shared_ptr<std::atomic_bool> cancellation) {
    if (auto error = state_->readiness(destination)) {
        reply({"inconclusive", {}, {}, error});
        return;
    }
    auto client = state_->client(destination);
    if (!client) {
        reply({"inconclusive", {}, {}, accessError()});
        return;
    }
    if (!s3KeyAddressable(destination.settings["objectPrefix"].toString())) {
        reply({"inconclusive", {}, {}, prefixError()});
        return;
    }
    const auto key = objectKey(destination, candidate);
    if (key.toUtf8().size() > 1024 || key.contains(QChar(0))) {
        reply({"inconclusive", {}, {}, {"s3_key_invalid", "The object key exceeds S3's 1 KB limit or contains a null character. Use a shorter file name or Folder in bucket.", {}}});
        return;
    }
    QElapsedTimer requestTimer;
    requestTimer.start();
    if (stopped(cancellation)) { reply({"inconclusive", {}, {}, cancelled()}); return; }
    const auto outcome = head(*client, destination, key, {}, cancellation);
    if (stopped(cancellation)) { reply({"inconclusive", {}, {}, cancelled()}); return; }
    QJsonObject reference{{"schemaVersion", 1}, {"key", key}};
    if (!outcome.IsSuccess()) {
        if (absent(outcome.GetError())) {
            reply({"absent", reference, {}, {}});
            return;
        }
        reply({"inconclusive", {}, {}, withNameCharactersHint(wireError(outcome.GetError(), S3Stage::NameHead, requestTimer.elapsed()), key)});
    } else {
        reference["versionId"] = qt(outcome.GetResult().GetVersionId());
        reply({"present", reference, qt(outcome.GetResult().GetETag()), {}});
    }
}
void NetworkS3Driver::stat(const StorageReceipt& expected, std::function<void(StatResult)> reply) {
    if (auto error = state_->readiness(expected.destination)) {
        reply({"unknown", {}, error});
        return;
    }
    auto client = state_->client(expected.destination);
    if (!client) {
        reply({"unknown", {}, accessError()});
        return;
    }
    bool versionlessKey = false;
    reply(checkedStat(*client, expected, versionlessKey));
}
void NetworkS3Driver::refreshLink(const StorageReceipt& expected,std::function<void(StatResult)> reply) {
    if (auto error = state_->readiness(expected.destination)) {
        reply({"unknown", {}, error});
        return;
    }
    auto client = state_->client(expected.destination);
    if (!client) {
        reply({"unknown", {}, accessError()});
        return;
    }
    // The check that found the object also settled whether the key holds one object; the
    // link reuses it instead of asking for the bucket's versioning again.
    bool versionlessKey = false;
    auto found = checkedStat(*client, expected, versionlessKey);
    if (found.status == "own") signLink(*client, found.receipt, versionlessKey);
    reply(found);
}
void NetworkS3Driver::reconcile(const UploadRequest& request, std::function<void(StatResult)> reply) {
    if (auto error = state_->readiness(request.destination)) {
        reply({"unknown", {}, error});
        return;
    }
    // A retry of an unknown upload reconciles first; the saved folder is the setting to fix.
    if (!s3KeyAddressable(request.destination.settings["objectPrefix"].toString())) {
        reply({"unknown", {}, prefixError()});
        return;
    }
    // The first receipt of an upload names the key it is stored under, even when the
    // journal from before #1582 holds the key as typed.
    const auto expected = receipt(request.destination, s3StoredKey(request.objectReference["key"].toString()), request.publicationId,
                                  request.artifact.sha256, request.artifact.bytes, {}, {});
    auto client = state_->client(request.destination);
    if (!client) {
        reply({"unknown", {}, accessError()});
        return;
    }
    auto found = inspect(*client, expected, true);
    if (found.status == "own") signLink(*client, found.receipt);
    reply(found);
}
void NetworkS3Driver::upload(const UploadRequest& request, std::function<void(UploadResult)> reply) { upload(request, std::move(reply), false); }
void NetworkS3Driver::upload(const UploadRequest& request, std::function<void(UploadResult)> reply, bool synthetic) {
    const int attempts = synthetic ? 1 : 3;
    reply = [this, destination=request.destination, completion=std::move(reply)](UploadResult result) {
        if (result.status == "uploaded") {
            if (auto client = state_->client(destination)) signLink(*client, result.receipt);
        }
        completion(std::move(result));
    };
    auto report = [&](const QString& phase, qint64 transferred) {
        // Informational callbacks cannot affect the publication result. Curl's
        // data-sent handler counts request-body bytes read, not HTTP framing or
        // acknowledgement by the remote service.
        if (request.progress) {
            try { request.progress({phase, transferred, request.artifact.bytes}); }
            catch (...) {}
        }
    };
    report("preparing", 0);
    if (auto error = state_->readiness(request.destination)) {
        reply({"failed", {}, error});
        return;
    }
    if (stopped(request.cancellation)) {
        reply({"failed", {}, cancelled()});
        return;
    }
    // A retry with a saved key skips checkName; the saved folder is still the setting to fix.
    if (!s3KeyAddressable(request.destination.settings["objectPrefix"].toString())) {
        reply({"failed", {}, prefixError()});
        return;
    }
    const auto recorded = request.objectReference["key"].toString();
    if (!s3KeyAddressable(recorded)) {
        reply({"failed", {}, unaddressableKey()});
        return;
    }
    // A journal made before #1582 may hold the key as typed: it names the same stored key,
    // and the receipt records the key the object is stored under.
    const auto key = s3StoredKey(recorded);
    if (key != objectKey(request.destination, request.candidate) || key.toUtf8().size() > 1024 ||
        (request.condition != "absent" && (request.condition != "match" || request.concurrencyToken.isEmpty()))) {
        reply({"failed", {}, {"s3_precondition_invalid", "Persist an exact object key and write precondition before upload", {}}});
        return;
    }
    // #1601: one hint for every failure of this upload, single request or multipart.
    reply = [key, deliver = std::move(reply)](UploadResult result) {
        if (result.error) result.error = withNameCharactersHint(result.error, key);
        deliver(std::move(result));
    };
    QFile source(request.artifact.path);
    if (!source.open(QIODevice::ReadOnly) || source.size() != request.artifact.bytes) {
        reply({"failed", {}, {"artifact_invalid", "The temporary file for this upload is missing, so the upload didn't start. Capture or select the file again.", {}}});
        return;
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&source) || QString::fromLatin1(hash.result().toHex()) != request.artifact.sha256) {
        reply({"failed", {}, {"artifact_invalid", "The temporary file changed before it could be uploaded, so the upload didn't start. Capture or select the file again.", {}}});
        return;
    }
    source.close();
    auto client = state_->client(request.destination);
    if (!client) {
        reply({"failed", {}, accessError()});
        return;
    }
    if (!request.resume.isEmpty()) {
        reply(multipartUpload(*client, request, key, report, state_->refused));
        return;
    }
    const auto expected = receipt(request.destination, key, request.publicationId, request.artifact.sha256, request.artifact.bytes, {}, {});
    // Whether an attempt that may have published was sent: one whose whole body went to the
    // transport and whose reply never proved a result.
    bool uncertain = false;
    // Cleared once the service refused the condition (#2398): put.gd then checks it itself, with
    // a HEAD right before each attempt.
    const char* header = request.condition == "absent" ? "If-None-Match" : "If-Match";
    bool conditional = !state_->refused.has(request.destination, RefusedConditions::Put, header);
    Error last;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (stopped(request.cancellation)) {
            reply({uncertain ? "unknown" : "failed", {}, cancelled()});
            return;
        }
        if (!conditional) {
            const auto check = checkCondition(*client, expected, request.condition, request.concurrencyToken);
            if (check.kind == ConditionCheck::Own) {
                reply({"uploaded", check.receipt, {}});
                return;
            }
            if (check.kind == ConditionCheck::Unknown) {
                reply({uncertain ? "unknown" : "failed", {}, check.error});
                return;
            }
            if (check.kind == ConditionCheck::Changed) {
                reply({uncertain ? "unknown" : "collision", {}, {"precondition_changed", "Another object now exists at this file's key.", {}}});
                return;
            }
            if (stopped(request.cancellation)) {
                reply({uncertain ? "unknown" : "failed", {}, cancelled()});
                return;
            }
        }
        Aws::S3::Model::PutObjectRequest put;
        put.SetBucket(aws(request.destination.settings["bucket"].toString()));
        put.SetKey(aws(key));
        put.SetContentLength(request.artifact.bytes);
        put.SetContentType(aws(request.artifact.mime));
        put.SetStorageClass(Aws::S3::Model::StorageClassMapper::GetStorageClassForName(aws(request.destination.settings["storageClass"].toString())));
        if (request.destination.settings.value("linkMode") != "presigned" && request.destination.settings["aclMode"] == "public-read") put.SetACL(Aws::S3::Model::ObjectCannedACL::public_read);
        if (conditional && request.condition == "absent") put.SetIfNoneMatch("*");
        else if (conditional) put.SetIfMatch(aws(request.concurrencyToken));
        put.AddMetadata("putgd-publication", aws(request.publicationId));
        put.AddMetadata("putgd-sha256", aws(request.artifact.sha256));
        auto stream = Aws::MakeShared<Aws::FStream>("putgd-artifact", request.artifact.path.toStdString().c_str(), std::ios::in | std::ios::binary);
        if (!stream->is_open()) {
            reply({"failed", {}, {"artifact_invalid", "The temporary file for this upload is missing, so the upload didn't start. Capture or select the file again.", {}}});
            return;
        }
        put.SetBody(stream);
        qint64 transferred = 0;
        // Set once the transport has read the last byte of the file in this attempt, and
        // kept through a redirect's rewind. Until then S3 holds less than the length the
        // request names, which it never stores.
        bool wholeBodyRead = request.artifact.bytes == 0;
        report("uploading", transferred);
        // A request that sends a file runs while its bytes move (#1758), so Cancel cuts it
        // instead of waiting for the transfer, as it cuts a part (#203).
        // Whether Cancel cut this attempt: the SDK also asks after curl returns, so a cut can
        // follow a reply's status. A Cancel that only comes later leaves the reply standing.
        bool cut = false;
        if (request.cancellation)
            put.SetContinueRequestHandler([&](const Aws::Http::HttpRequest*) {
                if (!stopped(request.cancellation)) return true;
                cut = true;
                return false;
            });
        // A new signed SDK request or our bounded outer retry sends the body
        // afresh. Keep each attempt's total equal to the retained artifact.
        put.SetRequestSignedHandler([&](const Aws::Http::HttpRequest&) {
            transferred = 0;
            report("uploading", transferred);
        });
        put.SetDataSentEventHandler([&](const Aws::Http::HttpRequest*, long long amount) {
            if (amount <= 0) return;
            // Curl can rewind this seekable body on a redirect without signing
            // a new request. Query the buffer position rather than accumulating
            // retransmissions; pubseekoff also works after a short EOF read sets
            // the stream's failbit, when tellg() would incorrectly return -1.
            const auto position = stream->rdbuf()->pubseekoff(0, std::ios::cur, std::ios::in);
            if (position < 0 || position > request.artifact.bytes) return;
            transferred = qint64(position);
            if (transferred == request.artifact.bytes) wholeBodyRead = true;
            report("uploading", transferred);
        });
        QElapsedTimer requestTimer;
        requestTimer.start();
        std::optional<SdkRuntime::SingleSendScope> once;
        if (synthetic) once.emplace();
        const auto outcome = client->PutObject(put);
        once.reset();
        report("finalizing", transferred);
        if (outcome.IsSuccess()) {
            if (!conditional) state_->refused.add(request.destination, RefusedConditions::Put, header);
            reply({"uploaded", receipt(request.destination, key, request.publicationId, request.artifact.sha256, request.artifact.bytes,
                                         qt(outcome.GetResult().GetETag()), qt(outcome.GetResult().GetVersionId())), {}});
                                         return;
        }
        const auto error = wireError(outcome.GetError(), S3Stage::UploadPut, requestTimer.elapsed());
        // #2398: the service refused the condition, so this attempt stored nothing. The next
        // attempt checks the key and sends the same request without it.
        if (conditional && !cut && conditionRefused(outcome.GetError())) {
            // A whole body that went out may have been resent by libcurl after an earlier send
            // published it: from here on that attempt counts as one that might have published.
            uncertain = uncertain || wholeBodyRead;
            conditional = false;
            --attempt;
            continue;
        }
        const bool conflict = int(outcome.GetError().GetResponseCode()) == 412 || int(outcome.GetError().GetResponseCode()) == 409;
        // A 408 doesn't prove the service refused the synthetic file (#1690). A request cut on
        // Cancel proves nothing either, even with the status of a reply that arrived first.
        const bool unclear = ambiguous(outcome.GetError()) || (synthetic && int(outcome.GetError().GetResponseCode()) == 408) || cut;
        if (!unclear && !conflict) {
            reply({uncertain ? "unknown" : "failed", {}, error});
            return;
        }
        last = error;
        // An attempt that ended before the transport read the whole file can't have stored
        // it, so with no earlier uncertain attempt there is nothing to check (#1758). A cut
        // on Cancel ends at the top of the loop.
        if (unclear && !wholeBodyRead && !uncertain) continue;
        uncertain = uncertain || (unclear && wholeBodyRead);
        auto found = inspect(*client, expected, true);
        if (found.status == "own") {
            reply({"uploaded", found.receipt, {}});
            return;
        }
        if (found.status == "foreign") {
            reply({uncertain ? "unknown" : "collision", {}, error});
            return;
        }
        if (found.status != "missing") {
            reply({"unknown", {}, error});
            return;
        }
        if (conflict) {
            reply({uncertain ? "unknown" : "collision", {}, error});
            return;
        }
    }
    // Every attempt ended without a reply. Say why, with the last attempt's diagnostics.
    if (!uncertain) {
        // None got the whole file to S3, which keeps no partial object.
        if (last.code == "s3_transport_unknown") last.code = "s3_upload_interrupted";
        last.message += " S3 never received the whole file, so nothing was stored. Select Retry upload to try again.";
        reply({"failed", {}, last});
        return;
    }
    reply({"unknown", {}, {"publication_unknown", "S3 didn't confirm the upload, and an attempt that sent the whole file may still be stored. "
                           "Nothing was at that key when put.gd checked. Select Retry upload to check again before sending. Last attempt: " + last.message, last.details}});
}
void NetworkS3Driver::remove(const DeleteRequest& request, DurableCheckpoint save, std::function<void(DeleteResult)> reply) {
    QJsonObject progress = request.progress;
    // The saved phase is read once; a phase this build does not know stops here, before any request.
    const auto saved = s3DeletePhase(progress.value("phase"));
    if ((!progress.isEmpty() && progress.value("schemaVersion") != QJsonValue(1)) || !saved ||
        (progress.contains("phase") && !progress["target"].isObject())) {
        reply({"failed", progress, {"delete_progress_unsupported", "This build of put.gd can't read the saved deletion progress, so it didn't resume the deletion.", {}}});
        return;
    }
    progress["schemaVersion"] = 1;
    auto finish = [&](const QString& status, Error error = {}) { reply({status, progress, error}); };
    auto persist = [&](S3DeletePhase phase) {
        progress["phase"] = s3DeletePhaseName(phase);
        return checkpoint(save, progress);
    };
    auto persistIntent = [&](S3DeletePhase phase) {
        // A rejected pre-effect checkpoint must not masquerade as a sent DELETE.
        auto proposed = progress;
        proposed["phase"] = s3DeletePhaseName(phase);
        auto error = checkpoint(save, proposed);
        if (!error) progress = std::move(proposed);
        return error;
    };
    if (!SdkRuntime::safeDeleteTransport()) {
        finish("failed", {"unsupported_capability", "This build of put.gd doesn't support safe S3 deletion. Reinstall an official build of put.gd.", {}});
        return;
    }
    if (auto error = state_->readiness(request.receipt.destination)) {
        finish("failed", error);
        return;
    }
    // A journal that found a versionless bucket (see versionless()) continues unversioned.
    auto expected = progress.value("versionless").toBool() ? withoutVersion(request.receipt) : request.receipt;
    const auto& destination = expected.destination;
    const auto recorded = expected.objectReference["key"].toString();
    if (!s3KeyAddressable(recorded)) {
        finish("failed", unaddressableKey());
        return;
    }
    // A receipt made before #1582 may hold the key as typed; requests name the stored key.
    const auto key = s3StoredKey(recorded);
    auto version = expected.objectReference["versionId"].toString();
    if (key.isEmpty() || expected.publicationId.isEmpty() || expected.concurrencyToken.isEmpty() ||
        expected.objectReference["schemaVersion"].toInt() != 1) {
        finish("failed", {"s3_receipt_invalid", "This upload's record is missing the identity details put.gd needs to delete it safely.", {}});
        return;
    }
    const auto target = request.receipt.toJson();
    if (progress.contains("target") && progress["target"].toObject() != target) {
        finish("changed", {"delete_target_changed", "This deletion no longer matches its original file record. Start a new deletion from History.", {}});
        return;
    }
    progress["target"] = target;
    auto client = state_->client(destination);
    if (!client) {
        finish("failed", accessError());
        return;
    }
    const auto phase = *saved;
    const auto rule = s3DeleteRule(phase);
    bool immutable = !version.isEmpty() && version != "null";
    const bool objectPhase = rule.kind == S3DeleteRule::Kind::Object;
    const bool immutablePhase = rule.kind == S3DeleteRule::Kind::Marker || rule.kind == S3DeleteRule::Kind::Version;
    if ((objectPhase && immutable) || (immutablePhase && !immutable) ||
        (phase == S3DeletePhase::MarkerDone && progress.value("markerVersionId").toString().isEmpty()) ||
        (rule.kind == S3DeleteRule::Kind::Version && !progress.contains("markerVersionId") && !progress.value("noncurrent").toBool())) {
        finish("failed", {"delete_progress_unsupported", "Saved deletion progress doesn't match the file's recorded version.", {}});
        return;
    }
    if (rule.kind == S3DeleteRule::Kind::Done) {
        finish("removed");
        return;
    }
    if (rule.markerUnresolved) {
        // A marker has no publication metadata. A missing current object cannot
        // attribute its marker to this operation rather than an external delete.
        // Retain the exact intent and never issue another marker-creating DELETE.
        head(*client, destination, key);
        finish("unknown", {"delete_unknown", "S3 may have added a delete marker, but put.gd didn't receive its version ID. Check the bucket before retrying.", {}});
        return;
    }
    // An earlier attempt found a delete marker in place of the removal: the object's bytes were
    // kept as a version, whatever the current HEAD says now (#1690). Retry only reads whether
    // that version is still there, so someone can remove it in the bucket and settle the
    // deletion here (#1771). It never sends another DELETE.
    if (objectPhase && progress.value("markerVersionId").isString()) {
        Error retained{"delete_marker_created", "An earlier deletion hid the object behind a delete marker, so the file's bytes are still stored as an older version in this versioned bucket. Delete that version in the bucket, then select Retry deletion.", {}};
        const auto kept = keptVersion(*client, expected, request.cancellation);
        if (kept.kind == Hidden::Gone) {
            if (auto error = persist(S3DeletePhase::Done)) {
                finish("unknown", error);
                return;
            }
            finish("removed");
            return;
        }
        if (kept.kind == Hidden::Unknown) {
            retained.message += " Couldn't check whether that version is still stored: " + kept.error.message;
            retained.details = kept.error.details;
        }
        finish("hidden_version_retained", retained);
        return;
    }
    auto identity = inspect(*client, expected);
    const auto check = phase == S3DeletePhase::None && immutable ? versionless(*client, expected, identity) : Versionless{};
    if (check.kind == Versionless::Unknown) {
        finish("unknown", check.error);
        return;
    }
    if (check.kind == Versionless::Yes) {
        progress["versionless"] = true;
        expected = withoutVersion(expected);
        version.clear();
        immutable = false;
        identity = inspect(*client, expected);
    }
    if (identity.status == "foreign") {
        finish("changed");
        return;
    }
    if (identity.status == "unknown") {
        finish("unknown", identity.error);
        return;
    }
    if (identity.status == "missing") {
        const bool removalStarted = rule.removalSent;
        if (auto error = persist(S3DeletePhase::Done)) {
            finish("unknown", error);
            return;
        }
        finish(removalStarted ? "removed" : "missing");
        return;
    }
    if (stopped(request.cancellation)) {
        finish("failed", cancelled());
        return;
    }
    Aws::S3::Model::GetBucketVersioningRequest versioning;
    versioning.SetBucket(aws(destination.settings["bucket"].toString()));
    QElapsedTimer versioningTimer;
    versioningTimer.start();
    auto bucket = client->GetBucketVersioning(versioning);
    auto state = Aws::S3::Model::BucketVersioningStatus::NOT_SET;
    if (bucket.IsSuccess()) state = bucket.GetResult().GetStatus();
    // Cloudflare R2 refuses requests naming a version and keeps none, so on its endpoint a denied
    // check leaves nothing an unversioned delete could hide behind a marker (#1677). Anywhere
    // else, and for a recorded version, a denied check stops here (see cloudflareR2()).
    else if (!(version.isEmpty() && versioningUnreadable(bucket.GetError()) && cloudflareR2(destination) &&
               (check.refused || versionsRefused(*client, destination, key, {})))) {
        finish("unknown", wireError(bucket.GetError(), S3Stage::DeleteVersioning, versioningTimer.elapsed()));
        return;
    }
    const bool versioned = state == Aws::S3::Model::BucketVersioningStatus::Enabled || state == Aws::S3::Model::BucketVersioningStatus::Suspended;
    if (version.isEmpty() && versioned) {
        finish("unsupported_safe_removal", {"unsupported_safe_removal", "Bucket versioning was turned on after this file was uploaded, so put.gd can't safely delete it without a recorded version ID. Delete it in the bucket, or select Remove from History only… to stop tracking it.", {}});
        return;
    }
    auto erase = [&](const QString& exactVersion, const QString& etag) {
        Aws::S3::Model::DeleteObjectRequest remove;
        remove.SetBucket(aws(destination.settings["bucket"].toString()));
        remove.SetKey(aws(key));
        if (!exactVersion.isEmpty()) remove.SetVersionId(aws(exactVersion));
        if (!etag.isEmpty()) remove.SetIfMatch(aws(etag));
        struct Scope { const std::atomic_bool* previous = retryCancellation; ~Scope() { retryCancellation = previous; } } scope;
        retryCancellation = request.cancellation.get();
        return client->DeleteObject(remove);
    };
    if (immutable) {
        if (!versioned) {
            finish("unknown", {"versioning_inconclusive", "This upload recorded a version ID, but the bucket no longer reports versioning as enabled or suspended. Check the bucket before retrying.", {}});
            return;
        }
        if (!rule.markerSettled) {
            QElapsedTimer currentTimer;
            currentTimer.start();
            const auto current = head(*client, destination, key);
            if (!current.IsSuccess() && !absent(current.GetError())) {
                finish("unknown", wireError(current.GetError(), S3Stage::DeleteCurrentHead, currentTimer.elapsed()));
                return;
            }
            const bool isCurrent = current.IsSuccess() && qt(current.GetResult().GetVersionId()) == version;
            if (isCurrent) {
                if (qt(current.GetResult().GetETag()) != expected.concurrencyToken ||
                    metadata(current.GetResult(), "putgd-publication") != expected.publicationId) {
                        finish("changed");
                        return;
                    }
                if (state == Aws::S3::Model::BucketVersioningStatus::Suspended) {
                    const auto nullObject = head(*client, destination, key, "null");
                    if (nullObject.IsSuccess() || !absent(nullObject.GetError()) ||
                        nullObject.GetError().GetResponseHeaders().count("x-amz-delete-marker")) {
                        finish("unsupported_safe_removal", {"unsupported_safe_removal", "Bucket versioning is suspended, and put.gd couldn't confirm that no null version exists at this key. The file was not deleted. Check the bucket, or select Remove from History only… to stop tracking it.", {}});
                        return;
                    }
                }
                // External versioning changes are outside the object ETag guard.
                versioningTimer.restart();
                const auto rechecked = client->GetBucketVersioning(versioning);
                if (!rechecked.IsSuccess()) {
                    finish("unknown", wireError(rechecked.GetError(), S3Stage::DeleteVersioning, versioningTimer.elapsed()));
                    return;
                }
                if (rechecked.GetResult().GetStatus() != state) {
                    finish("unknown", {"versioning_changed", "Bucket versioning changed during the deletion, so put.gd stopped. Select Retry deletion to check again.", {}});
                    return;
                }
                if (stopped(request.cancellation)) {
                    finish("failed", cancelled());
                    return;
                }
                if (auto error = persistIntent(S3DeletePhase::MarkerIntent)) {
                    finish("failed", error);
                    return;
                }
                if (stopped(request.cancellation)) {
                    persist(S3DeletePhase::MarkerCancelled);
                    finish("failed", cancelled());
                    return;
                }
                QElapsedTimer markerTimer;
                markerTimer.start();
                // #2398: on a service that refuses If-Match, which adds no marker, the check above,
                // made again right before an unconditional marker, stands in for the condition.
                const bool markerConditional = !state_->refused.has(destination, RefusedConditions::Delete, "If-Match");
                std::optional<Aws::S3::Model::DeleteObjectOutcome> marked;
                if (markerConditional) {
                    marked = erase({}, expected.concurrencyToken);
                    if (!marked->IsSuccess() && conditionRefused(marked->GetError())) {
                        marked.reset();
                    }
                }
                if (!marked) {
                    if (stopped(request.cancellation)) {
                        persist(S3DeletePhase::MarkerCancelled);
                        finish("failed", cancelled());
                        return;
                    }
                    const auto again = head(*client, destination, key);
                    if (!again.IsSuccess() && !absent(again.GetError())) {
                        if (auto error = persist(S3DeletePhase::MarkerFailed)) {
                            finish("unknown", error);
                            return;
                        }
                        finish("failed", wireError(again.GetError(), S3Stage::DeleteCurrentHead, markerTimer.elapsed()));
                        return;
                    }
                    if (!again.IsSuccess() || again.GetResult().GetDeleteMarker() || qt(again.GetResult().GetVersionId()) != version ||
                        qt(again.GetResult().GetETag()) != expected.concurrencyToken ||
                        again.GetResult().GetContentLength() != qint64(expected.objectReference["bytes"].toDouble()) ||
                        metadata(again.GetResult(), "putgd-publication") != expected.publicationId) {
                        if (auto error = persist(S3DeletePhase::MarkerFailed)) {
                            finish("unknown", error);
                            return;
                        }
                        finish("changed");
                        return;
                    }
                    if (stopped(request.cancellation)) {
                        persist(S3DeletePhase::MarkerCancelled);
                        finish("failed", cancelled());
                        return;
                    }
                    markerTimer.restart();
                    marked = erase({}, {});
                    if (marked->IsSuccess()) state_->refused.add(destination, RefusedConditions::Delete, "If-Match");
                }
                const auto markerElapsedMs = markerTimer.elapsed();
                if (!marked->IsSuccess()) {
                    const bool unknown = deleteAmbiguous(marked->GetError());
                    // Cancelled while it couldn't connect: no marker was asked for.
                    if (!unknown && neverConnected(marked->GetError()) && stopped(request.cancellation)) {
                        persist(S3DeletePhase::MarkerCancelled);
                        finish("failed", cancelled());
                        return;
                    }
                    if (auto error = persist(unknown ? S3DeletePhase::MarkerUnknown : S3DeletePhase::MarkerFailed)) {
                        finish("unknown", error);
                        return;
                    }
                    finish(unknown ? "unknown" : (int(marked->GetError().GetResponseCode()) == 412 || int(marked->GetError().GetResponseCode()) == 409 ? "changed" : "failed"), wireError(marked->GetError(), S3Stage::DeleteMarker, markerElapsedMs));
                    return;
                }
                if (!marked->GetResult().GetDeleteMarker() || qt(marked->GetResult().GetVersionId()).isEmpty()) {
                    persist(S3DeletePhase::MarkerUnknown);
                    finish("unknown", {"delete_unknown", "S3 didn't return a delete marker version ID, so put.gd couldn't confirm the deletion. Check the bucket before retrying.", {}});
                    return;
                }
                progress["markerVersionId"] = qt(marked->GetResult().GetVersionId());
                if (auto error = persist(S3DeletePhase::MarkerDone)) {
                    finish("hidden_version_retained", error);
                    return;
                }
            } else {
                progress["noncurrent"] = true;
                if (auto error = persist(S3DeletePhase::VersionReady)) {
                    finish("failed", error);
                    return;
                }
            }
        }
        // Verify the exact immutable version again; never adopt a replacement.
        identity = inspect(*client, expected);
        if (identity.status != "own") {
            finish(identity.status == "missing" ? "removed" : (identity.status == "foreign" ? "changed" : "unknown"), identity.error);
            return;
        }
        if (stopped(request.cancellation)) {
            finish(progress.contains("markerVersionId") ? "hidden_version_retained" : "failed", cancelled());
            return;
        }
        if (auto error = persistIntent(S3DeletePhase::VersionIntent)) {
            finish(progress.contains("markerVersionId") ? "hidden_version_retained" : "failed", error);
            return;
        }
        if (stopped(request.cancellation)) {
            persist(S3DeletePhase::VersionCancelled);
            finish(progress.contains("markerVersionId") ? "hidden_version_retained" : "failed", cancelled());
            return;
        }
        QElapsedTimer removeTimer;
        removeTimer.start();
        const auto removed = erase(version, {});
        const auto removeElapsedMs = removeTimer.elapsed();
        if (!removed.IsSuccess()) {
            const bool unknown = deleteAmbiguous(removed.GetError());
            if (!unknown && neverConnected(removed.GetError()) && stopped(request.cancellation)) {
                persist(S3DeletePhase::VersionCancelled);
                finish(progress.contains("markerVersionId") ? "hidden_version_retained" : "failed", cancelled());
                return;
            }
            persist(unknown ? S3DeletePhase::VersionUnknown : S3DeletePhase::VersionFailed);
            // A lost reply may have removed the version: unknown, with the marker and the
            // version intent journaled for Retry. A refusal leaves the version hidden.
            finish(unknown ? "unknown" : (progress.contains("markerVersionId") ? "hidden_version_retained" : "failed"), wireError(removed.GetError(), S3Stage::DeleteVersion, removeElapsedMs));
            return;
        }
    } else {
        // Unversioned delete rechecks the recorded identity and original ETag.
        identity = inspect(*client, expected, true);
        if (identity.status != "own") {
            finish(identity.status == "foreign" ? "changed" : "unknown", identity.error);
            return;
        }
        if (stopped(request.cancellation)) {
            finish("failed", cancelled());
            return;
        }
        if (auto error = persistIntent(S3DeletePhase::ObjectIntent)) {
            finish("failed", error);
            return;
        }
        if (stopped(request.cancellation)) {
            persist(S3DeletePhase::ObjectCancelled);
            finish("failed", cancelled());
            return;
        }
        QElapsedTimer removeTimer;
        removeTimer.start();
        // #2398: on a service that refuses If-Match, which deletes nothing, the identity check,
        // made again right before an unconditional delete, stands in for the condition.
        std::optional<Aws::S3::Model::DeleteObjectOutcome> removed;
        if (!state_->refused.has(destination, RefusedConditions::Delete, "If-Match")) {
            removed = erase(version, expected.concurrencyToken);
            if (!removed->IsSuccess() && conditionRefused(removed->GetError())) {
                removed.reset();
            }
        }
        if (!removed) {
            if (stopped(request.cancellation)) {
                persist(S3DeletePhase::ObjectCancelled);
                finish("failed", cancelled());
                return;
            }
            identity = inspect(*client, expected, true);
            if (identity.status != "own") {
                if (auto error = persist(S3DeletePhase::ObjectFailed)) {
                    finish("unknown", error);
                    return;
                }
                finish(identity.status == "unknown" ? "failed" : "changed", identity.error);
                return;
            }
            if (stopped(request.cancellation)) {
                persist(S3DeletePhase::ObjectCancelled);
                finish("failed", cancelled());
                return;
            }
            removeTimer.restart();
            removed = erase(version, {});
            if (removed->IsSuccess()) state_->refused.add(destination, RefusedConditions::Delete, "If-Match");
        }
        const auto removeElapsedMs = removeTimer.elapsed();
        if (!removed->IsSuccess()) {
            const bool unknown = deleteAmbiguous(removed->GetError());
            if (!unknown && neverConnected(removed->GetError()) && stopped(request.cancellation)) {
                persist(S3DeletePhase::ObjectCancelled);
                finish("failed", cancelled());
                return;
            }
            persist(unknown ? S3DeletePhase::ObjectUnknown : S3DeletePhase::ObjectFailed);
            finish(unknown ? "unknown" : (int(removed->GetError().GetResponseCode()) == 412 || int(removed->GetError().GetResponseCode()) == 409 ? "changed" : "failed"), wireError(removed->GetError(), S3Stage::DeleteObject, removeElapsedMs));
            return;
        }
        // A delete marker in reply means the bucket keeps versions after all: the object is hidden
        // and its bytes stay behind the marker, so the removal is not complete (#1690). The one
        // exception: deleting a receipt's "null" version in a bucket with versioning suspended can
        // be answered with a "null" marker, and the null version itself is gone.
        const auto markerVersion = qt(removed->GetResult().GetVersionId());
        if (removed->GetResult().GetDeleteMarker() && !(markerVersion == "null" && version == "null")) {
            progress["markerVersionId"] = markerVersion;
            Error retained{"delete_marker_created", "S3 hid the object behind a delete marker instead of deleting it, so the file's bytes are still stored as an older version in this versioned bucket. Delete that version in the bucket, then select Retry deletion.", {}};
            if (auto error = persist(S3DeletePhase::ObjectFailed))
                retained.message += " Couldn't save the delete marker's version ID.";
            finish("hidden_version_retained", retained);
            return;
        }
    }
    if (auto error = persist(S3DeletePhase::Done)) {
        finish("unknown", error);
        return;
    }
    finish("removed");
}
void NetworkS3Driver::abandon(const Destination& destination, const QJsonObject& journal, std::function<void(Error)> reply) {
    const auto uploadId = journal["uploadId"].toString(), recorded = journal["key"].toString();
    // A journal made before #1582 may hold the key as typed; it names the stored key.
    const auto key = s3StoredKey(recorded);
    if (uploadId.isEmpty()) {
        reply({});
        return;
    }
    if (auto error = state_->readiness(destination)) {
        reply(error);
        return;
    }
    if (key.isEmpty() || recorded.toUtf8().size() > 1024 || !s3KeyAddressable(recorded) || !key.startsWith(objectKey(destination, {}))) {
        reply({"s3_multipart_invalid", "The saved multipart upload does not belong to this destination", {}});
        return;
    }
    auto client = state_->client(destination);
    if (!client) {
        reply(accessError());
        return;
    }
    reply(abortMultipart(*client, aws(destination.settings["bucket"].toString()), key, uploadId));
}
void NetworkS3Driver::testDestination(const Destination& destination, DurableCheckpoint save, std::function<void(QJsonObject, Error)> reply) {
    // Its synthetic writes are sent once only through the transport that can refuse libcurl's own
    // resend (#1690), as its cleanup needs: without it the test sends nothing at all.
    if (!SdkRuntime::safeDeleteTransport()) {
        // Nothing reached the destination: the last check stands (#1692).
        reply({}, {"unsupported_capability", "This build of put.gd doesn't support safe S3 deletion. Reinstall an official build of put.gd.", {{"notAttempted", true}}});
        return;
    }
    // The explicit setup caller owns this asynchronous operation. No captured input.
    auto temporary = std::make_shared<QTemporaryDir>();
    const QByteArray bytes("put.gd synthetic destination test\n");
    const QString identity = QUuid::createUuid().toString(QUuid::WithoutBraces);
    Artifact artifact;
    artifact.path = temporary->filePath("synthetic.txt");
    artifact.bytes = bytes.size();
    artifact.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    artifact.mime = "text/plain";
    QFile file(artifact.path);
    if (!temporary->isValid() || !file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) {
        reply({}, {"synthetic_artifact_failed", "Couldn't create a temporary test file. Check free disk space and permissions in your temp folder.", {}});
        return;
    }
    file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    file.close();
    const auto name = "putgd-test-" + identity + ".txt";
    checkName(destination, name, [this, destination, name, artifact, identity, temporary, bytes, save, reply](NameCheck checked) {
        if (checked.status != "absent" || checked.error) {
            reply({}, checked.error ? checked.error : Error{"synthetic_collision", "Couldn't reserve a temporary test file name. Try running Test upload and link again.", {}});
            return;
        }
        UploadRequest request{destination, artifact, name, identity, "absent", checked.objectReference, {}, {}};
        const QJsonObject intent{{"schemaVersion", 1}, {"phase", "synthetic_upload_intent"},
                                 {"destination", destination.toJson()}, {"objectReference", checked.objectReference},
                                 {"publicationId", identity}, {"sha256", artifact.sha256}, {"bytes", double(artifact.bytes)}};
        // The setup caller must durably journal the synthetic target too.
        const auto error = checkpoint(save, intent);
        if (error) {
            reply({}, error);
            return;
        }
        upload(request, [this, temporary, bytes, save, reply](UploadResult uploaded) {
            if (uploaded.status != "uploaded") {
                reply({{"uploadStatus", uploaded.status}}, uploaded.error);
                return;
            }
            // An expiring link's query holds the access key ID and a working signature (#1680).
            // The test opens it only here; the journal, the result and cleanup keep the link
            // without its query, and cleanup needs only the key and the object's identity.
            auto recorded = uploaded.receipt;
            QUrl link(recorded.directUrl);
            link.setQuery(QString());
            recorded.directUrl = link.toString(QUrl::FullyEncoded);
            const QJsonObject confirmed{{"schemaVersion", 1}, {"phase", "synthetic_uploaded"}, {"receipt", recorded.toJson()}};
            if (auto error = checkpoint(save, confirmed)) {
                reply({{"uploadStatus", "uploaded"}, {"receipt", recorded.toJson()}}, error);
                return;
            }
            const bool signedReachable = publicFixtureMatches(uploaded.receipt, bytes);
            const bool presigned=uploaded.receipt.destination.settings.value("linkMode")=="presigned";
            bool unsignedDenied=true;
            if(presigned){auto unsignedReceipt=uploaded.receipt;auto settings=unsignedReceipt.destination.settings;settings["publicUrlBase"]=QJsonValue::Null;
                unsignedReceipt.directUrl=publicObjectUrl(settings,unsignedReceipt.objectReference["key"].toString());
                int status=0;bool authorizationRequired=false;publicFixtureMatches(unsignedReceipt,bytes,&status,&authorizationRequired);unsignedDenied=status==401||status==403||authorizationRequired;}
            const bool reachable=signedReachable&&unsignedDenied;
            QJsonObject result{{"uploadStatus", "uploaded"}, {"publicReachable", reachable}, {"receipt", recorded.toJson()}};
            if(presigned){result["presignedReachable"]=signedReachable;result["unsignedDenied"]=unsignedDenied;}
            DeleteRequest removeRequest{QUuid::createUuid().toString(QUuid::WithoutBraces), recorded, {}, {}};
            remove(removeRequest, save, [this, destination = recorded.destination, save, result, reachable, reply](DeleteResult removed) mutable {
                result["cleanupStatus"] = removed.status;
                result["cleanupProgress"] = removed.progress;
                Error multipart;
                if (auto client = state_->client(destination)) result["multipart"] = multipartProbe(*client, destination, save, multipart);
                else multipart = accessError();
                if (reachable && !removed.error && multipart) {
                    // Small uploads work; say what larger (multipart) uploads lose.
                    const auto stage = s3Stage(result["multipart"].toObject()["stage"]);
                    const auto abort = result["multipart"].toObject()["abort"].toString();
                    QString message = multipart.message;
                    if (stage == S3Stage::UploadListParts && multipart.details["httpStatus"].toInt() == 403)
                        message = ByteSize::labels("Uploads work, but S3 denied s3:ListMultipartUploadParts. Files over 64 MiB still upload in parts, but an interrupted upload sends every part again instead of resuming. Grant s3:ListMultipartUploadParts in IAM and the bucket policy.");
                    else if (stage == S3Stage::UploadAbort && multipart.details["httpStatus"].toInt() == 403)
                        message = ByteSize::labels("Uploads work, but S3 denied s3:AbortMultipartUpload. A cancelled or failed upload of a file over 64 MiB can leave incomplete parts that keep using storage. Grant s3:AbortMultipartUpload, or add a bucket lifecycle rule that aborts incomplete multipart uploads.");
                    else if (stage == S3Stage::UploadCreate && multipart.details["httpStatus"].toInt() == 403)
                        message = ByteSize::labels("Uploads work, but S3 denied starting a multipart upload, which files over 64 MiB use. Check s3:PutObject in IAM and the bucket policy, and s3:PutObjectAcl when requesting public read.");
                    if (abort != "aborted" && abort != "")
                        message += " Couldn't clean up the test multipart upload. Check the bucket for incomplete multipart uploads.";
                    reply(result, {"s3_multipart_permission", message, multipart.details});
                    return;
                }
                if (reachable) {
                    // The test file is uploaded by now: unless the delete is confirmed, it may still be there.
                    auto error = removed.error;
                    if (error) error.message = "The test upload and link worked, but put.gd couldn't confirm the test file was deleted: " + error.message + " Check the bucket for the test file before testing again.";
                    reply(result, error);
                    return;
                }
                Error error{"public_url_unreachable", destination.settings.value("linkMode")=="presigned"?"The test upload worked, but expiring link access didn't work as expected. The signed URL must work and unsigned access must be denied. Check the bucket policy and Endpoint.":"The test upload worked, but the public link didn't return the test file. Check Link domain and the bucket's public-read policy or ACL settings.", {}};
                if (removed.error) error.message += " Cleanup also failed: " + removed.error.message;
                else if (removed.status != "removed" && removed.status != "missing") error.message += " Couldn't confirm the test file was deleted. Check the bucket for the test file before testing again.";
                reply(result, error);
            });
        }, true);
    });
}
}
