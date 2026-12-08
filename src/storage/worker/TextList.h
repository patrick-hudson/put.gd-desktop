#pragma once
#include "putgd/strings/storage.h"
#include <QStringList>
namespace putgd::worker {
// Names one after another in a message, joined as the catalog joins two: "a, b, c".
inline QString commaList(const QStringList& items) {
    QString out = items.value(0);
    for (qsizetype i = 1; i < items.size(); ++i) out = putgd::strings::storage::common::comma_pair(out, items[i]);
    return out;
}
// "a and b and c": each further item joined with "and", as these messages always read.
inline QString andList(const QStringList& items) {
    QString out = items.value(0);
    for (qsizetype i = 1; i < items.size(); ++i) out = putgd::strings::storage::common::and_pair(out, items[i]);
    return out;
}
}
