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
};
}
