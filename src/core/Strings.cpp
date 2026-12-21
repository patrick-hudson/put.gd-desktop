#include "core/Strings.h"
#include "core/ByteSize.h"
#include "core/Log.h"
#include <QByteArray>
#include <QCryptographicHash>
#include <QLocale>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

// The en.cat layout is described in tools/strings/generate.py, which writes it.
namespace putgd::strings {
namespace {
constexpr unsigned char magic[8] = {'P', 'U', 'T', 'G', 'D', 'S', 'T', 'R'};
constexpr quint32 formatVersion = 1;
constexpr std::size_t headerSize = 56;
constexpr std::size_t checksumSize = 32;
// Every interface string of a build is well under a megabyte; anything this large isn't a catalog.
constexpr std::size_t maximumSize = 64u * 1024 * 1024;
constexpr const char* relativePath = "/share/putgd/strings/en.cat";

// Constant-initialized, so a lookup from another file's static initializer finds it ready.
struct Catalog {
    const unsigned char* map = nullptr;
    std::size_t mapSize = 0;
    const unsigned char* offsets = nullptr;
    const char* blob = nullptr;
    quint32 count = 0;
    quint32 blobSize = 0;
    const char* state = "missing";
    char path[PATH_MAX] = {};
};
constinit Catalog catalog;
constinit std::once_flag once;
constinit std::atomic<bool> reported{false};
// Whether the persistent log holds that report (logCatalogState).
constinit std::atomic<bool> logged{false};

quint32 little(const unsigned char* p) {
    return quint32(p[0]) | quint32(p[1]) << 8 | quint32(p[2]) << 16 | quint32(p[3]) << 24;
}

bool validUtf8(const unsigned char* s, std::size_t n) {
    std::size_t i = 0;
    while (i < n) {
        const unsigned char c = s[i];
        if (c < 0x80) {
            ++i;
            continue;
        }
        std::size_t length;
        quint32 code;
        if (c >= 0xc2 && c <= 0xdf) {
            length = 2;
            code = c & 0x1f;
        } else if (c >= 0xe0 && c <= 0xef) {
            length = 3;
            code = c & 0x0f;
        } else if (c >= 0xf0 && c <= 0xf4) {
            length = 4;
            code = c & 0x07;
        } else {
            return false;
        }
        if (n - i < length) return false;
        for (std::size_t k = 1; k < length; ++k) {
            if ((s[i + k] & 0xc0) != 0x80) return false;
            code = code << 6 | (s[i + k] & 0x3f);
        }
        // Overlong forms, UTF-16 surrogates and anything past U+10FFFF.
        if ((length == 3 && code < 0x800) || (length == 4 && code < 0x10000) || (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff) return false;
        i += length;
    }
    return true;
}

bool setPath(const std::string& path) {
    if (path.size() >= sizeof catalog.path) {
        catalog.state = "path_too_long";
        return false;
    }
    std::memcpy(catalog.path, path.c_str(), path.size() + 1);
    return true;
}

bool regularFile(const std::string& path) {
    struct stat info;
    return ::stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode);
}

// PUTGD_STRINGS_DIR, else the first ancestor of the executable's folder that holds
// share/putgd/strings/en.cat: the build tree itself, <prefix>/bin, <prefix>/lib/putgd,
// <prefix>/lib/<multiarch>/putgd, <prefix>/libexec/putgd/<helper>, and an AppImage's
// $APPDIR/usr/bin, whose real path is inside its mount.
void locate() {
    if (const char* directory = std::getenv("PUTGD_STRINGS_DIR"); directory && *directory) {
        constexpr char suffix[] = "/en.cat";
        constexpr auto maximum = sizeof catalog.path - sizeof suffix;
        const auto length = ::strnlen(directory, maximum + 1);
        if (length > maximum) {
            catalog.state = "path_too_long";
            return;
        }
        setPath(std::string(directory, length) + suffix);
        return;
    }
    char buffer[PATH_MAX];
    const auto length = ::readlink("/proc/self/exe", buffer, sizeof buffer - 1);
    if (length <= 0) return;
    std::string folder(buffer, std::size_t(length));
    // A running binary replaced by an upgrade reads as "<path> (deleted)".
    constexpr std::string_view deleted = " (deleted)";
    if (folder.size() > deleted.size() && folder.compare(folder.size() - deleted.size(), deleted.size(), deleted) == 0) folder.resize(folder.size() - deleted.size());
    for (int level = 0; level <= 3; ++level) {
        const auto slash = folder.rfind('/');
        if (slash == std::string::npos || slash == 0) return;
        folder.resize(slash);
        // level 0 is the executable's own folder (the build tree); 1–3 are its ancestors.
        const auto candidate = folder + relativePath;
        if (regularFile(candidate)) {
            setPath(candidate);
            return;
        }
    }
}

const char* check(const unsigned char* data, std::size_t size) {
    if (size < headerSize + 4 + checksumSize) return "truncated";
    if (std::memcmp(data, magic, sizeof magic) != 0) return "bad_magic";
    if (little(data + 8) != formatVersion || little(data + 52) != 0) return "bad_version";
    const quint32 count = little(data + 12);
    if (count != detail::slotCount || std::memcmp(data + 16, detail::expectedFingerprint, 32) != 0) return "wrong_build";
    const quint32 blobSize = little(data + 48);
    const std::size_t expected = headerSize + 4 * (std::size_t(count) + 1) + blobSize + checksumSize;
    if (size < expected) return "truncated";
    if (size != expected) return "bad_size";
    const unsigned char* offsets = data + headerSize;
    const unsigned char* blob = offsets + 4 * (std::size_t(count) + 1);
    if (little(offsets) != 0 || little(offsets + 4 * std::size_t(count)) != blobSize) return "bad_offsets";
    for (quint32 slot = 0; slot < count; ++slot) {
        const quint32 start = little(offsets + 4 * std::size_t(slot)), end = little(offsets + 4 * (std::size_t(slot) + 1));
        if (end < start || end > blobSize) return "bad_offsets";
        if (!validUtf8(blob + start, end - start)) return "bad_utf8";
    }
    const auto digest = QCryptographicHash::hash(QByteArray::fromRawData(reinterpret_cast<const char*>(data), qsizetype(size - checksumSize)), QCryptographicHash::Sha256);
    if (digest.size() != qsizetype(checksumSize) || std::memcmp(digest.constData(), data + size - checksumSize, checksumSize) != 0) return "bad_checksum";
    return nullptr;
}

void load() {
    locate();
    if (!*catalog.path) return;
    const int fd = ::open(catalog.path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        catalog.state = errno == ENOENT ? "missing" : "unreadable";
        return;
    }
    struct stat info;
    if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) {
        ::close(fd);
        catalog.state = "unreadable";
        return;
    }
    if (std::size_t(info.st_size) > maximumSize) {
        ::close(fd);
        catalog.state = "too_large";
        return;
    }
    const auto size = std::size_t(info.st_size);
    void* map = size ? ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    ::close(fd);
    if (map == MAP_FAILED) {
        catalog.state = size ? "unreadable" : "truncated";
        return;
    }
    const auto* data = static_cast<const unsigned char*>(map);
    if (const char* problem = check(data, size)) {
        ::munmap(map, size);
        catalog.state = problem;
        return;
    }
    catalog.map = data;
    catalog.mapSize = size;
    catalog.count = little(data + 12);
    catalog.blobSize = little(data + 48);
    catalog.offsets = data + headerSize;
    catalog.blob = reinterpret_cast<const char*>(catalog.offsets + 4 * (std::size_t(catalog.count) + 1));
    catalog.state = "loaded";
    // The check read every page. Give them back: a lookup faults in only the page it reads,
    // from the page cache, so the resident keeps the few strings it shows.
    ::madvise(map, size, MADV_DONTNEED);
}

QString fallbackMessage() {
    return QStringLiteral("English string catalog not used (%1%2): using the built-in English")
        .arg(QLatin1String(catalog.state), *catalog.path ? QStringLiteral(", ") + QString::fromLocal8Bit(catalog.path) : QString());
}

// Once per process, and outside call_once, so the log may itself use strings.
void ready() {
    std::call_once(once, load);
    if (catalog.map || reported.exchange(true)) return;
    // A lookup before main goes to stderr. When a writer exists, use it
    // directly even if the Qt handler is still being installed.
    if (logging::isOpen()) {
        if (!logged.exchange(true)) logging::warning(logApp(), fallbackMessage());
    } else {
        qCWarning(logApp).noquote() << fallbackMessage();
    }
}

QString english(detail::Text text) {
    return QString::fromUtf8(text.data, text.size);
}

QString slotText(quint32 slot, detail::Text compiled) {
    ready();
    if (!catalog.map || slot >= catalog.count) return english(compiled);
    // Checked at load; checked again so a file changed in place can't send a read out of bounds.
    const quint32 start = little(catalog.offsets + 4 * std::size_t(slot)), end = little(catalog.offsets + 4 * (std::size_t(slot) + 1));
    if (end < start || end > catalog.blobSize) return english(compiled);
    return QString::fromUtf8(catalog.blob + start, qsizetype(end - start));
}
}

