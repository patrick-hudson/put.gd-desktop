#pragma once
#include <QString>
#include <algorithm>

namespace putgd::record {
// Review's transport and timeline show tenths; mask timing keeps hundredths.
inline QString durationText(qint64 us) {
    const qint64 tenths = us / 100000;
    return QStringLiteral("%1:%2.%3").arg(tenths / 600).arg((tenths / 10) % 60, 2, 10, QChar('0')).arg(tenths % 10);
}
// The recording bar counts milliseconds (#2158): m:ss.mmm.
inline QString durationTextMs(qint64 us) {
    const qint64 ms = std::max<qint64>(0, us) / 1000;
    return QStringLiteral("%1:%2.%3").arg(ms / 60000).arg((ms / 1000) % 60, 2, 10, QChar('0')).arg(ms % 1000, 3, 10, QChar('0'));
}
}
