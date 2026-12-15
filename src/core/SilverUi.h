#pragma once

#include <QByteArray>
#include <QProcessEnvironment>

namespace putgd::silverui {
inline constexpr bool defaultEnabled = true;

inline bool resolve(bool saved, const QByteArray& overrideValue) {
    if (overrideValue == "0") return false;
    if (overrideValue == "1") return true;
    return saved;
}

// Only the resident reads the validated preference, once before starting
// workers. A UI helper can be relaunched many times during that same run.
inline bool enabled = resolve(defaultEnabled, qgetenv("PUTGD_SILVER"));

inline void initialize(bool saved) {
    enabled = resolve(saved, qgetenv("PUTGD_SILVER"));
}

inline QProcessEnvironment helperEnvironment() {
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("PUTGD_SILVER"), enabled ? QStringLiteral("1") : QStringLiteral("0"));
    return environment;
}
} // namespace putgd::silverui
