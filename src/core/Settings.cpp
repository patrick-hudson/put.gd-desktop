#include "core/ByteSize.h"
#include "Settings.h"
#include "RecordingModel.h"
#include "TextJobProtocol.h"
#include "UploadNaming.h"
#include <QDir>
#include <QUrl>
#include <algorithm>
#include <QJsonArray>
#include <QKeySequence>
#include <QRegularExpression>
#include <QStandardPaths>
#include <algorithm>
#include <cmath>

namespace putgd {
namespace {
// A validator's message as a sentence: one full stop at the end.
QString sentence(QString text) {
    text = text.trimmed();
    if (!text.isEmpty() && !text.endsWith('.') && !text.endsWith('!') && !text.endsWith('?')) text += '.';
    return text;
}

Error invalid(const QString& path, const QString& message) {
    return {QStringLiteral("config_invalid"), message, {{QStringLiteral("path"), path}}};
}
// Destination types whose links can't open a put.gd page (schemas/config.schema.json keeps the same list).
const QStringList& encryptRefusingProviders() {
    static const QStringList value{"proton-drive", "nextcloud", "google-drive", "dropbox", "uguu", "catbox", "litterbox", "imgur"};
    return value;
}
bool keys(const QJsonObject& object, const QStringList& expected) {
    if (object.size() != expected.size()) return false;
    for (const auto& key : expected) if (!object.contains(key)) return false;
    return true;
}
bool integer(const QJsonValue& value, qint64 min, qint64 max) {
    if (!value.isDouble()) return false;
    const double number = value.toDouble();
    return std::isfinite(number) && std::floor(number) == number && number >= min && number <= max;
}
bool text(const QJsonValue& value, int min = 0, int max = 4096) {
    if (!value.isString()) return false;
    const auto count = value.toString().toUcs4().size();
    return count >= min && count <= max;
}
bool choice(const QJsonValue& value, const QStringList& options) {
    return value.isString() && options.contains(value.toString());
}
bool identifier(const QJsonValue& value) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$"));
    return value.isString() && pattern.match(value.toString()).hasMatch();
}
bool folder(const QJsonValue& value, bool nullable) {
    return (nullable && value.isNull()) || (text(value, 1) && QDir::isAbsolutePath(value.toString()));
}
constexpr qint64 formerArtifactDefault = 2147483648LL; // 2 GiB, saved explicitly before "auto" existed
bool byteLimit(const QJsonValue& value) {
    return value.isNull() || value == QJsonValue(QStringLiteral("auto")) || integer(value, 1, ResourceLimits::unlimitedBytes);
}
}

QStringList Settings::artifactByteLimitKeys() { return {"maxFileBytes", "maxBatchBytes", "pendingArtifactBytes"}; }
QJsonObject Settings::effectiveArtifactLimits() const {
    auto value = [](qint64 bytes) { return bytes >= ResourceLimits::unlimitedBytes ? QJsonValue(QJsonValue::Null) : QJsonValue(double(bytes)); };
    return {{"maxFileBytes", value(limits.maxFileBytes)}, {"maxBatchBytes", value(limits.maxBatchBytes)},
            {"pendingArtifactBytes", value(limits.pendingArtifactBytes)}};
}

QStringList Settings::actionNames() { return {"region", "window", "desktop", "clipboard", "edit", "monitor", "scroll"}; }
QString Settings::recordingActionName() { return QStringLiteral("record"); }
QString Settings::repeatActionName() { return QStringLiteral("repeat"); }
QString Settings::textActionName() { return QStringLiteral("text"); }
QString Settings::imageCopyActionName() { return QStringLiteral("copyimage"); }
QString Settings::scrollEditActionName() { return QStringLiteral("scrolledit"); }
QString Settings::regionEncryptedActionName() { return QStringLiteral("regionencrypted"); }
QString Settings::uploadFilesActionName() { return QStringLiteral("uploadfiles"); }
QString Settings::uploadEncryptedActionName() { return QStringLiteral("uploadencrypted"); }
QString Settings::albumActionName() { return QStringLiteral("album"); }
QString Settings::albumImagesActionName() { return QStringLiteral("albumimages"); }
QStringList Settings::extraShortcutActionNames() { return {regionEncryptedActionName(), uploadFilesActionName(), uploadEncryptedActionName(), albumActionName(), albumImagesActionName()}; }
QStringList Settings::invocableActionNames() { return actionNames() << recordingActionName() << repeatActionName() << textActionName() << imageCopyActionName() << scrollEditActionName(); }
const QList<Settings::HotkeyGroup>& Settings::hotkeyGroups() {
    static const QList<HotkeyGroup> groups{
        {QStringLiteral("Screen capture"), {
            QStringLiteral("region"), QStringLiteral("window"), QStringLiteral("monitor"), QStringLiteral("desktop"),
            QStringLiteral("scroll"), repeatActionName(), QStringLiteral("edit"), scrollEditActionName(),
            regionEncryptedActionName(), recordingActionName()}},
        {QStringLiteral("Copy to clipboard"), {textActionName(), imageCopyActionName()}},
        {QStringLiteral("Upload"), {QStringLiteral("clipboard"), uploadFilesActionName(), uploadEncryptedActionName()}},
        {QStringLiteral("Albums"), {albumActionName(), albumImagesActionName()}},
    };
    return groups;
}
const QList<Settings::Command>& Settings::actionTable() {
    static const QList<Command> table{
        {"region", "Capture region", "Capture region", 0, true},
        {"repeat", "Repeat last region", {}, 0, false},
        {"window", "Capture window", "Window", 0, true},
        {"monitor", "Capture monitor", "Monitor", 0, true},
        {"desktop", "Capture desktop", "Desktop", 0, true},
        {"scroll", "Capture scrolling region", "Scrolling region", 0, true},
        {"edit", "Capture region & edit", "Capture region & edit", 1, true},
        {"scrolledit", "Capture scrolling region & edit", {}, 1, false},
        {"record", "Record screen", "Record screen", 1, true},
        {"text", "Copy text from region", "Copy text", 2, false},
        {"copyimage", "Copy image from region", {}, 2, false},
        {"clipboard", "Upload clipboard", "Upload clipboard", 3, true},
        // Council 2026-12-02: tray rows and bar entries whose hotkey IDs are hyphen-free in hotkeyGroups().
        {"upload-files", "Upload files…", {}, 3, false, false},
        {"album", "Make an album", "Make an album", 3, false, false},
        {"album-images", "Make an album from images…", {}, 3, false, false},
    };
    return table;
}
QString Settings::actionLabel(const QString& action) {
    for (const auto& c : actionTable()) if (c.action == action) return c.label;
    if (action == regionEncryptedActionName()) return QStringLiteral("Capture region (encrypted)");
    if (action == uploadFilesActionName()) return QStringLiteral("Upload files…");
    if (action == uploadEncryptedActionName()) return QStringLiteral("Upload encrypted files…");
    if (action == albumImagesActionName()) return QStringLiteral("Make an album from images…");
    return {};
}
int Settings::actionGroup(const QString& action) { for (const auto& c : actionTable()) if (c.action == action) return c.group; return -1; }
QStringList Settings::presentationOrder() { QStringList order; for (const auto& c : actionTable()) if (c.routed) order << c.action; return order; }
QStringList Settings::shortcutOrder() {
    QStringList order;
    for (const auto& group : hotkeyGroups()) order << group.actions;
    return order;
}
bool Settings::isBareOrShiftAllowedKey(Qt::Key key) {
    if (key >= Qt::Key_F1 && key <= Qt::Key_F24) return true;
    if (key == Qt::Key_Print || key == Qt::Key_Pause || key == Qt::Key_ScrollLock) return true;
    if ((key >= Qt::Key_Back && key <= Qt::Key_Refresh) ||
        (key >= Qt::Key_VolumeDown && key <= Qt::Key_TrebleDown) ||
        (key >= Qt::Key_MediaPlay && key <= Qt::Key_MediaTogglePlayPause) ||
        (key >= Qt::Key_HomePage && key <= Qt::Key_OpenUrl) ||
        (key >= Qt::Key_LaunchMail && key <= Qt::Key_LaunchF) ||
        key == Qt::Key_AudioRewind || key == Qt::Key_AudioForward ||
        key == Qt::Key_MicMute) return true;
    return false;
}
Error Settings::validateShortcut(const QString& portable) {
    if (portable.isEmpty()) return {};
    const auto sequence = QKeySequence::fromString(portable, QKeySequence::PortableText);
    if (sequence.count() != 1 || sequence[0].key() == Qt::Key_unknown || sequence[0].key() == 0)
        return {QStringLiteral("shortcut_invalid"), QStringLiteral("Hotkeys must contain one valid key combination."), {}};
    const auto combo = sequence[0];
    const Qt::Key key = combo.key();
    const auto mods = combo.keyboardModifiers();
    if (key == Qt::Key_Tab || key == Qt::Key_Backtab || key == Qt::Key_Escape ||
        key == Qt::Key_Control || key == Qt::Key_Shift || key == Qt::Key_Alt || key == Qt::Key_Meta ||
        key == Qt::Key_AltGr || key == Qt::Key_Super_L || key == Qt::Key_Super_R ||
        key == Qt::Key_Hyper_L || key == Qt::Key_Hyper_R)
        // details.reason names the refusal for code that answers it in its own words (the Hotkeys recorder).
        return {QStringLiteral("shortcut_invalid"), QStringLiteral("That key can't be a hotkey."), {{"reason", "key_not_allowed"}}};
    const bool hasMainMod = mods.testFlag(Qt::ControlModifier) || mods.testFlag(Qt::AltModifier) || mods.testFlag(Qt::MetaModifier);
    if (!hasMainMod && !isBareOrShiftAllowedKey(key)) {
        auto keyText = QKeySequence(key).toString(QKeySequence::NativeText);
        if (keyText.isEmpty()) keyText = QKeySequence(key).toString(QKeySequence::PortableText);
        if (keyText.isEmpty()) keyText = QStringLiteral("that key");
        return {QStringLiteral("shortcut_invalid"), QStringLiteral("Add Ctrl, Alt or Meta to %1.").arg(keyText), {}};
    }
    return {};
}
QList<int> Settings::captureDelayChoices() { return {0, 3, 5, 10}; }
bool Settings::delayableAction(const QString& action) { return QStringList{"region", "window", "monitor", "desktop", "repeat", "edit", "text", "copyimage"}.contains(action); }
bool Settings::delayableEditSource(const QString& source) { return QStringList{"region", "window", "desktop"}.contains(source); }

