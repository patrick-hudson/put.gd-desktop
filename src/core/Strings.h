#pragma once
#include <QString>
#include <cstddef>

// put.gd's interface strings (docs/design/voice.md). src/strings/en/ holds every one;
// tools/strings/generate.py turns it into one header per area, putgd/strings/<area>.h,
// with a typed accessor per id:
//
//   #include "putgd/strings/tray.h"
//   notify(putgd::strings::tray::update::title(), putgd::strings::tray::update::body(version));
//
// An accessor returns the text of its slot in en.cat, the catalog this build installs at
// <prefix>/share/putgd/strings/en.cat, or its compiled English when that catalog can't be
// used. The first lookup maps and checks the file once (std::call_once), so lookups work
// before QCoreApplication exists and from static initializers. A lookup never throws and,
// after that first one, never touches the file system.
namespace putgd::strings {

// "loaded" when lookups read en.cat, else why they use the compiled English:
// missing, unreadable, path_too_long, too_large, truncated, bad_size, bad_magic, bad_version,
// wrong_build, bad_offsets, bad_utf8 or bad_checksum. The first call runs the lookup's setup.
QString catalogState();
// The file the catalog was read from, or would have been: PUTGD_STRINGS_DIR/en.cat when
// that is set, else the first <folder>/share/putgd/strings/en.cat that exists, for the
// executable's own folder (its real path) and then at most three of its ancestors.
// Empty when none exists.
QString catalogPath();
// logging::open calls this once its persistent log is ready. The one fallback warning goes out
// at the first lookup, which can run in a static initializer before main, so before the log's
// message handler exists; when it did, this writes it again, to the log. Does nothing when
// en.cat is in use or the log already has the warning.
void logCatalogState();

namespace detail {
// One compiled English string: UTF-8 bytes, no terminator counted.
struct Text {
    const char* data;
    qsizetype size;
};
// A placeholder's value, already formatted. A value is copied in as is and never scanned.
struct Arg {
    const char* name;
    QString value;
};
// What the generated catalog source defines, for the lookup to tell its own en.cat.
extern const quint32 slotCount;
extern const unsigned char expectedFingerprint[32];

// The slot's text, or the compiled English, with each %{name} filled in one pass.
QString lookup(quint32 slot, Text english, const Arg* args, std::size_t count);
// English plurals: count 1 takes the one form (slot), every other count the other (slot + 1).
QString plural(quint32 slot, Text one, Text other, qint64 count, const Arg* args, std::size_t argCount);
// A translate=false entry: always the compiled text, never the catalog.
QString fixed(Text english, const Arg* args, std::size_t count);
// English number formatting for int params: digits only, no grouping.
QString number(qint64 value);
// number params: the user's locale's digits and grouping, QLocale().toString(value), the way
// windows show counts ("1,234 items" in English).
QString localNumber(qint64 value);
// size params: put.gd's 1024-based KB/MB/GB label (ByteSize::fileSummary).
QString size(qint64 bytes);
// The one-pass fill, exposed for tests.
QString fill(QStringView text, const Arg* args, std::size_t count);
}
}
