#pragma once
#include <QSaveFile>

namespace putgd {
// Puts a saved file in place, or returns false and leaves the old file as it was. Qt 6.4's commit() alone
// puts a file in place that a full disk cut short, and still reports success (#2809).
inline bool commitSaved(QSaveFile& file) { return file.flush() && file.commit(); }
}
