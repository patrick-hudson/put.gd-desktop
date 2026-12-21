#pragma once
#include "core/Error.h"
#include "putgd/strings/core.h"

namespace putgd {
// Keep the normal Error.message for clients and inspectors. History can show just
// the reason beside a recovery button, even after the operation crosses a worker
// boundary or is read back from disk.
inline Error recoveryError(const QString& code, const QString& reason, const QString& nextStep,
                           QJsonObject details = {}) {
    if (nextStep.isEmpty()) return {code, reason, details};
    details["recovery"] = QJsonObject{{"reason", reason}, {"nextStep", nextStep}};
    return {code, strings::core::error::with_recovery(reason, nextStep), details};
}
}
