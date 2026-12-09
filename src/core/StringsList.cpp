#include "core/StringsList.h"
#include "putgd/strings/core.h"

namespace putgd::strings {
QString list(const QStringList& items, Conjunction conjunction) {
    const bool both = conjunction == Conjunction::And;
    switch (items.size()) {
    case 0:
        return {};
    case 1:
        return items.first();
    case 2:
        return both ? strings::core::list::and_pair(items[0], items[1]) : strings::core::list::or_pair(items[0], items[1]);
    default:
        break;
    }
    auto start = items.first();
    for (qsizetype i = 1; i + 1 < items.size(); ++i) start = strings::core::list::middle(start, items[i]);
    return both ? strings::core::list::and_end(start, items.last()) : strings::core::list::or_end(start, items.last());
}
}
