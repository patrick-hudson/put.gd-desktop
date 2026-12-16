#pragma once
#include "ByteSize.h"
#include "putgd/strings/core.h"
#include "StorageProvider.h"
#include "EncryptedForms.h"
#include "ImageTypes.h"
#include <QJsonArray>
#include <QJsonObject>
#include <algorithm>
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
    // #2405: whether its links can serve an encrypted page with a data file beside it.
    rules["encryptSplit"] = caps.encryptSplit && !caps.serverNamesObjects;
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
    // Absent (rules from before #2405): not known to refuse it; the resident checks it again.
    caps.encryptSplit = rules.value("encryptSplit").toBool(true);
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
// checked again after the export. `file` names the file ("This clip"), whole as a sentence's
// subject; empty says "This file".
inline Error warning(const ProviderCapabilities& caps, const QString& fileName, qint64 bytes, bool estimated, const QString& label, const QString& file = {}) {
    const auto typeProblem = caps.fileProblem(fileName, 0, label);
    if (typeProblem) return typeProblem;
    const auto limit = caps.maximumBytesFor(fileName);
    if (limit <= 0 || bytes <= limit) return {};
    const auto base = fileName.section('/', -1);
    const auto dot = base.lastIndexOf('.');
    const auto size = ByteSize::fileSummary(bytes);
    const auto sized = file.isEmpty() ? (estimated ? strings::core::destination_rules::file_may_be(size) : strings::core::destination_rules::file_is(size))
                                      : (estimated ? strings::core::destination_rules::subject_may_be(file, size) : strings::core::destination_rules::subject_is(file, size));
    const auto accepts = acceptsUpTo(label, limit != caps.maximumObjectBytes && dot > 0 ? base.mid(dot + 1).toLower() : QString(), limit);
    return {"destination_object_too_large", strings::core::destination_rules::sentences(sized, accepts),
            {{"bytes", double(bytes)}, {"maximumObjectBytes", double(limit)}, {"estimated", estimated}}};
}
// Whether a destination's links can serve a split upload: a page and the data file beside it.
inline bool servesSplit(const ProviderCapabilities& caps) { return caps.encryptSplit && !caps.serverNamesObjects; }
enum class EncryptedPart { Page, SplitPage, Data };
// One output of encrypting against a destination's rules, said for the file: the inline page, a split upload's
// page, or its data file. `upTo` when `bytes` is a largest size ("up to"), not what encrypting wrote.
inline Error encryptedPartProblem(const ProviderCapabilities& caps, EncryptedPart part, qint64 bytes, const QString& label, bool upTo = false) {
    const bool data = part == EncryptedPart::Data;
    const auto extension = data ? QStringLiteral("bin") : QStringLiteral("html");
    auto problem = caps.fileProblem(QStringLiteral("encrypted.") + extension, bytes, label);
    if (!problem) return problem;
    if (problem.code == "destination_type_unsupported")
        problem.message = data ? (label.isEmpty() ? strings::core::destination_rules::unnamed_refuses_bin() : strings::core::destination_rules::refuses_bin(label))
                               : (label.isEmpty() ? strings::core::destination_rules::unnamed_refuses_html() : strings::core::destination_rules::refuses_html(label));
    else if (problem.code == "destination_object_too_large") {
        const auto limit = qint64(problem.details.value("maximumObjectBytes").toDouble());
        const auto amount = ByteSize::fileSummary(bytes);
        const auto sent = data ? (upTo ? strings::core::destination_rules::data_up_to(amount) : strings::core::destination_rules::data_sized(amount))
                        : part == EncryptedPart::SplitPage ? strings::core::destination_rules::split_page_sized(amount)
                        : (upTo ? strings::core::destination_rules::page_up_to(amount) : strings::core::destination_rules::page_sized(amount));
        problem.message = strings::core::destination_rules::sentences(sent, acceptsUpTo(label, limit != caps.maximumObjectBytes ? extension : QString(), limit));
    }
    problem.details.insert("encrypted", true);
    return problem;
}
// A file of `fileBytes` encrypted, against a destination's rules. A negative size is unknown (a recording before
// its export): only the page's type is checked. `upTo`: the size is only an upper bound (a folder before it is
// zipped), so whether a data file goes beside the page isn't known yet; refused only when every form it could take is.
inline Error encryptedProblem(const ProviderCapabilities& caps, qint64 fileBytes, const EncryptedForms& forms, const QString& label, bool upTo = false) {
    if (fileBytes < 0) return encryptedPartProblem(caps, EncryptedPart::Page, -1, label);
    const auto inlineProblem = [&](qint64 bytes) { return encryptedPartProblem(caps, EncryptedPart::Page, encryptedSizes(forms, bytes, false).page, label, true); };
    const auto splitProblem = [&](qint64 bytes) -> Error {
        const auto sent = encryptedSizes(forms, bytes, true);
        if (auto problem = encryptedPartProblem(caps, EncryptedPart::SplitPage, sent.page, label)) return problem;
        return encryptedPartProblem(caps, EncryptedPart::Data, sent.data, label, true);
    };
    const bool split = fileBytes > forms.inlineLimit;
    if (!upTo) return split ? splitProblem(fileBytes) : inlineProblem(fileBytes);
    auto inlined = inlineProblem(std::min(fileBytes, forms.inlineLimit));
    if (!inlined || !split) return inlined;
    return splitProblem(fileBytes);
}
}