QString Settings::quickRedactPatternError(const QString& pattern) {
    const auto problem = textjob::redactPatternError(pattern);
    if (!problem.isEmpty()) return problem;
    if (QStringView(pattern).toUcs4().size() > textjob::maxRedactPatternLength) return QStringLiteral("A pattern is longer than %1 characters").arg(textjob::maxRedactPatternLength);
    return {};
}

QJsonObject Settings::withCleanRedactLists(const QJsonObject& original) {
    if (!original.value("preferences").isObject()) return original;
    auto preferences = original.value("preferences").toObject();
    bool changed = false;
    const auto clean = [&](const char* key, bool words) {
        if (!preferences.value(key).isArray()) return;
        QJsonArray out;
        QStringList seen;
        for (const auto& entry : preferences.value(key).toArray()) {
            if (!entry.isString()) { out.append(entry); continue; }
            const auto text = words ? entry.toString().trimmed() : entry.toString();
            // Exact repeats only: entries that differ in case can still be matched differently (ProjectAlpha also reads as Project Alpha).
            if (seen.contains(text)) continue;
            seen << text;
            out.append(text);
        }
        if (out != preferences.value(key).toArray()) { preferences[key] = out; changed = true; }
    };
    clean("quickRedactTerms", true);
    clean("quickRedactPatterns", false);
    if (!changed) return original;
    auto result = original;
    result["preferences"] = preferences;
    return result;
}

QJsonObject Settings::normalized(const QJsonObject& original) {
    auto doc = original;
    // Before "auto" existed every configuration saved the 2 GiB default
    // explicitly; that exact value now means "auto".
    if (doc.value("limits").isObject()) {
        auto limits = doc.value("limits").toObject();
        bool migrated = false;
        for (const auto& key : artifactByteLimitKeys())
            if (limits.value(key).isDouble() && limits.value(key).toDouble() == double(formerArtifactDefault)) { limits[key] = QStringLiteral("auto"); migrated = true; }
        if (migrated) doc["limits"] = limits;
    }
    // "Other uploads go to" (otherUploads) naming a destination no longer saved is dropped:
    // removing the linked destination unlinks it, whoever removed it.
    if (doc.value("profiles").isArray()) {
        auto profiles = doc.value("profiles").toArray();
        QStringList ids;
        for (const auto& entry : std::as_const(profiles)) ids.append(entry.toObject().value("id").toString());
        bool unlinked = false;
        for (qsizetype i = 0; i < profiles.size(); ++i) {
            auto profile = profiles.at(i).toObject();
            const auto link = profile.value("otherUploads");
            if (!link.isString() || ids.contains(link.toString())) continue;
            profile.remove("otherUploads");profiles[i] = profile;unlinked = true;
        }
        if (unlinked) doc["profiles"] = profiles;
    }
    auto actions = doc.value("actions").toObject();
    if (!doc.value("actions").isObject() || !actions.value("region").isObject()) return doc;
    // Edit & upload and screen recording were added after schema 1 shipped.
    // Older documents inherit the region output route with no shortcut; the
    // user assigns a key explicitly. Edit copies the route; record keeps
    // following it (a shortcut-only entry) until a document routes it itself.
    bool changed = false;
    if (!actions.contains("scroll")) { auto a=actions["region"].toObject(); a["shortcut"]=QString{}; actions["scroll"]=a; changed=true; }
    if (!actions.contains("edit")) {
        auto inherited = actions["region"].toObject();
        inherited["shortcut"] = QString{};
        actions["edit"] = inherited;
        changed = true;
    }
    if (!actions.contains(recordingActionName())) {
        actions[recordingActionName()] = QJsonObject{{"shortcut", QString{}}};
        changed = true;
    }
    // Capture monitor and Repeat last region (#1363) came later still. Monitor
    // copies the desktop route; repeat is a key only and always follows region.
    if (!actions.contains("monitor") && actions["desktop"].isObject()) {
        auto inherited = actions["desktop"].toObject();
        inherited["shortcut"] = QString{};
        actions["monitor"] = inherited;
        changed = true;
    }
    if (!actions.contains(repeatActionName())) {
        actions[repeatActionName()] = QJsonObject{{"shortcut", QString{}}};
        changed = true;
    }
    // Copy text (#1428) has no route at all: a hotkey, unassigned until the user sets one.
    if (!actions.contains(textActionName())) {
        actions[textActionName()] = QJsonObject{{"shortcut", QString{}}};
        changed = true;
    }
    // Copy image from region (#2178) is route-free too: a hotkey, unassigned until the user sets one.
    if (!actions.contains(imageCopyActionName())) {
        actions[imageCopyActionName()] = QJsonObject{{"shortcut", QString{}}};
        changed = true;
    }
    // Capture scrolling region & edit (#2183) is a key only and always follows the edit route.
    if (!actions.contains(scrollEditActionName())) {
        actions[scrollEditActionName()] = QJsonObject{{"shortcut", QString{}}};
        changed = true;
    }
    // Hotkey-only entries added in Settings → Hotkeys redesign: unassigned until the user sets one.
    for (const auto& extra : extraShortcutActionNames()) {
        if (!actions.contains(extra)) {
            actions[extra] = QJsonObject{{"shortcut", QString{}}};
            changed = true;
        }
    }
    if (!changed) return doc;
    auto result = doc;
    result["actions"] = actions;
    return result;
}

