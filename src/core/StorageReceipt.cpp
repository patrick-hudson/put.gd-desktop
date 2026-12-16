#include "StorageReceipt.h"
#include <QJsonArray>
#include "putgd/strings/core.h"
namespace putgd {
QJsonObject Destination::toJson() const {
 QJsonObject o{{"providerId",providerId},{"profileId",profileId},{"profileRevision",profileRevision},{"settings",settings},{"credentials",credentialReference}};
 if(!binding.isEmpty())o["binding"]=binding;
 return o;
}
Destination Destination::fromJson(const QJsonObject& o) {return {o["providerId"].toString(),o["profileId"].toString(),o["profileRevision"].toString(),o["settings"].toObject(),o["credentials"].toObject(),o["binding"].toObject()};}
QJsonObject StorageReceipt::toJson() const {return {{"schemaVersion",schemaVersion},{"destination",destination.toJson()},{"objectReference",objectReference},{"concurrencyToken",concurrencyToken},{"publicationId",publicationId},{"directUrl",directUrl}};}
StorageReceipt StorageReceipt::fromJson(const QJsonObject& o) {return {o["schemaVersion"].toInt(),Destination::fromJson(o["destination"].toObject()),o["objectReference"].toObject(),o["concurrencyToken"].toString(),o["publicationId"].toString(),o["directUrl"].toString()};}
Error StorageReceipt::validate() const {if(schemaVersion!=1||destination.providerId.isEmpty()||destination.profileId.isEmpty()||destination.profileRevision.isEmpty()||objectReference.isEmpty()||publicationId.isEmpty()) return {"receipt_invalid",putgd::strings::core::storage_receipt::the_destination_returned_an_incomplete(),{}}; return {};}
QJsonObject StorageReceipt::publicReference(QJsonObject reference) {
 for(const auto* key:{"deletehash","albumDeletehash"})if(reference.contains(QLatin1String(key)))reference[QLatin1String(key)]=QStringLiteral("[redacted]");
 return reference;
}
QJsonObject StorageReceipt::publicReceipt(QJsonObject receipt) {
 if(receipt.contains("objectReference"))receipt["objectReference"]=publicReference(receipt.value("objectReference").toObject());
 return receipt;
}
QJsonValue StorageReceipt::withoutDeleteKeys(const QJsonValue& value) {
 if(value.isArray()){auto array=value.toArray();for(qsizetype i=0;i<array.size();++i)array[i]=withoutDeleteKeys(array.at(i));return array;}
 if(!value.isObject())return value;
 auto object=value.toObject();
 for(auto it=object.begin();it!=object.end();++it){
  if(it.key()==QLatin1String("deletehash")||it.key()==QLatin1String("albumDeletehash")){if(it.value().isString())it.value()=QStringLiteral("[redacted]");continue;}
  if(it.value().isObject()||it.value().isArray())it.value()=withoutDeleteKeys(it.value());
 }
 return object;
}
}
