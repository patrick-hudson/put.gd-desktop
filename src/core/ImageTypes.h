#pragma once
#include <QString>
#include <QStringList>
#include <utility>
#include "core/StringsList.h"
#include "putgd/strings/core.h"
namespace putgd::destinationrules {
// Every image type put.gd knows: what an uploader set to take Images only takes (HttpUploaderProvider),
// and what "images" means where a destination's accepted types are named (FileUploads::typePhrase).
// Qt Core only, so the core-only provider rules can use it.
inline QStringList imageTypes() {
    return {QStringLiteral("png"), QStringLiteral("apng"), QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("gif"), QStringLiteral("webp"),
            QStringLiteral("avif"), QStringLiteral("bmp"), QStringLiteral("tif"), QStringLiteral("tiff"), QStringLiteral("heic"), QStringLiteral("heif"),
            QStringLiteral("jxl"), QStringLiteral("ico"), QStringLiteral("svg")};
}
// Whether accepted types (any case) hold every image type put.gd knows: an uploader set to Images only.
// Code decides on this, never on typePhrase's words.
inline bool takesEveryImage(const QStringList& acceptedTypes) {
    if (acceptedTypes.isEmpty()) return false;
    for (const auto& type : imageTypes())
        if (!acceptedTypes.contains(type, Qt::CaseInsensitive)) return false;
    return true;
}
// The type phrase T for a destination that takes only some types, from its accepted types: png and apng
// read "PNG", jpg and jpeg "JPEG" ("PNG, JPEG and GIF" for Imgur), and "images" when every image type
// put.gd knows is accepted (an uploader set to Images only). Empty for no list. The resident's notices
// (FileUploads) and Settings' Other uploads card both say it, so it lives here.
// start: the phrase begins a line or sentence ("Images only"), else it sits inside one ("takes images").
inline QString typePhrase(const QStringList& acceptedTypes, bool start = false) {
    if (acceptedTypes.isEmpty()) return {};
    QStringList lower;
    for (const auto& type : acceptedTypes) lower.append(type.toLower());
    if (takesEveryImage(acceptedTypes)) return start ? putgd::strings::core::image_types::images_start() : putgd::strings::core::image_types::images();
    QStringList names;
    for (const auto& type : std::as_const(lower)) {
        const auto name = type == QLatin1String("png") || type == QLatin1String("apng") ? QStringLiteral("PNG")
                        : type == QLatin1String("jpg") || type == QLatin1String("jpeg") ? QStringLiteral("JPEG") : type.toUpper();
        if (!names.contains(name)) names.append(name);
    }
    // Format names are identities: the same at the start of a line.
    return putgd::strings::list(names, putgd::strings::Conjunction::And);
}
// R, the recovery sentence: "Choose where other uploads go in Destinations → Imgur, then upload again."
inline QString otherUploadsRecovery(const QString& name) {
    return putgd::strings::core::image_types::choose_where_other_uploads_go(name.left(120));
}
}