QJsonObject Settings::defaults() {
    const Settings initial;
    QJsonObject actions;
    int shortcut = 1;
    for (const auto& action : actionNames()) {
        actions[action] = QJsonObject{{"destination", "upload"}, {"profileId", QJsonValue::Null},
            {"shortcut", shortcut > 3 ? QString{} : QStringLiteral("Ctrl+Shift+%1").arg(shortcut)}};
        ++shortcut;
    }
    // Recording keeps following the region route; only its key is its own.
    actions[recordingActionName()] = QJsonObject{{"shortcut", QString{}}};
    actions[repeatActionName()] = QJsonObject{{"shortcut", QString{}}};
    actions[textActionName()] = QJsonObject{{"shortcut", QString{}}};
    actions[imageCopyActionName()] = QJsonObject{{"shortcut", QString{}}};
    actions[scrollEditActionName()] = QJsonObject{{"shortcut", QString{}}};
    for (const auto& extra : extraShortcutActionNames())
        actions[extra] = QJsonObject{{"shortcut", QString{}}};
    auto documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (documents.isEmpty()) documents = QDir::homePath();
    return {{"schemaVersion", 1}, {"actions", actions}, {"profiles", QJsonArray{}},
        {"archive", QJsonObject{{"keepUploads", false}, {"root", QDir(documents).filePath("put.gd")},
            {"folders", QJsonObject{{"images", QJsonValue::Null}, {"videos", QJsonValue::Null},
                {"text", QJsonValue::Null}, {"other", QJsonValue::Null}}}}},
        {"naming", QJsonObject{{"mode", "original"}, {"collisionPolicy", "rename"},
            {"fileTemplate", initial.fileTemplate},
            {"captureTemplate", initial.captureTemplate},
            {"imageTemplate", initial.imageTemplate},
            {"textTemplate", initial.textTemplate},
            {"recordingTemplate", initial.recordingTemplate}}},
        {"limits", QJsonObject{{"maxFiles", 100}, {"pendingOperations", 8}, {"concurrentUploads", initial.limits.concurrentUploads},
            {"maxFileBytes", "auto"}, {"maxBatchBytes", "auto"}, {"pendingArtifactBytes", "auto"},
            {"pendingImageBytes", initial.limits.pendingImageBytes},
            {"recordingAnimationSeconds", initial.limits.recordingAnimationSeconds},
            {"recordingAnimationEdge", initial.limits.recordingAnimationEdge},
            {"clipboardTextBytes", 16777216.0}, {"imagePixels", 100000000.0}, {"imageBytes", 536870912.0}}},
        {"retention", QJsonObject{{"failedArtifactDays", 7}, {"recentActivityLimit", 100},
            {"previewCacheBytes", 268435456.0}, {"historyRetentionDays", QJsonValue::Null}}},
        {"preferences", QJsonObject{{"scrollCaptureMaxHeight",30000},{"scrollCaptureFromTop",false},{"notifications", true}, {"launchAtLogin", false}, {"uploadClipboardBehavior", "each_link"}}}};
}

QJsonObject Settings::developmentTemplate() {
    auto document=defaults();
    document["profiles"]=QJsonArray{QJsonObject{{"id","development-s3"},{"label","put.gd development destination"},{"provider","s3"},
        {"settings",QJsonObject{{"bucket","put.gd"},{"region","us-east-2"},{"endpoint","https://s3.us-east-2.amazonaws.com"},{"objectPrefix",""},{"storageClass","STANDARD"},{"aclMode","public-read"},{"publicUrlBase","https://put.gd"},{"addressing","path"},{"connectTimeoutMs",5000},{"requestTimeoutMs",60000},{"lowSpeedBytesPerSecond",1},{"lowSpeedTimeSeconds",30}}},
        {"credentials",QJsonObject{{"mode","keychain"},{"reference","putgd/development-s3"}}}}};
    auto actions=document["actions"].toObject();for(const auto& name:actionNames()) {auto action=actions[name].toObject();action["profileId"]="development-s3";actions[name]=action;}document["actions"]=actions;return document;
}

