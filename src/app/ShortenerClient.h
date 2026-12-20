#pragma once
#include "core/Shorteners.h"
#include <atomic>
#include <memory>

namespace putgd {
class CredentialStore;
namespace shorteners {
QString key(const QJsonObject& definition, const CredentialStore& store);
// Worker thread only. An empty target is a read-only connection test.
Result request(const QJsonObject& definition, const QString& token, const QString& target,
               const std::shared_ptr<std::atomic_bool>& cancelled, bool clipboard = false, const QString& deletionId = {});
}
}