QString catalogState() {
    ready();
    return QLatin1String(catalog.state);
}

QString catalogPath() {
    ready();
    return QString::fromLocal8Bit(catalog.path);
}

void logCatalogState() {
    ready();
    if (catalog.map || !logging::isOpen() || logged.exchange(true)) return;
    logging::warning(logApp(), fallbackMessage());
}

namespace detail {
QString fill(QStringView text, const Arg* args, std::size_t count) {
    if (!count) return text.toString();
    QString out;
    out.reserve(text.size() + 16 * qsizetype(count));
    qsizetype at = 0;
    for (;;) {
        const auto open = text.indexOf(u"%{", at);
        if (open < 0) break;
        const auto close = text.indexOf(u'}', open + 2);
        if (close < 0) break;
        const auto name = text.mid(open + 2, close - open - 2);
        const Arg* value = nullptr;
        for (std::size_t i = 0; i < count && !value; ++i) {
            if (name == QLatin1String(args[i].name)) value = &args[i];
        }
        out += text.mid(at, open - at);
        if (value) out += value->value;
        else out += text.mid(open, close - open + 1);
        at = close + 1;
    }
    out += text.mid(at);
    return out;
}

QString lookup(quint32 slot, Text english, const Arg* args, std::size_t count) {
    return fill(slotText(slot, english), args, count);
}

QString plural(quint32 slot, Text one, Text other, qint64 count, const Arg* args, std::size_t argCount) {
    return count == 1 ? lookup(slot, one, args, argCount) : lookup(slot + 1, other, args, argCount);
}

QString fixed(Text text, const Arg* args, std::size_t count) {
    return fill(english(text), args, count);
}

QString number(qint64 value) {
    return QString::number(value);
}

QString localNumber(qint64 value) {
    return QLocale().toString(value);
}

QString size(qint64 bytes) {
    return ByteSize::fileSummary(bytes);
}
}
}
