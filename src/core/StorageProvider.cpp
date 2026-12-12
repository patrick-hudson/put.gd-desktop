#include "StorageProvider.h"
#include "ByteSize.h"
#include <QJsonArray>
#include <cmath>
#include "putgd/strings/core.h"
namespace putgd {
namespace {
constexpr qint64 maxProgressBytes=9007199254740991LL; // Exact JSON/SDK integer range.
std::optional<qint64> progressNumber(const QJsonValue& value){
 const auto number=value.toDouble(-1);
 if(!value.isDouble()||!std::isfinite(number)||number<0||number>maxProgressBytes||std::floor(number)!=number)return {};
 return qint64(number);
}
}
bool UploadProgress::valid()const{
 return QStringList{"preparing","uploading","finalizing"}.contains(phase)
  &&(!bytesTransferred||(*bytesTransferred>=0&&*bytesTransferred<=maxProgressBytes))
  &&(!bytesTotal||(bytesTransferred&&*bytesTotal>=0&&*bytesTotal<=maxProgressBytes&&*bytesTransferred<=*bytesTotal));
}
QJsonObject UploadProgress::toJson()const{
 QJsonObject value{{"phase",phase}};if(bytesTransferred)value["bytesTransferred"]=*bytesTransferred;if(bytesTotal)value["bytesTotal"]=*bytesTotal;return value;
}
std::optional<UploadProgress> UploadProgress::fromJson(const QJsonObject& value){
 if(value.isEmpty())return {};
 for(const auto& key:value.keys())if(!QStringList{"phase","bytesTransferred","bytesTotal"}.contains(key))return {};
 UploadProgress progress;progress.phase=value["phase"].toString();
 if(value.contains("bytesTransferred")){progress.bytesTransferred=progressNumber(value["bytesTransferred"]);if(!progress.bytesTransferred)return {};}
 if(value.contains("bytesTotal")){progress.bytesTotal=progressNumber(value["bytesTotal"]);if(!progress.bytesTotal)return {};}
 return progress.valid()?std::optional<UploadProgress>(progress):std::nullopt;
}

bool shareResultMatchesReceipt(const ShareResult& result,const StorageReceipt& original) {
 return !result.receipt.validate()&&result.receipt.destination.toJson()==original.destination.toJson()
  &&result.receipt.objectReference==original.objectReference&&result.receipt.concurrencyToken==original.concurrencyToken
  &&result.receipt.publicationId==original.publicationId&&QStringList{"shared","revoked","private","changed","unknown","failed"}.contains(result.status);
}

QJsonObject ProviderCapabilities::toJson() const {
 QJsonObject value{{"conditionalCreate",conditionalCreate},{"conditionalReplace",conditionalReplace},{"conditionalDelete",conditionalDelete},{"versionAddressing",versionAddressing},{"stat",stat},{"previewDownload",previewDownload},{"delete",remove},{"urls",urls},{"maximumNameBytes",maximumNameBytes},{"maximumObjectBytes",maximumObjectBytes>0?QJsonValue(double(maximumObjectBytes)):QJsonValue(QJsonValue::Null)},{"deletionEffect",deletionEffect},{"sharing",sharing},{"privateUploads",privateUploads},{"serverNamesObjects",serverNamesObjects},{"referenceDelete",referenceDelete}};
 if(!removeUnavailable.isEmpty())value["removeUnavailable"]=removeUnavailable;
 // #2079: whether this destination type can take an encrypted page (its Test check still decides), and the two-file form.
 value["encryptedLinks"]=encryptUnavailable.isEmpty();value["encryptSplit"]=encryptSplit;if(!encryptUnavailable.isEmpty())value["encryptUnavailable"]=encryptUnavailable;
 // #2179: whether this destination type can show a put.gd page.
 value["pages"]=pageUnavailable.isEmpty();if(!pageUnavailable.isEmpty())value["pageUnavailable"]=pageUnavailable;
 // Which files it takes by name, for surfaces that check a file before offering its upload.
 if(!refusedTypes.isEmpty())value["refusedTypes"]=QJsonArray::fromStringList(refusedTypes);
 if(!acceptedTypes.isEmpty())value["acceptedTypes"]=QJsonArray::fromStringList(acceptedTypes);
 if(!typeMaximumBytes.isEmpty()){QJsonObject limits;for(auto it=typeMaximumBytes.cbegin();it!=typeMaximumBytes.cend();++it)limits[it.key()]=double(it.value());value["typeMaximumBytes"]=limits;}
 return value;
}
namespace {
QString extensionOf(const QString& fileName){
 const auto base=fileName.section('/',-1);const auto dot=base.lastIndexOf('.');
 return dot<=0||dot+1>=base.size()?QString():base.mid(dot+1).toLower();
}
bool matches(const QStringList& patterns,const QString& extension){
 for(const auto& pattern:patterns)if(pattern.endsWith('*')?(!extension.isEmpty()&&extension.startsWith(pattern.chopped(1))):extension==pattern)return true;
 return false;
}
}
qint64 ProviderCapabilities::maximumBytesFor(const QString& fileName) const {
 const auto extension=extensionOf(fileName);
 qint64 limit=maximumObjectBytes;
 for(auto it=typeMaximumBytes.cbegin();it!=typeMaximumBytes.cend();++it)
  if(it.value()>0&&matches({it.key()},extension)&&(limit<=0||it.value()<limit))limit=it.value();
 return limit;
}
QString acceptsUpTo(const QString& label,const QString& extension,qint64 limit){
 const auto amount=ByteSize::fileSummary(limit);
 if(label.isEmpty())return extension.isEmpty()?strings::core::destination_rules::unnamed_accepts(amount):strings::core::destination_rules::unnamed_accepts_type(extension,amount);
 return extension.isEmpty()?strings::core::destination_rules::accepts(label,amount):strings::core::destination_rules::accepts_type(label,extension,amount);
}
Error ProviderCapabilities::fileProblem(const QString& fileName,qint64 bytes,const QString& label) const {
 const auto extension=extensionOf(fileName);
 if(matches(refusedTypes,extension)||(!acceptedTypes.isEmpty()&&!matches(acceptedTypes,extension))){
  const auto refusal=label.isEmpty()?(extension.isEmpty()?strings::core::destination_rules::unnamed_refuses_bare():strings::core::destination_rules::unnamed_refuses_type(extension))
                                    :(extension.isEmpty()?strings::core::destination_rules::refuses_bare(label):strings::core::destination_rules::refuses_type(label,extension));
  return {"destination_type_unsupported",refusal,{{"extension",extension}}};
 }
 const auto limit=maximumBytesFor(fileName);
 if(limit>0&&bytes>limit){
  // Name the type only when its own limit is the one that applies.
  const bool typed=limit!=maximumObjectBytes;
  return {"destination_object_too_large",strings::core::destination_rules::sentences(strings::core::destination_rules::file_is(ByteSize::fileSummary(bytes)),acceptsUpTo(label,typed?extension:QString(),limit)),
          {{"bytes",double(bytes)},{"maximumObjectBytes",double(limit)}}};
 }
 return {};
}
void ProviderRegistry::add(const QString& id,std::shared_ptr<StorageProvider> p) {providers_.insert(id,std::move(p));}
std::shared_ptr<StorageProvider> ProviderRegistry::find(const QString& id) const {return providers_.value(id);}
Error ProviderRegistry::validate(const QString& id,const QJsonObject& s) const {auto p=find(id); return p?p->validateSettings(s):Error{"provider_unavailable",putgd::strings::core::storage_provider::destination_provider_isnt_available_in(),{}};}
Error ProviderRegistry::validateStored(const QString& id,const QJsonObject& s) const {auto p=find(id); return p?p->validateStoredSettings(s):Error{"provider_unavailable",putgd::strings::core::storage_provider::destination_provider_isnt_available_in(),{}};}
Error ProviderRegistry::validateCredentials(const QString& id,const QJsonObject& reference) const {auto p=find(id);return p?p->validateCredentials(reference):Error{"provider_unavailable",putgd::strings::core::storage_provider::destination_provider_isnt_available_in(),{}};}
QJsonObject ProviderRegistry::capabilities() const {QJsonObject o; for(auto it=providers_.cbegin();it!=providers_.cend();++it) o[it.key()]=it.value()->capabilities({}).toJson();return o;}
QJsonObject ProviderRegistry::diagnostics() const {QJsonObject o; for(auto it=providers_.cbegin();it!=providers_.cend();++it) o[it.key()]=it.value()->diagnostics();return o;}
}