Error Settings::validate(const QJsonObject& original, const ProfileValidator& validateProfile, const CredentialValidator& validateCredentials, bool allowLegacyShortcuts) {
    const auto doc = normalized(original);
    auto root=doc;root.remove("captureDefaults");
    if (!keys(root, {"schemaVersion", "actions", "profiles", "archive", "naming", "limits", "retention", "preferences"}))
        return invalid("/", "Configuration has missing or unsupported fields.");
    if (!integer(doc["schemaVersion"], 1, 1)) return invalid("/schemaVersion", "Unsupported configuration version.");
    if (!doc["profiles"].isArray() || doc["profiles"].toArray().size() > 32)
        return invalid("/profiles", "Profiles must be an array of at most 32 destinations.");
    QStringList profileIds;
    for (const auto& entry : doc["profiles"].toArray()) {
        if (!entry.isObject()) return invalid("/profiles", "Each profile must be an object.");
        const auto profile = entry.toObject();
        QStringList fields{"id", "label", "provider", "settings", "credentials"};
        if (profile.contains("encrypt")) fields.append("encrypt");
        if (profile.contains("otherUploads")) fields.append("otherUploads");
        if (!keys(profile, fields) ||
            !identifier(profile["id"]) || !text(profile["label"], 1, 128) ||
            !identifier(profile["provider"]) || !profile["settings"].isObject() || !profile["credentials"].isObject())
            return invalid("/profiles", "Profile fields or identifiers are invalid.");
        const auto id = profile["id"].toString();
        if (profileIds.contains(id)) return invalid("/profiles", "Profile identifiers must be unique.");
        profileIds.append(id);
        const auto credentials = profile["credentials"].toObject();
        if (!keys(credentials, {"mode", "reference"}) || !choice(credentials["mode"], {"keychain", "session"}) ||
            (credentials["mode"] == "keychain" && !text(credentials["reference"], 1, 256)) ||
            (credentials["mode"] == "session" && !credentials["reference"].isNull()))
            return invalid("/profiles/credentials", "Choose Save to keychain or Use for this session.");
        // Encrypted links (#2079): the destination's default, off unless set.
        if (profile.contains("encrypt")) {
            const auto encrypt = profile["encrypt"].toObject();
            const auto pass = encrypt["passphraseCredentials"].toObject();
            const bool passOk = keys(pass, {"mode", "reference"}) && choice(pass["mode"], {"keychain", "session"}) &&
                ((pass["mode"] == "keychain" && text(pass["reference"], 1, 256)) || (pass["mode"] == "session" && pass["reference"].isNull()));
            if (!profile["encrypt"].isObject() || !keys(encrypt, encrypt.contains("passphraseCredentials") ? QStringList{"mode", "passphraseCredentials"} : QStringList{"mode"}) || !choice(encrypt["mode"], {"off", "on", "passphrase"}) ||
                (encrypt["mode"] == "passphrase" && !passOk) || (encrypt.contains("passphraseCredentials") && !passOk))
                return invalid("/profiles/encrypt", "Choose Off, On or On with a passphrase for Encrypted links.");
            // Proton Drive is end-to-end encrypted already; Nextcloud, Google Drive, Dropbox, Catbox and
            // Litterbox links don't serve HTML pages directly, and Uguu servers refuse .html files by default. Mirrors those providers' encryptUnavailable
            // for a hand-edited file; every other surface asks the provider's capabilities.
            if (encrypt["mode"] != "off" && encryptRefusingProviders().contains(profile["provider"].toString()))
                return invalid("/profiles/encrypt", "This destination type can't encrypt links. Set Encrypted links to Off.");
            if (pass["mode"] == "keychain" && pass["reference"] == profile["credentials"].toObject()["reference"])
                return invalid("/profiles/encrypt", "The Encrypted links passphrase needs its own keychain reference, not the destination's.");
        }
        if (!validateProfile) return invalid("/profiles/provider", "Provider validation is unavailable.");
        // The refused destination, as the submitted document names it (#1675).
        if (auto error = validateProfile(profile["provider"].toString(), profile["settings"].toObject())) {
            error.details["profileId"] = profile["id"];
            error.details["profileLabel"] = profile["label"];
            return error;
        }
        if (validateCredentials)
            if (auto error = validateCredentials(profile["provider"].toString(), credentials)) return error;
    }
    // #2079: a Encrypted links passphrase has a keychain entry of its own: no destination's keys and no
    // other passphrase share it, or saving one would replace the other.
    {
        QStringList used;
        for (const auto& entry : doc["profiles"].toArray()) {
            const auto profile = entry.toObject();const auto credentials = profile["credentials"].toObject();
            if (credentials["mode"] == "keychain") used.append(credentials["reference"].toString());
        }
        for (const auto& entry : doc["profiles"].toArray()) {
            const auto pass = entry.toObject()["encrypt"].toObject()["passphraseCredentials"].toObject();
            if (pass["mode"] != "keychain") continue;
            if (used.contains(pass["reference"].toString())) return invalid("/profiles/encrypt", "The Encrypted links passphrase needs its own keychain reference, not another destination's.");
            used.append(pass["reference"].toString());
        }
    }
    // "Other uploads go to": a destination that takes only some files (an image host) names
    // another saved destination for the rest. One step only: the linked one has no link of its own.
    for (const auto& entry : doc["profiles"].toArray()) {
        const auto profile = entry.toObject();
        if (!profile.contains("otherUploads")) continue;
        const auto link = profile.value("otherUploads");
        if (!identifier(link) || !profileIds.contains(link.toString()) || link.toString() == profile.value("id").toString())
            return invalid("/profiles/otherUploads", "Other uploads go to must name another saved destination.");
        for (const auto& other : doc["profiles"].toArray())
            if (other.toObject().value("id") == link && other.toObject().contains("otherUploads"))
                return invalid("/profiles/otherUploads", "Other uploads go to must name a destination that doesn't send its own uploads elsewhere.");
    }
    if(doc.contains("captureDefaults")) {
        const auto output=doc["captureDefaults"].toObject();
        if(!doc["captureDefaults"].isObject()||!keys(output,{"destination","profileId","publicationMode"})||
           !choice(output["destination"],{"upload","local"})||!choice(output["publicationMode"],{"default","share","private"})||
           !(output["profileId"].isNull()||(identifier(output["profileId"])&&profileIds.contains(output["profileId"].toString()))))
            return invalid("/captureDefaults","Choose a valid default output and destination.");
    }
    auto definedActions = doc["actions"].toObject();
    const bool hasRecord = definedActions.contains(recordingActionName());
    definedActions.remove(recordingActionName());
    definedActions.remove(repeatActionName());
    definedActions.remove(textActionName());
    definedActions.remove(imageCopyActionName());
    definedActions.remove(scrollEditActionName());
    for (const auto& extra : extraShortcutActionNames()) definedActions.remove(extra);
    if (!doc["actions"].isObject() || !keys(definedActions, actionNames()))
        return invalid("/actions", "Define exactly region, window, desktop, clipboard, and optional edit, monitor, record, repeat, text, copyimage, scrolledit, regionencrypted, uploadfiles, uploadencrypted, album and albumimages actions.");
    auto validatedActions = actionNames();
    if (hasRecord) validatedActions.append(recordingActionName());
    validatedActions.append(repeatActionName());
    validatedActions.append(textActionName());
    validatedActions.append(imageCopyActionName());
    validatedActions.append(scrollEditActionName());
    validatedActions.append(extraShortcutActionNames());
    for (const auto& name : std::as_const(validatedActions)) {
        // A copy: operator[] on the temporary object would return a reference into it.
        const QJsonValue value = doc["actions"].toObject().value(name);
        const auto action = value.toObject();
        // Repeat last region is a key only: it always uses the region route.
        if (name == repeatActionName() && !(value.isObject() && keys(action, {"shortcut"})))
            return invalid("/actions/" + name, "Repeat last region only takes a hotkey. It uses the Capture region output.");
        // Copy text has no route: nothing but its hotkey is accepted.
        if (name == textActionName() && !(value.isObject() && keys(action, {"shortcut"})))
            return invalid("/actions/" + name, "Copy text only takes a hotkey and has no upload or local output.");
        if (name == imageCopyActionName() && !(value.isObject() && keys(action, {"shortcut"})))
            return invalid("/actions/" + name, "Copy image only takes a hotkey and has no upload or local output.");
        // Capture scrolling region & edit is a key only: it always uses the Capture region & edit output.
        if (name == scrollEditActionName() && !(value.isObject() && keys(action, {"shortcut"})))
            return invalid("/actions/" + name, "Capture scrolling region & edit only takes a hotkey. It uses the Capture region & edit output.");
        if (extraShortcutActionNames().contains(name) && !(value.isObject() && keys(action, {"shortcut"})))
            return invalid("/actions/" + name, actionLabel(name) + " only takes a hotkey.");
        // A shortcut-only record entry follows the region route.
        const bool inheritedRecord = (name == recordingActionName() || name == repeatActionName() || name == textActionName() || name == imageCopyActionName() || name == scrollEditActionName() || extraShortcutActionNames().contains(name)) && value.isObject() && keys(action, {"shortcut"});
        if (inheritedRecord) {
            if (!text(action["shortcut"], 0, 128)) return invalid("/actions/" + name, "Action fields or profile references are invalid.");
        } else if (!value.isObject() || !(keys(action, {"destination", "profileId", "shortcut"}) || keys(action, {"destination", "profileId", "shortcut", "publicationMode"})) ||
            !choice(action["destination"], {"upload", "local", "default"}) || !text(action["shortcut"], 0, 128) ||
            !(action["profileId"].isNull() || (identifier(action["profileId"]) && profileIds.contains(action["profileId"].toString()))))
            return invalid("/actions/" + name, "Action fields or profile references are invalid.");
        if(!inheritedRecord&&action["destination"]=="default"&&(!doc.contains("captureDefaults")||!action["profileId"].isNull()||action["publicationMode"].toString("default")!="default"))
            return invalid("/actions/"+name,"Inherited actions need capture defaults and no separate output values.");
        if(action.contains("publicationMode") && !choice(action["publicationMode"],{"default","share","private"}))
            return invalid("/actions/"+name+"/publicationMode","Choose default, share or private publication.");
        if (!action["shortcut"].toString().isEmpty()) {
            const auto shortcut = action["shortcut"].toString();
            const auto sequence = QKeySequence::fromString(shortcut, QKeySequence::PortableText);
            if (sequence.count() != 1 || sequence[0].key() == Qt::Key_unknown || sequence[0].key() == 0)
                return invalid("/actions/" + name + "/shortcut", "Hotkeys must contain one valid key combination.");
            if (!allowLegacyShortcuts) {
                if (auto error = validateShortcut(shortcut)) {
                    error.details["path"] = QStringLiteral("/actions/") + name + QStringLiteral("/shortcut");
                    return error;
                }
            }
        }
    }
    const auto archive = doc["archive"].toObject();
    if (!doc["archive"].isObject() || !keys(archive, {"keepUploads", "root", "folders"}) ||
        !archive["keepUploads"].isBool() || !folder(archive["root"], false) || !archive["folders"].isObject() ||
        !keys(archive["folders"].toObject(), {"images", "videos", "text", "other"}))
        return invalid("/archive", "Archive settings require an absolute default folder and four category overrides.");
    for (const auto& category : QStringList{"images", "videos", "text", "other"})
        if (!folder(archive["folders"].toObject()[category], true))
            return invalid("/archive/folders/" + category, "Folder overrides must be null or absolute paths.");
    const auto naming = doc["naming"].toObject();
    const QStringList templateKeys{"fileTemplate", "captureTemplate", "imageTemplate", "textTemplate", "recordingTemplate"};
    auto namingKeys = templateKeys;
    namingKeys.append({"mode", "collisionPolicy", "randomStyle", "randomLength", "randomUppercase", "randomDigits"});
    if (!doc["naming"].isObject() || !naming.contains("mode") || !naming.contains("collisionPolicy") ||
        !choice(naming["mode"], {"generated", "original", "template"}) || !choice(naming["collisionPolicy"], {"rename", "skip", "overwrite"}))
        return invalid("/naming", "Upload naming or collision policy is invalid.");
    for (auto field = naming.begin(); field != naming.end(); ++field)
        if (!namingKeys.contains(field.key())) return invalid("/naming", "Upload naming contains an unsupported field.");
    if (naming.contains("randomStyle") && !choice(naming["randomStyle"], {"uuid", "string"}))
        return invalid("/naming/randomStyle", "Choose uuid or string random names.");
    if (naming.contains("randomLength") && !integer(naming["randomLength"], 4, 64))
        return invalid("/naming/randomLength", "Random names are 4 to 64 characters long.");
    for (const auto& field : {QStringLiteral("randomUppercase"), QStringLiteral("randomDigits")})
        if (naming.contains(field) && !naming[field].isBool())
            return invalid("/naming/" + field, "Random name character choices are true or false.");
    for (const auto& field : templateKeys) {
        if (!naming.contains(field)) continue;
        if (!text(naming[field], 1, 4096)) return invalid("/naming/" + field, "Filename templates must be nonempty strings.");
        if (auto error = UploadNaming::validateTemplate(naming[field].toString()))
            return invalid("/naming/" + field, error.message);
    }
    const auto limits = doc["limits"].toObject();
    auto requiredLimits = limits;
    requiredLimits.remove("pendingImageBytes");
    requiredLimits.remove("recordingAnimationSeconds");
    requiredLimits.remove("recordingAnimationEdge");
    const QStringList limitKeys{"maxFiles", "pendingOperations", "concurrentUploads", "maxFileBytes", "maxBatchBytes",
        "pendingArtifactBytes", "clipboardTextBytes", "imagePixels", "imageBytes"};
    if (!doc["limits"].isObject() || !keys(requiredLimits, limitKeys)) return invalid("/limits", "Resource limit fields are incomplete.");
    if (limits.contains("pendingImageBytes") && !integer(limits["pendingImageBytes"], 1, 1099511627776LL))
        return invalid("/limits/pendingImageBytes", "The pending image budget must be a positive bounded integer.");
    if (limits.contains("recordingAnimationSeconds") && !integer(limits["recordingAnimationSeconds"], 1, 86400))
        return invalid("/limits/recordingAnimationSeconds", "Animated export duration must be 1 to 86400 seconds.");
    if (limits.contains("recordingAnimationEdge") && !integer(limits["recordingAnimationEdge"], 16, 16384))
        return invalid("/limits/recordingAnimationEdge", "Animated export size must be 16 to 16384 pixels.");
    for (const auto& key : limitKeys) {
        qint64 maximum = 1099511627776LL; // 1 TiB, well within exact JSON integer representation
        if (key == "maxFiles") maximum = 10000;
        if (key == "pendingOperations") maximum = 1024;
        if (key == "concurrentUploads") maximum = 32;
        if (key == "imagePixels") maximum = 1000000000;
        if (artifactByteLimitKeys().contains(key)) {
            if (!byteLimit(limits[key])) return invalid("/limits/" + key, ByteSize::labels("File, batch and queued-file limits must be a positive size up to 1 TiB, \"auto\" or null for no limit."));
            continue;
        }
        if (!integer(limits[key], 1, maximum)) return invalid("/limits/" + key, "Resource limits must be positive bounded integers.");
    }
    const auto retention = doc["retention"].toObject();
    QStringList retentionKeys{"failedArtifactDays", "recentActivityLimit", "previewCacheBytes", "historyRetentionDays"};
    for (const auto* optional : {"logDays", "logBytes"})
        if (retention.contains(optional)) retentionKeys.append(optional);
    if (!doc["retention"].isObject() || !keys(retention, retentionKeys) ||
        !integer(retention["failedArtifactDays"], 0, 36500) || !integer(retention["recentActivityLimit"], 1, 10000) ||
        !integer(retention["previewCacheBytes"], 0, 1099511627776LL) ||
        !(retention["historyRetentionDays"].isNull() || integer(retention["historyRetentionDays"], 1, 36500)))
        return invalid("/retention", "Retention limits are invalid. To turn off automatic expiry, change Keep history for to Forever (null in the configuration file).");
    if (retention.contains("logDays") && !integer(retention["logDays"], 1, 365))
        return invalid("/retention/logDays", "Log retention is 1 to 365 days.");
    if (retention.contains("logBytes") && !integer(retention["logBytes"], 1048576, 1073741824))
        return invalid("/retention/logBytes", ByteSize::labels("Log storage is 1 MiB to 1 GiB."));
    const auto preferences = doc["preferences"].toObject();
    QStringList preferenceKeys{"notifications", "launchAtLogin"};
    for (const auto* optional : {"scrollCaptureMaxHeight", "scrollCaptureFromTop", "scrollCaptureAutoScroll", "uploadClipboardBehavior", "linkFormat", "regionSelectionMode", "captureDelaySeconds", "captureDelayShortcuts", "recordingFrameRate", "recordingMicrophone", "recordingMicrophoneDevice", "recordingClickHighlights", "unlockCredentialsAtStartup", "editorRecentColors", "textRecognitionEngine", "textRecognitionLanguages", "quickRedactTerms", "quickRedactPatterns", "sensitiveTextCheck", "captureStyle", "diagnostics", "appearance", "updates", "fileManagerFolders", "fileManagerMenu", "unhingedMode"})
        if (preferences.contains(optional)) preferenceKeys.append(optional);
    if (!doc["preferences"].isObject() || !keys(preferences, preferenceKeys) ||
        !preferences["notifications"].isBool() || !preferences["launchAtLogin"].isBool())
        return invalid("/preferences", "Notifications and launch at login must be booleans.");
    if (preferences.contains("unlockCredentialsAtStartup") && !preferences["unlockCredentialsAtStartup"].isBool())
        return invalid("/preferences/unlockCredentialsAtStartup", "Unlocking saved credentials at startup must be true or false.");
    if (preferences.contains("editorRecentColors")) {
        const auto colors = preferences["editorRecentColors"];
        bool valid = colors.isArray() && colors.toArray().size() <= Settings::maximumRecentColors;
        static const QRegularExpression recentColor("^#[0-9a-f]{6}$");
        if (valid) for (const auto& color : colors.toArray())
            valid = valid && color.isString() && recentColor.match(color.toString()).hasMatch();
        if (!valid) return invalid("/preferences/editorRecentColors", "Recent editor colors are up to 6 lowercase #rrggbb values.");
    }
    if (preferences.contains("diagnostics")) {
        // debugLogging, and the folder Create diagnostics package last saved to (#122).
        const auto diagnostics = preferences["diagnostics"].toObject();
        const bool hasFolder = diagnostics.contains("packageFolder");
        if (!preferences["diagnostics"].isObject() || !keys(diagnostics, hasFolder ? QStringList{"debugLogging", "packageFolder"} : QStringList{"debugLogging"}) ||
            !diagnostics["debugLogging"].isBool() || (hasFolder && !folder(diagnostics["packageFolder"], true)))
            return invalid("/preferences/diagnostics", "Diagnostics preferences hold debugLogging (true or false) and an optional absolute packageFolder.");
    }
    if (preferences.contains("updates")) {
        // #293: both keys optional; check defaults to true, channel to "build".
        const auto updates = preferences["updates"].toObject();
        QStringList updateKeys;
        for (const auto* optional : {"check", "channel"}) if (updates.contains(optional)) updateKeys.append(optional);
        if (!preferences["updates"].isObject() || !keys(updates, updateKeys) || (updates.contains("check") && !updates["check"].isBool()) ||
            (updates.contains("channel") && !choice(updates["channel"], {"build", "stable", "nightly"})))
            return invalid("/preferences/updates", "Updates hold an optional check (true or false) and channel (build, stable or nightly).");
    }
    if (preferences.contains("appearance")) {
        // #60: the theme now; the accent and per-scheme overrides keep their
        // place for phase 2 and must stay at their built-in values until then.
        const auto appearance = preferences["appearance"].toObject();
        QStringList appearanceKeys{"theme"};
        for (const auto* optional : {"accent", "overrides"}) if (appearance.contains(optional)) appearanceKeys.append(optional);
        const auto overrides = appearance["overrides"].toObject();
        const bool overridesEmpty = !appearance.contains("overrides") ||
            (appearance["overrides"].isObject() && keys(overrides, {"dark", "light"}) && overrides["dark"].isObject() && overrides["light"].isObject() &&
             overrides["dark"].toObject().isEmpty() && overrides["light"].toObject().isEmpty());
        if (!preferences["appearance"].isObject() || !keys(appearance, appearanceKeys) || !choice(appearance["theme"], {"system", "dark", "light"}) ||
            (appearance.contains("accent") && !appearance["accent"].isNull()) || !overridesEmpty)
            return invalid("/preferences/appearance", "Appearance takes theme (system, dark or light). Accent must be null and overrides must be {\"dark\": {}, \"light\": {}} until custom colors are supported.");
    }
    if (preferences.contains("uploadClipboardBehavior") && !choice(preferences["uploadClipboardBehavior"], {"each_link", "list"}))
        return invalid("/preferences/uploadClipboardBehavior", "Choose each_link or list for upload clipboard behavior.");
    if (preferences.contains("linkFormat") && !choice(preferences["linkFormat"], {"link", "markdown", "html"}))
        return invalid("/preferences/linkFormat", "Choose link, markdown or html for the copied link format.");
    if (preferences.contains("scrollCaptureMaxHeight") && !integer(preferences["scrollCaptureMaxHeight"],2000,60000)) return invalid("/preferences/scrollCaptureMaxHeight", "Choose 2000 to 60000 pixels.");
    if (preferences.contains("scrollCaptureFromTop") && !preferences["scrollCaptureFromTop"].isBool()) return invalid("/preferences/scrollCaptureFromTop", "Choose true or false.");
    if (preferences.contains("scrollCaptureAutoScroll") && !preferences["scrollCaptureAutoScroll"].isBool()) return invalid("/preferences/scrollCaptureAutoScroll", "Choose true or false.");
    if (preferences.contains("regionSelectionMode") && !choice(preferences["regionSelectionMode"], {"live", "screenshot_first"}))
        return invalid("/preferences/regionSelectionMode", "Choose live or screenshot_first for region selection.");
    if (preferences.contains("captureDelaySeconds") && !(preferences["captureDelaySeconds"].isDouble() && integer(preferences["captureDelaySeconds"], 0, 10) && captureDelayChoices().contains(preferences["captureDelaySeconds"].toInt())))
        return invalid("/preferences/captureDelaySeconds", "Choose 0, 3, 5 or 10 seconds for the capture delay.");
    if (preferences.contains("captureDelayShortcuts") && !preferences["captureDelayShortcuts"].isBool())
        return invalid("/preferences/captureDelayShortcuts", "Delaying hotkey captures is true or false.");
    if (preferences.contains("recordingFrameRate") && !(integer(preferences["recordingFrameRate"], 30, 30) || integer(preferences["recordingFrameRate"], 60, 60)))
        return invalid("/preferences/recordingFrameRate", "Choose 30 or 60 frames per second for recordings.");
    if (preferences.contains("recordingMicrophone") && !preferences["recordingMicrophone"].isBool())
        return invalid("/preferences/recordingMicrophone", "The recording microphone toggle is true or false.");
    if (preferences.contains("recordingMicrophoneDevice") && !recording::validMicrophoneDevice(preferences["recordingMicrophoneDevice"]))
        return invalid("/preferences/recordingMicrophoneDevice", "The recording microphone must be an input device name of at most 256 characters. Leave it empty for System default.");
    if (preferences.contains("recordingClickHighlights") && !preferences["recordingClickHighlights"].isBool())
        return invalid("/preferences/recordingClickHighlights", "Click highlights in recordings are true or false.");
    if (preferences.contains("unhingedMode") && !preferences["unhingedMode"].isBool())
        return invalid("/preferences/unhingedMode", "Unhinged mode is true or false.");
    if (preferences.contains("fileManagerFolders") && !choice(preferences["fileManagerFolders"], {"zip", "files"}))
        return invalid("/preferences/fileManagerFolders", "Choose zip or files for folders uploaded from a file manager.");
    if (preferences.contains("fileManagerMenu") && !preferences["fileManagerMenu"].isBool())
        return invalid("/preferences/fileManagerMenu", "The file manager menu setting must be true or false.");
    if (preferences.contains("textRecognitionEngine") && !choice(preferences["textRecognitionEngine"], {"tesseract", "paddle"}))
        return invalid("/preferences/textRecognitionEngine", "Choose tesseract or paddle for the text recognition engine.");
    if (preferences.contains("textRecognitionLanguages")) {
        // Identifiers only: whether a language's data is installed is checked when a job loads it.
        const auto languages = preferences["textRecognitionLanguages"];
        QStringList identifiers;
        bool valid = languages.isArray();
        if (valid) for (const auto& language : languages.toArray()) { valid = valid && language.isString(); identifiers.append(language.toString()); }
        if (!valid || !textjob::validLanguages(identifiers))
            return invalid("/preferences/textRecognitionLanguages", "Text recognition languages are one to three different Tesseract language identifiers, such as eng or chi_sim.");
    }
    // #1618: Quick redact's saved words and patterns. Errors name the entry's position, never its text.
    if (preferences.contains("quickRedactTerms")) {
        const auto terms = preferences["quickRedactTerms"];
        const char* const wrong = "Quick redact words are an array of at most 200 entries, each one word or phrase of 1 to 100 characters on one line.";
        if (!terms.isArray() || terms.toArray().size() > textjob::maxRedactTerms) return invalid("/preferences/quickRedactTerms", wrong);
        int index = 0;
        for (const auto& term : terms.toArray()) {
            ++index;
            if (!term.isString()) return invalid("/preferences/quickRedactTerms", wrong);
            const auto problem = textjob::redactTermError(term.toString());
            if (!problem.isEmpty()) return invalid(QStringLiteral("/preferences/quickRedactTerms/%1").arg(index - 1), QStringLiteral("Word %1: %2").arg(index).arg(sentence(problem)));
        }
    }
    if (preferences.contains("quickRedactPatterns")) {
        const auto patterns = preferences["quickRedactPatterns"];
        const char* const wrong = "Quick redact patterns are an array of at most 50 regular expressions of up to 500 characters each.";
        if (!patterns.isArray() || patterns.toArray().size() > textjob::maxRedactPatterns) return invalid("/preferences/quickRedactPatterns", wrong);
        int index = 0;
        for (const auto& pattern : patterns.toArray()) {
            ++index;
            if (!pattern.isString()) return invalid("/preferences/quickRedactPatterns", wrong);
            const auto problem = quickRedactPatternError(pattern.toString());
            if (!problem.isEmpty()) return invalid(QStringLiteral("/preferences/quickRedactPatterns/%1").arg(index - 1), QStringLiteral("Pattern %1: %2").arg(index).arg(sentence(problem)));
        }
    }
    // #1893: capture style; absent means off.
    if (preferences.contains("captureStyle"))
        if (auto error = CaptureStyle::validate(preferences["captureStyle"])) return error;
    // #1804: the check before uploading and the Quick redact categories it looks for.
    // #1820: kinds gives each one off, warn or redact; categories is #1804's list, each one read as warn.
    if (preferences.contains("sensitiveTextCheck")) {
        const auto check = preferences["sensitiveTextCheck"].toObject();
        const char* const wrong = "The sensitive text check must be an object with enabled (true or false) and kinds, with each of email, phone, ip, card, key, name and list set to off, warn or redact. An older categories list (one to seven of those names) may stay beside it.";
        if (!preferences["sensitiveTextCheck"].isObject() || !check["enabled"].isBool() || !(check.contains("categories") || check.contains("kinds")))
            return invalid("/preferences/sensitiveTextCheck", wrong);
        for (auto it = check.begin(); it != check.end(); ++it)
            if (!QStringList{"enabled", "categories", "kinds"}.contains(it.key())) return invalid("/preferences/sensitiveTextCheck", wrong);
        if (check.contains("categories")) {
            if (!check["categories"].isArray()) return invalid("/preferences/sensitiveTextCheck/categories", wrong);
            const auto categories = check["categories"].toArray();
            if (categories.isEmpty() || categories.size() > sensitiveTextCategoryNames().size()) return invalid("/preferences/sensitiveTextCheck/categories", wrong);
            QStringList seen;
            for (const auto& category : categories) {
                if (!category.isString() || !sensitiveTextCategoryNames().contains(category.toString()) || seen.contains(category.toString()))
                    return invalid("/preferences/sensitiveTextCheck/categories", wrong);
                seen << category.toString();
            }
        }
        if (check.contains("kinds")) {
            if (!check["kinds"].isObject()) return invalid("/preferences/sensitiveTextCheck/kinds", wrong);
            const auto kinds = check["kinds"].toObject();
            for (auto it = kinds.begin(); it != kinds.end(); ++it)
                if (!sensitiveTextCategoryNames().contains(it.key()) || !QStringList{"off", "warn", "redact"}.contains(it.value().toString()))
                    return invalid(QStringLiteral("/preferences/sensitiveTextCheck/kinds/%1").arg(it.key()), wrong);
        }
    }
    return {};
}
QStringList Settings::sensitiveTextCategoryNames() { return {"email", "phone", "ip", "card", "key", "name", "list"}; }
QStringList Settings::defaultSensitiveTextCategories() { return {"card", "key", "list"}; }
QString Settings::sensitiveTextKind(const QJsonObject& check, const QString& category) {
    // A kind named in kinds is that; else #1804's categories list (each one there is warn), else the default list.
    const auto kinds = check["kinds"].toObject();
    if (kinds.contains(category)) return kinds[category].toString();
    QStringList listed;
    for (const auto& value : check["categories"].toArray()) listed.append(value.toString());
    if (!check.contains("categories")) listed = defaultSensitiveTextCategories();
    return listed.contains(category) ? QStringLiteral("warn") : QStringLiteral("off");
}

