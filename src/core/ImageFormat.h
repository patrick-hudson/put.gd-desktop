#pragma once
#include <QByteArray>
#include <QByteArrayView>
namespace putgd {
// Qt's PNG quality for screenshots put.gd encodes itself: 80 is zlib level 1. On 1080p desktop captures
// it encoded 1.4 to 4.3 times faster than Qt's default (level 6) on m74, and files came out between 28%
// smaller and 23% larger; at about 1 MiB/s upload the time saved roughly equals the extra bytes' time,
// and on any faster link it is a net saving.
inline constexpr int capturePngQuality=80;
// A hint comes from the actual encoded signature, never a claimed MIME type.
// Other bytes retain Qt's existing content detection, including mislabeled data.
inline QByteArray imageFormatHint(QByteArrayView bytes) {
 static constexpr char pngSignature[]="\x89PNG\r\n\x1a\n";
 return bytes.startsWith(QByteArrayView(pngSignature,8))?QByteArray("png"):QByteArray{};
}
}
