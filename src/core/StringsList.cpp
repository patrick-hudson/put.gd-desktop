#include "core/StringsList.h"
#include "putgd/strings/core.h"

namespace putgd::strings {
namespace {
QString pair(Conjunction conjunction, const QString& first, const QString& second) {
    switch (conjunction) {
    case Conjunction::And:
        return strings::core::list::and_pair(first, second);
    case Conjunction::Or:
        return strings::core::list::or_pair(first, second);
    case Conjunction::None:
        break;
    }
    return strings::core::list::middle(first, second);
}
}

QString list(const QStringList& items, Conjunction conjunction) {
    switch (items.size()) {
    case 0:
        return {};
    case 1:
        return items.first();
    case 2:
        return pair(conjunction, items[0], items[1]);
    default:
        break;
    }
    auto start = items.first();
    for (qsizetype i = 1; i + 1 < items.size(); ++i) start = strings::core::list::middle(start, items[i]);
    switch (conjunction) {
    case Conjunction::And:
        return strings::core::list::and_end(start, items.last());
    case Conjunction::Or:
        return strings::core::list::or_end(start, items.last());
    case Conjunction::None:
        break;
    }
    return strings::core::list::middle(start, items.last());
}

QString chained(const QStringList& items, Conjunction conjunction) {
    auto out = items.value(0);
    for (qsizetype i = 1; i < items.size(); ++i) out = pair(conjunction, out, items[i]);
    return out;
}
}
