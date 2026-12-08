#pragma once
#include "ByteSize.h"
#include "StorageProvider.h"
#include <QJsonArray>
#include <QJsonObject>
#include <cmath>
// A destination's file rules (ProviderCapabilities::fileProblem's inputs) as the review
// window and the image editor receive them from the resident, so each can say before
// Upload that a file won't fit, and which other saved destination would take it. The
// fields keep ProviderCapabilities::toJson's names: maximumObjectBytes, refusedTypes,
// acceptedTypes, typeMaximumBytes. The resident checks every upload again with
// the exact file before anything is sent; these only let a window say it sooner.
namespace putgd::destinationrules {
inline constexpr int maximumTypes = 64;
inline constexpr int maximumTypeLength = 16;
inline QJsonObject toJson(const ProviderCapabilities& caps) {
    QJsonObject rules;
    if (caps.maximumObjectBytes > 0) rules["maximumObjectBytes"] = double(caps.maximumObjectBytes);
    const auto list = [](const QStringList& values) { QJsonArray out; for (const auto& value : values) if (out.size() < maximumTypes && value.size() <= maximumTypeLength) out.append(value); return out; };
    if (!caps.refusedTypes.isEmpty()) rules["refusedTypes"] = list(caps.refusedTypes);
    if (!caps.acceptedTypes.isEmpty()) rules["acceptedTypes"] = list(caps.acceptedTypes);
    if (!caps.typeMaximumBytes.isEmpty()) {
        QJsonObject limits;
        for (auto it = caps.typeMaximumBytes.cbegin(); it != caps.typeMaximumBytes.cend() && limits.size() < maximumTypes; ++it)
            if (it.key().size() <= maximumTypeLength && it.value() > 0) limits[it.key()] = double(it.value());
        rules["typeMaximumBytes"] = limits;
    }
    return rules;
}
// Anything malformed is dropped, never guessed: the resident's own check still stands.
inline ProviderCapabilities fromJson(const QJsonObject& rules) {
    ProviderCapabilities caps;
    const auto bytes = [](const QJsonValue& value) -> qint64 { const double number = value.toDouble(-1); return number >= 1 && number <= 9e15 && number == std::floor(number) ? qint64(number) : 0; };
    caps.maximumObjectBytes = bytes(rules.value("maximumObjectBytes"));
    const auto list = [](const QJsonValue& value) { QStringList out; for (const auto& entry : value.toArray()) if (entry.isString() && !entry.toString().isEmpty() && entry.toString().size() <= maximumTypeLength && out.size() < maximumTypes) out.append(entry.toString().toLower()); return out; };
    caps.refusedTypes = list(rules.value("refusedTypes"));
    caps.acceptedTypes = list(rules.value("acceptedTypes"));
    const auto limits = rules.value("typeMaximumBytes").toObject();
    for (auto it = limits.begin(); it != limits.end() && caps.typeMaximumBytes.size() < maximumTypes; ++it)
        if (it.key().size() <= maximumTypeLength) if (const auto limit = bytes(it.value()); limit > 0) caps.typeMaximumBytes.insert(it.key().toLower(), limit);
    return caps;
}
// How a window says a file won't fit before it exists, or Error{} when it fits. `estimated`
// sizes are said as "may be about": a refused type needs no size, and the exact size is
// checked again after the export. `file` names the file ("This clip").
inline Error warning(const ProviderCapabilities& caps, const QString& fileName, qint64 bytes, bool estimated, const QString& label, const QString& file = QStringLiteral("This file")) {
    const auto typeProblem = caps.fileProblem(fileName, 0, label);
    if (typeProblem) return typeProblem;
    const auto limit = caps.maximumBytesFor(fileName);
    if (limit <= 0 || bytes <= limit) return {};
    const auto who = label.isEmpty() ? QStringLiteral("This destination") : label;
    const auto base = fileName.section('/', -1);
    const auto dot = base.lastIndexOf('.');
    const auto kind = limit != caps.maximumObjectBytes && dot > 0 ? "." + base.mid(dot + 1).toLower() + " files" : QStringLiteral("files");
    return {"destination_object_too_large", QStringLiteral("%1 %2 %3. %4 accepts %5 up to %6.").arg(file, estimated ? QStringLiteral("may be about") : QStringLiteral("is"), ByteSize::fileSummary(bytes), who, kind, ByteSize::fileSummary(limit)),
            {{"bytes", double(bytes)}, {"maximumObjectBytes", double(limit)}, {"estimated", estimated}}};
}
}
