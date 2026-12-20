#pragma once
#include "core/Shorteners.h"
#include <atomic>
namespace putgd::shorteners {
Result runRequest(const QJsonObject&, const QString& token, const QString& target, const std::atomic_bool& cancelled, bool clipboard = false, const QString& deletionId = {});
}
