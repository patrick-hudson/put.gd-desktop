#pragma once
#include "putgd/strings/core.h"
#include <QJsonValue>
#include <QString>
#include <QLocale>
#include <cmath>
#include <limits>

namespace putgd::ByteSize {
inline constexpr qint64 MiB = 1024 * 1024;
inline constexpr qint64 GiB = 1024 * MiB;

// Binary units have terminating decimal expansions. Keep every digit for editable limits.
inline QString exact(qint64 bytes, qint64 unit = MiB) {
    QString result = QString::number(bytes / unit);
    qint64 remainder = bytes % unit;
    if (remainder) {
        result += '.';
        while (remainder) {
            remainder *= 10;
            result += QChar('0' + int(remainder / unit));
            remainder %= unit;
        }
    }
    return result;
}

inline QJsonValue fromDecimal(const QString& text, qint64 unit = MiB) {
    const auto value = text.trimmed();
    QString digits;
    int decimals = 0;
    bool point = false;
    for (auto c : value) {
        if (c == '.' && !point) {
            point = true;
            continue;
        }
        if (c < '0' || c > '9') return text;
        digits += c;
        if (point) ++decimals;
    }
    if (digits.isEmpty()) return text;

    // Multiply decimal digits by the unit before removing the decimal part. No floating-point rounding.
    qint64 carry = 0;
    for (qsizetype i = digits.size(); i > 0; --i) {
        const auto n = digits[i - 1].digitValue() * unit + carry;
        digits[i - 1] = QChar('0' + int(n % 10));
        carry = n / 10;
    }
    if (carry) digits = QString::number(carry) + digits;
    if (decimals) {
        if (digits.size() < decimals) digits = digits.rightJustified(decimals, '0');
        for (qsizetype i = digits.size() - decimals; i < digits.size(); ++i) {
            if (digits[i] != '0') return text;
        }
        digits.chop(decimals);
    }
    if (digits.isEmpty()) digits = "0";
    bool ok = false;
    const auto bytes = digits.toLongLong(&ok);
    return ok ? QJsonValue(bytes) : QJsonValue(text);
}

inline QString summary(qint64 bytes) {
    const auto unit = bytes >= GiB ? GiB : MiB;
    auto whole = bytes / unit;
    auto hundredths = ((bytes % unit) * 100 + unit / 2) / unit;
    if (bytes > 0 && !whole && !hundredths) return strings::core::byte_size::under_hundredth_mb();
    if (hundredths == 100) {
        ++whole;
        hundredths = 0;
    }
    QString result = QString::number(whole);
    if (hundredths) {
        auto fraction = QString::number(hundredths).rightJustified(2, '0');
        while (fraction.endsWith('0')) fraction.chop(1);
        result += '.' + fraction;
    }
    return unit == GiB ? strings::core::byte_size::gb(result) : strings::core::byte_size::mb(result);
}

// Traditional display labels, with the same 1024-based arithmetic everywhere.
// Sizes below 1 KB are KB too, never a raw byte count: 0 KB, <0.1 KB, 0.5 KB.
inline QString fileSummary(qint64 bytes) {
    if (bytes <= 0) return strings::core::byte_size::zero_kb();
    if (bytes <= 102) return strings::core::byte_size::under_tenth_kb();
    if (bytes < MiB) return strings::core::byte_size::kb(QString::number(double(bytes) / 1024, 'f', bytes < 10 * 1024 ? 1 : 0));
    return summary(bytes);
}

// The locale's digits with put.gd's own unit labels: Qt's traditional format writes "kB",
// raw bytes below 1 KB, and translated units ("ko") in some locales.
inline QString localized(qint64 bytes, int precision = 1, const QLocale& locale = QLocale()) {
    if (bytes <= 0) return strings::core::byte_size::zero_kb();
    if (bytes <= 102) return strings::core::byte_size::under_tenth_kb();
    // The unit comes from whole powers of 1024; qint64 tops out below 8 EB.
    int unit = 0;
    for (qint64 scale = MiB; unit < 5 && bytes >= scale; scale *= 1024) {
        ++unit;
        if (scale > std::numeric_limits<qint64>::max() / 1024) break;
    }
    const double value = double(bytes) / std::pow(1024.0, unit + 1);
    const auto amount = locale.toString(value, 'f', precision);
    switch (unit) {
    case 0: return strings::core::byte_size::kb(amount);
    case 1: return strings::core::byte_size::mb(amount);
    case 2: return strings::core::byte_size::gb(amount);
    case 3: return strings::core::byte_size::tb(amount);
    case 4: return strings::core::byte_size::pb(amount);
    default: return strings::core::byte_size::eb(amount);
    }
}
inline QString admissionLimit(qint64 bytes) {
    // Rounded up for space requirements, but no space is still none.
    if (bytes <= 0) return strings::core::byte_size::zero_mb();
    constexpr double mib = 1024.0 * 1024, gib = mib * 1024, tib = gib * 1024;
    if (bytes >= tib) return strings::core::byte_size::tb(QString::number(bytes / tib, 'f', 1));
    if (bytes >= gib) return strings::core::byte_size::gb(QString::number(bytes / gib, 'f', 1));
    return strings::core::byte_size::mb(QString::number(qMax(1.0, std::ceil(bytes / mib)), 'f', 0));
}
// Legacy: storage text on the base branch still writes MiB and TiB; the catalog holds the
// text shown, so this goes once nothing calls it.
inline QString labels(QString text) {
    return text.replace(" KiB", " KB").replace(" MiB", " MB").replace(" GiB", " GB").replace(" TiB", " TB");
}

}
