#pragma once
#include "Error.h"
namespace putgd {
struct Destination {
 QString providerId,profileId,profileRevision;
 QJsonObject settings,credentialReference;
 // Optional provider-specific non-secret binding captured when an operation accepts
 // a destination (for example an OAuth application namespace hash); omitted when empty.
 QJsonObject binding={};
 QJsonObject toJson() const;
 static Destination fromJson(const QJsonObject&);
};
struct StorageReceipt {
 int schemaVersion=1;
 Destination destination;
 QJsonObject objectReference;
 QString concurrencyToken,publicationId,directUrl;
 QJsonObject toJson() const;
 static StorageReceipt fromJson(const QJsonObject&);
 Error validate() const;
 // An objectReference as put.gd shows it outside History's own store (session replies, agents, the
 // History window): the delete keys a host returned (Imgur's deletehash and albumDeletehash), which
 // delete the upload by themselves, are replaced by "[redacted]".
 static QJsonObject publicReference(QJsonObject reference);
 // The same for a receipt's JSON.
 static QJsonObject publicReceipt(QJsonObject receipt);
 // Every such key anywhere in a document, at any depth: what each session reply goes through.
 static QJsonValue withoutDeleteKeys(const QJsonValue&);
};
}
