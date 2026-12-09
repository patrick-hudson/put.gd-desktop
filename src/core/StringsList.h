#pragma once
#include <QStringList>

namespace putgd::strings {

// None joins with commas only: names one after another, as in "Missing: a, b, c".
enum class Conjunction { And, Or, None };

// The one way put.gd joins phrases into a list in a sentence, from the catalog's core.list
// entries: "" for none, the item for one, "a and b" for two, "a, b and c" for three or more
// (no comma before the conjunction), or "a, b, c" with Conjunction::None. Each item is already
// whole text from the catalog, or a name.
QString list(const QStringList& items, Conjunction conjunction);
// Every item joined to the next with the conjunction: "2 and 4 and 5". Only for the messages that
// have always read so (a custom uploader's key-like URL parts); new text uses list().
QString chained(const QStringList& items, Conjunction conjunction);
}
