#pragma once
#include <QStringList>
namespace putgd::destinationrules {
// Every image type put.gd knows: what an uploader set to take Images only takes (HttpUploaderProvider),
// and what "images" means where a destination's accepted types are named (FileUploads::typePhrase).
// Qt Core only, so the core-only provider rules can use it.
inline QStringList imageTypes() {
    return {QStringLiteral("png"), QStringLiteral("apng"), QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("gif"), QStringLiteral("webp"),
            QStringLiteral("avif"), QStringLiteral("bmp"), QStringLiteral("tif"), QStringLiteral("tiff"), QStringLiteral("heic"), QStringLiteral("heif"),
            QStringLiteral("jxl"), QStringLiteral("ico"), QStringLiteral("svg")};
}
}
