#pragma once
#include <QJsonObject>
#include <algorithm>
#include <cmath>
// Qt Core only: the encrypted-page library (src/encrypt) and the windows both include it.
namespace putgd::destinationrules {
// Encrypted links (#2405). An encrypted upload sends a .html page holding the file (inline) or, over the
// inline limit, a page with a .bin data file beside it (split), never the file itself. What a destination's
// rules are checked against is that, at its largest: the page's size around its data (the viewer's frame,
// which encrypt::encryptedForms measures and the resident sends with the upload choices) and the
// container's layout. The layout constants equal EncryptCrypto.h's, checked where both are seen
// (EncryptPage.cpp); the meta record is counted at its largest, so nothing encrypting writes is larger.
struct EncryptedForms {
    qint64 inlineFrame = 0, splitFrame = 0, inlineLimit = 67108864LL;
    bool known() const { return inlineFrame > 0 && splitFrame > 0 && inlineLimit > 0; }
};
inline constexpr qint64 containerHeaderBytes = 96, containerTagBytes = 16, containerChunkBytes = 1048576, containerMetaBytes = 4 + 4096;
struct EncryptedSizes { qint64 page = 0, data = 0; };
inline EncryptedSizes encryptedSizes(const EncryptedForms& forms, qint64 fileBytes, bool split) {
    const qint64 plaintext = containerMetaBytes + std::max<qint64>(0, fileBytes);
    const qint64 container = containerHeaderBytes + plaintext + (plaintext + containerChunkBytes - 1) / containerChunkBytes * containerTagBytes;
    if (split) return {forms.splitFrame, container};
    return {forms.inlineFrame + (container + 2) / 3 * 4, 0};
}
inline QJsonObject toJson(const EncryptedForms& forms) { return {{"inlineFrame", double(forms.inlineFrame)}, {"splitFrame", double(forms.splitFrame)}, {"inlineLimit", double(forms.inlineLimit)}}; }
inline EncryptedForms formsFromJson(const QJsonObject& value) {
    const auto bytes = [](const QJsonValue& v) -> qint64 { const double n = v.toDouble(-1); return n >= 1 && n <= 9e15 && n == std::floor(n) ? qint64(n) : 0; };
    return {bytes(value.value("inlineFrame")), bytes(value.value("splitFrame")), bytes(value.value("inlineLimit"))};
}
}
