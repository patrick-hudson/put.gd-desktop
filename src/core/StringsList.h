#pragma once
#include <QStringList>

namespace putgd::strings {

enum class Conjunction { And, Or };

// The one way put.gd joins phrases into a list in a sentence, from the catalog's core.list
// entries: "" for none, the item for one, "a and b" for two, "a, b and c" for three or more
// (no comma before the conjunction). Each item is already whole text from the catalog.
QString list(const QStringList& items, Conjunction conjunction);
}
