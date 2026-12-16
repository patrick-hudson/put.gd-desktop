#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace putgd {
struct Error {
    QString code;
    QString message;
    QJsonObject details;
    // In-process only, never in toJson: the message without its lead sentence ("Upload didn't start."),
    // for a surface whose title already says it, and the message before advice or alternatives were
    // added to it, for a caller that words its own. Empty when the message has neither, so code never
    // cuts catalog text apart to find them.
    QString withoutLead{};
    QString cause{};
    explicit operator bool() const { return !code.isEmpty(); }
    QJsonObject toJson() const {
        return {{QStringLiteral("code"), code}, {QStringLiteral("message"), message},
                {QStringLiteral("details"), details}};
    }
};
// A destination-rule refusal (image-only council 2026-12-08): the request didn't start because a
// destination's rule refused it (a file type, a size, an encrypted link, an album, private sharing),
// not because anything failed. Marked by details.ruleRefusal; every surface that treats failures
// specially honors it: normal urgency, no Save diagnostics, no tray failure badge, not in Failed
// uploads, and History's "Didn't start" for a request that recorded an operation.
// details.fixIn "otherUploads": choosing where other uploads go can fix it ("Choose what happens").
inline Error ruleRefusal(Error e, bool otherUploadsFixes = false) {
    e.details.insert(QStringLiteral("ruleRefusal"), true);
    if (otherUploadsFixes) e.details.insert(QStringLiteral("fixIn"), QStringLiteral("otherUploads"));
    return e;
}
// An error's JSON form ({code, message, details}), as an operation record holds it.
inline bool isRuleRefusal(const QJsonObject& error) {
    return !error.value(QStringLiteral("code")).toString().isEmpty() &&
           error.value(QStringLiteral("details")).toObject().value(QStringLiteral("ruleRefusal")).toBool();
}
inline bool isRuleRefusal(const Error& e) { return e && e.details.value(QStringLiteral("ruleRefusal")).toBool(); }
// Whether choosing where other uploads go can fix this rule refusal.
inline bool otherUploadsFixes(const QJsonObject& details) {
    return details.value(QStringLiteral("fixIn")).toString() == QLatin1String("otherUploads");
}
// An operation record ({items, error, ...}) that a destination rule stopped before anything was stored.
inline bool refusedByRule(const QJsonObject& operation) {
    return operation.value(QStringLiteral("items")).toArray().isEmpty() &&
           isRuleRefusal(operation.value(QStringLiteral("error")).toObject());
}
struct Result {
    Error error;
    bool changed = false;
    // A save wrote the file. With an error beside it, the write went through and only
    // reading the configuration back failed: what was saved is on disk.
    bool written = false;
    explicit operator bool() const { return !error; }
};
}