QJsonObject Settings::effectiveAction(const QJsonObject& original,const QString& name) {
    const auto doc=normalized(original);
    auto action=doc["actions"].toObject()[name].toObject();
    if((name==recordingActionName()||name==repeatActionName()||name==regionEncryptedActionName())&&!action.contains("destination")) {
        // A shortcut-only record, repeat or encrypted-region entry follows the region route with its own key.
        auto inherited=effectiveAction(doc,"region");
        inherited["shortcut"]=action["shortcut"];
        return inherited;
    }
    if(name==scrollEditActionName()) {
        // #2183: Capture scrolling region & edit follows the edit route with its own key.
        auto inherited=effectiveAction(doc,"edit");
        inherited["shortcut"]=action["shortcut"];
        return inherited;
    }
    if(action["destination"]=="default") {
        const auto output=doc["captureDefaults"].toObject();
        for(const auto& key:QStringList{"destination","profileId","publicationMode"})action[key]=output[key];
    }
    return action;
}

Settings Settings::fromValidated(const QJsonObject& original) {
    const auto doc = normalized(original);
    Settings settings;
    settings.document = doc;
    for (const auto& name : actionNames()) {
        const auto action = effectiveAction(doc,name);
        settings.actions.insert(name, {action["destination"].toString(), action["profileId"].toString(), action["shortcut"].toString(),action["publicationMode"].toString("default")});
    }
    // Recording follows the region route unless the document routes it itself (effectiveAction).
    const auto record = effectiveAction(doc, recordingActionName());
    settings.actions.insert(recordingActionName(), {record["destination"].toString(), record["profileId"].toString(), record["shortcut"].toString(), record["publicationMode"].toString("default")});
    const auto repeat = effectiveAction(doc, repeatActionName());
    settings.actions.insert(repeatActionName(), {repeat["destination"].toString(), repeat["profileId"].toString(), repeat["shortcut"].toString(), repeat["publicationMode"].toString("default")});
    // Route-free: no destination or profile, only the hotkey.
    settings.actions.insert(textActionName(), {QString{}, QString{}, doc["actions"].toObject()[textActionName()].toObject()["shortcut"].toString(), QStringLiteral("default")});
    settings.actions.insert(imageCopyActionName(), {QString{}, QString{}, doc["actions"].toObject().value(imageCopyActionName()).toObject().value("shortcut").toString(), QStringLiteral("default")});
    const auto scrollEdit = effectiveAction(doc, scrollEditActionName());
    settings.actions.insert(scrollEditActionName(), {scrollEdit["destination"].toString(), scrollEdit["profileId"].toString(), scrollEdit["shortcut"].toString(), scrollEdit["publicationMode"].toString("default")});
    const auto regionEncrypted = effectiveAction(doc, regionEncryptedActionName());
    settings.actions.insert(regionEncryptedActionName(), {regionEncrypted["destination"].toString(), regionEncrypted["profileId"].toString(), regionEncrypted["shortcut"].toString(), regionEncrypted["publicationMode"].toString("default")});
    for (const auto& extra : QStringList{uploadFilesActionName(), uploadEncryptedActionName(), albumActionName(), albumImagesActionName()})
        settings.actions.insert(extra, {QString{}, QString{}, doc["actions"].toObject().value(extra).toObject().value("shortcut").toString(), QStringLiteral("default")});
    for (const auto& entry : doc["profiles"].toArray()) settings.profiles.insert(entry.toObject()["id"].toString(), entry.toObject());
    const auto archive = doc["archive"].toObject();
    settings.archive.keepUploads = archive["keepUploads"].toBool();
    settings.archive.root = archive["root"].toString();
    const auto folders = archive["folders"].toObject();
    for (auto i = folders.begin(); i != folders.end(); ++i) settings.archive.folders.insert(i.key(), i.value().toString());
    const auto limits = doc["limits"].toObject();
    settings.limits.maxFiles = limits["maxFiles"].toInt();
    settings.limits.pendingOperations = limits["pendingOperations"].toInt();
    settings.limits.concurrentUploads = limits["concurrentUploads"].toInt();
    auto artifactLimit = [&](const char* key) {
        const auto value = limits[QLatin1String(key)];
        return value.isNull() || value.isString() ? ResourceLimits::unlimitedBytes : value.toInteger();
    };
    settings.limits.maxFileBytes = artifactLimit("maxFileBytes");
    settings.limits.maxBatchBytes = artifactLimit("maxBatchBytes");
    settings.limits.pendingArtifactBytes = artifactLimit("pendingArtifactBytes");
    settings.limits.pendingImageBytes = limits["pendingImageBytes"].toInteger(settings.limits.pendingImageBytes);
    settings.limits.recordingAnimationSeconds = limits["recordingAnimationSeconds"].toInteger(settings.limits.recordingAnimationSeconds);
    settings.limits.recordingAnimationEdge = limits["recordingAnimationEdge"].toInt(settings.limits.recordingAnimationEdge);
    settings.limits.clipboardTextBytes = limits["clipboardTextBytes"].toInteger();
    settings.limits.imagePixels = limits["imagePixels"].toInteger();
    settings.limits.imageBytes = limits["imageBytes"].toInteger();
    settings.namingMode = doc["naming"].toObject()["mode"].toString();
    settings.collisionPolicy = doc["naming"].toObject()["collisionPolicy"].toString();
    const auto naming = doc["naming"].toObject();
    settings.fileTemplate = naming["fileTemplate"].toString(settings.fileTemplate);
    settings.captureTemplate = naming["captureTemplate"].toString(settings.captureTemplate);
    settings.imageTemplate = naming["imageTemplate"].toString(settings.imageTemplate);
    settings.textTemplate = naming["textTemplate"].toString(settings.textTemplate);
    settings.recordingTemplate = naming["recordingTemplate"].toString(settings.recordingTemplate);
    settings.randomName.style = naming["randomStyle"].toString(settings.randomName.style);
    settings.randomName.length = naming["randomLength"].toInt(settings.randomName.length);
    settings.randomName.uppercase = naming["randomUppercase"].toBool(settings.randomName.uppercase);
    settings.randomName.digits = naming["randomDigits"].toBool(settings.randomName.digits);
    const auto retention = doc["retention"].toObject();
    settings.failedArtifactDays = retention["failedArtifactDays"].toInt();
    settings.recentActivityLimit = retention["recentActivityLimit"].toInt();
    settings.previewCacheBytes = retention["previewCacheBytes"].toInteger();
    settings.historyRetentionDays = retention["historyRetentionDays"].toInt();
    settings.logDays = retention["logDays"].toInt(14);
    settings.logBytes = retention["logBytes"].toInteger(52428800LL);
    settings.debugLogging = doc["preferences"].toObject()["diagnostics"].toObject()["debugLogging"].toBool();
    settings.uploadClipboardBehavior = doc["preferences"].toObject()["uploadClipboardBehavior"].toString("each_link");
    settings.linkFormat = doc["preferences"].toObject()["linkFormat"].toString("link");
    settings.scrollCaptureMaxHeight = doc["preferences"].toObject()["scrollCaptureMaxHeight"].toInt(30000);
    settings.scrollCaptureFromTop = doc["preferences"].toObject()["scrollCaptureFromTop"].toBool(false);
    settings.scrollCaptureAutoScroll = doc["preferences"].toObject()["scrollCaptureAutoScroll"].toBool(false);
    settings.regionSelectionMode = doc["preferences"].toObject()["regionSelectionMode"].toString("live");
    settings.recordingFrameRate = doc["preferences"].toObject()["recordingFrameRate"].toInt(30);
    settings.recordingMicrophone = doc["preferences"].toObject()["recordingMicrophone"].toBool(false);
    settings.recordingMicrophoneDevice = doc["preferences"].toObject()["recordingMicrophoneDevice"].toString();
    settings.recordingClickHighlights = doc["preferences"].toObject()["recordingClickHighlights"].toBool(false);
    settings.unhingedMode = doc["preferences"].toObject()["unhingedMode"].toBool(false);
    settings.captureDelaySeconds = doc["preferences"].toObject()["captureDelaySeconds"].toInt(0);
    settings.captureDelayShortcuts = doc["preferences"].toObject()["captureDelayShortcuts"].toBool(false);
    settings.appearanceTheme = doc["preferences"].toObject()["appearance"].toObject()["theme"].toString("system");
    settings.notifications = doc["preferences"].toObject()["notifications"].toBool();
    settings.launchAtLogin = doc["preferences"].toObject()["launchAtLogin"].toBool();
    settings.unlockCredentialsAtStartup = doc["preferences"].toObject()["unlockCredentialsAtStartup"].toBool(true);
    settings.checkForUpdates = doc["preferences"].toObject()["updates"].toObject()["check"].toBool(true);
    settings.updateChannel = doc["preferences"].toObject()["updates"].toObject()["channel"].toString("build");
    settings.fileManagerFolders = doc["preferences"].toObject()["fileManagerFolders"].toString("zip");
    settings.fileManagerMenu = doc["preferences"].toObject()["fileManagerMenu"].toBool(true);
    for (const auto& color : doc["preferences"].toObject()["editorRecentColors"].toArray()) settings.editorRecentColors.append(color.toString());
    settings.textRecognitionEngine = doc["preferences"].toObject()["textRecognitionEngine"].toString("tesseract");
    for (const auto& language : doc["preferences"].toObject()["textRecognitionLanguages"].toArray()) settings.textRecognitionLanguages.append(language.toString());
    // #1618: terms are trimmed and each exact repeat is dropped, in the order written.
    for (const auto& value : doc["preferences"].toObject()["quickRedactTerms"].toArray()) {
        const auto term = value.toString().trimmed();
        if (!term.isEmpty() && !settings.quickRedactTerms.contains(term)) settings.quickRedactTerms.append(term);
    }
    for (const auto& pattern : doc["preferences"].toObject()["quickRedactPatterns"].toArray()) if (!settings.quickRedactPatterns.contains(pattern.toString())) settings.quickRedactPatterns.append(pattern.toString());
    if (doc["preferences"].toObject().contains("captureStyle")) settings.captureStyle = CaptureStyle::fromJson(doc["preferences"].toObject()["captureStyle"].toObject());
    {
        const auto check = doc["preferences"].toObject()["sensitiveTextCheck"].toObject();
        settings.sensitiveTextCheck = check["enabled"].toBool(false);
        // In the editor's own order, whatever order they were saved in.
        for (const auto& category : sensitiveTextCategoryNames()) {
            const auto choice = sensitiveTextKind(check, category);
            if (choice != "off") settings.sensitiveTextCategories.append(category);
            if (choice == "redact") settings.sensitiveTextCover.append(category);
        }
    }
    return settings;
}
QJsonObject Settings::profileForDestination(const QJsonObject& destination, const QJsonArray& profiles) {
    const auto provider = destination["providerId"].toString(), id = destination["profileId"].toString();
    const auto recorded = destination["settings"].toObject();
    // Only services whose deletion addresses the object by bucket and key with the destination's
    // own credentials: a custom uploader's deletion URL or a Proton share is tied to an account
    // put.gd can't check, so those never move to another destination.
    // S3's addressing (path or virtual-hosted) decides the host a request goes to, so it is part of the place (#1778).
    static const QHash<QString, QStringList> place{{"s3", {"endpoint", "addressing", "bucket"}}, {"cloudflare-r2", {"accountId", "jurisdiction", "bucket"}},
                                                    {"backblaze-b2", {"apiUrl", "bucket"}}, {"gcs", {"apiUrl", "bucket"}},
                                                    {"google-drive", {"apiUrl", "accountId", "folderId"}},
                                                    {"dropbox", {"apiUrl", "accountId", "folderPath"}},
                                                    {"sftp", {"server", "user", "folder"}}};
    const auto value = [](const QJsonObject& settings, const QString& key) {
        auto text = settings[key].toString().trimmed();
        if (key == "folderPath") return text.toLower();
        if (key == "addressing") {
            // The addressing requests use, by the S3 driver's rule (s3VirtualAddressing in
            // src/storage/s3/PublicUrl.cpp): auto is virtual-hosted only on an amazonaws.com host for a
            // bucket without dots, so auto and path reach the same host elsewhere. Anything else never matches.
            if (text == "auto")
                return QUrl(settings["endpoint"].toString()).host().endsWith("amazonaws.com") && !settings["bucket"].toString().contains('.') ? QStringLiteral("virtual") : QStringLiteral("path");
            return text == "path" || text == "virtual" ? text : QString();
        }
        if (key == "endpoint" || key == "apiUrl") {
            // Scheme and host compare without case; port and path exactly as the provider uses them.
            QUrl url(text);
            if (!url.isValid() || url.host().isEmpty()) return text;
            // Encoded as sent: an escaped slash is not a path separator.
            auto path = url.path(QUrl::FullyEncoded);
            while (path.endsWith('/')) path.chop(1);
            // An IPv6 literal keeps its brackets, or [::1]:443 and [::1:443] would compare equal (#1778).
            auto host = url.host().toLower();
            if (host.contains(':')) host = "[" + host + "]";
            return url.scheme().toLower() + "://" + host + (url.port() < 0 ? QString() : ":" + QString::number(url.port())) + path;
        }
        return text;
    };
    for (const auto& entry : profiles) if (entry.toObject()["id"].toString() == id && entry.toObject()["provider"].toString() == provider) return entry.toObject();
    const auto keys = place.value(provider);
    if (keys.isEmpty()) return {};
    for (const auto& entry : profiles) {
        const auto profile = entry.toObject();
        if (profile["provider"].toString() != provider) continue;
        const auto settings = profile["settings"].toObject();
        if (std::all_of(keys.begin(), keys.end(), [&](const QString& key) {
                if (key == "folderPath")
                    return recorded[key].isString() && settings[key].isString() && value(recorded, key) == value(settings, key);
                return !value(recorded, key).isEmpty() && value(recorded, key) == value(settings, key);
            })) return profile;
    }
    return {};
}
Error Settings::reorderProfiles(const QJsonObject& document, const QJsonArray& order, QJsonObject& reordered) {
    const auto profiles = document["profiles"].toArray();
    QHash<QString, QJsonObject> byId;
    for (const auto& entry : profiles) byId.insert(entry.toObject()["id"].toString(), entry.toObject());
    QStringList seen, missing, extra, duplicate;
    for (const auto& value : order) {
        if (!value.isString()) return {"profile_order_invalid", "The order must be a list of destination IDs.", {}};
        const auto id = value.toString();
        if (seen.contains(id)) { if (!duplicate.contains(id)) duplicate.append(id); continue; }
        seen.append(id);
        if (!byId.contains(id)) extra.append(id);
    }
    for (const auto& entry : profiles) if (!seen.contains(entry.toObject()["id"].toString())) missing.append(entry.toObject()["id"].toString());
    if (!missing.isEmpty() || !extra.isEmpty() || !duplicate.isEmpty())
        return {"profile_order_invalid", "The order must list every destination ID exactly once.",
            {{"missing", QJsonArray::fromStringList(missing)}, {"extra", QJsonArray::fromStringList(extra)}, {"duplicate", QJsonArray::fromStringList(duplicate)}}};
    QJsonArray result;
    for (const auto& id : seen) result.append(byId.value(id));
    reordered = document;
    reordered["profiles"] = result;
    return {};
}
}
