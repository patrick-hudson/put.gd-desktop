#include "core/AnnotationDefaults.h"
#include "core/ByteSize.h"
#include "Settings.h"
#include "Shorteners.h"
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
#include "putgd/strings/core.h"

namespace putgd {
namespace {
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
QString Settings::shortenActionName() { return QStringLiteral("shorten"); }
QString Settings::albumImagesActionName() { return QStringLiteral("albumimages"); }
QStringList Settings::extraShortcutActionNames() { return {regionEncryptedActionName(), uploadFilesActionName(), uploadEncryptedActionName(), albumActionName(), albumImagesActionName(), shortenActionName()}; }
QStringList Settings::invocableActionNames() { return actionNames() << recordingActionName() << repeatActionName() << textActionName() << imageCopyActionName() << scrollEditActionName() << shortenActionName(); }
const QList<Settings::HotkeyGroup>& Settings::hotkeyGroups() {
    static const QList<HotkeyGroup> groups{
        {putgd::strings::core::settings::screen_capture(), {
            QStringLiteral("region"), QStringLiteral("window"), QStringLiteral("monitor"), QStringLiteral("desktop"),
            QStringLiteral("scroll"), repeatActionName(), QStringLiteral("edit"), scrollEditActionName(),
            regionEncryptedActionName(), recordingActionName()}},
        {putgd::strings::core::settings::copy_to_clipboard(), {textActionName(), imageCopyActionName(), shortenActionName()}},
        {putgd::strings::core::settings::upload(), {QStringLiteral("clipboard"), uploadFilesActionName(), uploadEncryptedActionName()}},
        {putgd::strings::core::settings::albums(), {albumActionName(), albumImagesActionName()}},
    };
    return groups;
}
const QList<Settings::Command>& Settings::actionTable() {
    static const QList<Command> table{
        {"region", putgd::strings::core::settings::capture_region(), putgd::strings::core::settings::capture_region(), 0, true},
        {"repeat", putgd::strings::core::settings::repeat_last_region(), {}, 0, false},
        {"window", putgd::strings::core::settings::capture_window(), putgd::strings::core::settings::window(), 0, true},
        {"monitor", putgd::strings::core::settings::capture_monitor(), putgd::strings::core::settings::monitor(), 0, true},
        {"desktop", putgd::strings::core::settings::capture_desktop(), putgd::strings::core::settings::desktop(), 0, true},
        {"scroll", putgd::strings::core::settings::capture_scrolling_region(), putgd::strings::core::settings::scrolling_region(), 0, true},
        {"edit", putgd::strings::core::settings::capture_region_edit(), putgd::strings::core::settings::capture_region_edit(), 1, true},
        {"scrolledit", putgd::strings::core::settings::capture_scrolling_region_edit(), {}, 1, false},
        {"record", putgd::strings::core::settings::record_screen(), putgd::strings::core::settings::record_screen(), 1, true},
        {"text", putgd::strings::core::settings::copy_text_from_region(), putgd::strings::core::settings::copy_text(), 2, false},
        {"copyimage", putgd::strings::core::settings::copy_image_from_region(), {}, 2, false},
        {"shorten", strings::core::shorteners::clipboard_action(), {}, 2, false},
        {"clipboard", putgd::strings::core::settings::upload_clipboard(), putgd::strings::core::settings::upload_clipboard(), 3, true},
        // Council 2026-12-02: tray rows and bar entries whose hotkey IDs are hyphen-free in hotkeyGroups().
        {"upload-files", putgd::strings::core::settings::upload_files(), {}, 3, false, false},
        {"album", putgd::strings::core::settings::make_an_album(), putgd::strings::core::settings::make_an_album(), 3, false, false},
        {"album-images", putgd::strings::core::settings::make_an_album_from_images(), {}, 3, false, false},
    };
    return table;
}
QString Settings::actionLabel(const QString& action) {
    for (const auto& c : actionTable()) if (c.action == action) return c.label;
    if (action == regionEncryptedActionName()) return putgd::strings::core::settings::capture_region_encrypted();
    if (action == uploadFilesActionName()) return putgd::strings::core::settings::upload_files();
    if (action == uploadEncryptedActionName()) return putgd::strings::core::settings::upload_encrypted_files();
    if (action == albumImagesActionName()) return putgd::strings::core::settings::make_an_album_from_images();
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
        return {QStringLiteral("shortcut_invalid"), putgd::strings::core::settings::hotkeys_must_contain_one_valid(), {}};
    const auto combo = sequence[0];
    const Qt::Key key = combo.key();
    const auto mods = combo.keyboardModifiers();
    if (key == Qt::Key_Tab || key == Qt::Key_Backtab || key == Qt::Key_Escape ||
        key == Qt::Key_Control || key == Qt::Key_Shift || key == Qt::Key_Alt || key == Qt::Key_Meta ||
        key == Qt::Key_AltGr || key == Qt::Key_Super_L || key == Qt::Key_Super_R ||
        key == Qt::Key_Hyper_L || key == Qt::Key_Hyper_R)
        // details.reason names the refusal for code that answers it in its own words (the Hotkeys recorder).
        return {QStringLiteral("shortcut_invalid"), putgd::strings::core::settings::that_key_cant_be_a(), {{"reason", "key_not_allowed"}}};
    const bool hasMainMod = mods.testFlag(Qt::ControlModifier) || mods.testFlag(Qt::AltModifier) || mods.testFlag(Qt::MetaModifier);
    if (!hasMainMod && !isBareOrShiftAllowedKey(key)) {
        auto keyText = QKeySequence(key).toString(QKeySequence::NativeText);
        if (keyText.isEmpty()) keyText = QKeySequence(key).toString(QKeySequence::PortableText);
        if (keyText.isEmpty()) keyText = putgd::strings::core::settings::that_key();
        return {QStringLiteral("shortcut_invalid"), putgd::strings::core::settings::add_ctrl_alt_meta_to(keyText), {}};
    }
    return {};
}
QStringList Settings::mainCaptureChoices() { return {"region", "edit", "window", "monitor", "desktop", "scroll"}; }
QList<int> Settings::captureDelayChoices() { return {0, 3, 5, 10}; }
bool Settings::delayableAction(const QString& action) { return QStringList{"region", "window", "monitor", "desktop", "repeat", "edit", "text", "copyimage"}.contains(action); }
bool Settings::delayableEditSource(const QString& source) { return QStringList{"region", "window", "desktop"}.contains(source); }

QString Settings::quickRedactPatternError(const QString& pattern) {
    const auto problem = textjob::redactPatternError(pattern);
    if (!problem.isEmpty()) return problem;
    if (QStringView(pattern).toUcs4().size() > textjob::maxRedactPatternLength) return putgd::strings::core::validation::pattern_too_long(textjob::maxRedactPatternLength);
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

// Neither says more than its absence does (#2803).
static void dropUnsetShorteners(QJsonObject& doc) {
    if (doc.value("shorteners").isArray() && doc.value("shorteners").toArray().isEmpty()) doc.remove("shorteners");
    if (doc.value("clipboardShortener").isNull()) doc.remove("clipboardShortener");
}

QJsonObject Settings::withoutUnsetKeys(const QJsonObject& original) {
    auto result = original;
    const QJsonObject unset{{"shortcut", QString{}}};
    auto actions = result.value("actions").toObject();
    // One whose default has a hotkey stays: without it, a cleared hotkey would come back.
    const auto initial = defaults().value("actions").toObject();
    const auto names = actions.keys();
    for (const auto& name : names) if (actions.value(name) == unset && initial.value(name) == unset) actions.remove(name);
    if (actions.size() != names.size()) result["actions"] = actions;
    dropUnsetShorteners(result);
    return result;
}

QJsonObject Settings::normalized(const QJsonObject& original) {
    auto doc = original;
    dropUnsetShorteners(doc);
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
            {"previewCacheBytes", 1073741824.0}, {"historyRetentionDays", QJsonValue::Null}}},
        {"preferences", QJsonObject{{"scrollCaptureMaxHeight",30000},{"scrollCaptureFromTop",false},{"notifications", true}, {"launchAtLogin", false}, {"uploadClipboardBehavior", "each_link"}}}};
}

QJsonObject Settings::developmentTemplate() {
    auto document=defaults();
    document["profiles"]=QJsonArray{QJsonObject{{"id","development-s3"},{"label",putgd::strings::core::settings::put_gd_development_destination()},{"provider","s3"},
        {"settings",QJsonObject{{"bucket","put.gd"},{"region","us-east-2"},{"endpoint","https://s3.us-east-2.amazonaws.com"},{"objectPrefix",""},{"storageClass","STANDARD"},{"aclMode","public-read"},{"publicUrlBase","https://put.gd"},{"addressing","path"},{"connectTimeoutMs",5000},{"requestTimeoutMs",60000},{"lowSpeedBytesPerSecond",1},{"lowSpeedTimeSeconds",30}}},
        {"credentials",QJsonObject{{"mode","keychain"},{"reference","putgd/development-s3"}}}}};
    auto actions=document["actions"].toObject();for(const auto& name:actionNames()) {auto action=actions[name].toObject();action["profileId"]="development-s3";actions[name]=action;}document["actions"]=actions;return document;
}

Error Settings::validate(const QJsonObject& original, const ProfileValidator& validateProfile, const CredentialValidator& validateCredentials, bool allowLegacyShortcuts) {
    const auto doc = normalized(original);
    auto root=doc;root.remove("captureDefaults");root.remove("shorteners");root.remove("clipboardShortener");
    if (!keys(root, {"schemaVersion", "actions", "profiles", "archive", "naming", "limits", "retention", "preferences"}))
        return invalid("/", putgd::strings::core::settings::configuration_has_missing_unsupported_fields());
    if (!integer(doc["schemaVersion"], 1, 1)) return invalid("/schemaVersion", putgd::strings::core::settings::unsupported_configuration_version());
    if (!doc["profiles"].isArray() || doc["profiles"].toArray().size() > 32)
        return invalid("/profiles", putgd::strings::core::settings::profiles_must_be_an_array());
    QStringList shortenerIds, shortenerNames;
    const auto definitions = doc["shorteners"].toArray();
    if ((doc.contains("shorteners") && !doc["shorteners"].isArray()) || definitions.size() > 32)
        return invalid("/shorteners", strings::core::shorteners::invalid());
    for (const auto& value : definitions) {
        const auto def = value.toObject();
        if (shorteners::retiredHost(def)) return invalid("/shorteners", strings::core::shorteners::retired_host());
        const auto name = def["label"].toString().trimmed().toCaseFolded();
        if (!identifier(def["id"]) || !text(def["label"], 1, 128) || !shorteners::valid(def) ||
            shortenerIds.contains(def["id"].toString()) || shortenerNames.contains(name))
            return invalid("/shorteners", strings::core::shorteners::invalid());
        shortenerIds.append(def["id"].toString());
        shortenerNames.append(name);
    }
    if (doc.contains("clipboardShortener") && !doc["clipboardShortener"].isNull() &&
        !shortenerIds.contains(doc["clipboardShortener"].toString()))
        return invalid("/clipboardShortener", strings::core::shorteners::missing());
    QStringList profileIds;
    for (const auto& entry : doc["profiles"].toArray()) {
        if (!entry.isObject()) return invalid("/profiles", putgd::strings::core::settings::each_profile_must_be_an());
        const auto profile = entry.toObject();
        QStringList fields{"id", "label", "provider", "settings", "credentials"};
        if (profile.contains("encrypt")) fields.append("encrypt");
        if (profile.contains("shortener")) {
            fields.append("shortener");
            if (!shortenerIds.contains(profile["shortener"].toString()) || !shorteners::eligible(profile))
                return invalid("/profiles/shortener", strings::core::shorteners::missing());
        }
        if (profile.contains("otherUploads")) fields.append("otherUploads");
        if (!keys(profile, fields) ||
            !identifier(profile["id"]) || !text(profile["label"], 1, 128) ||
            !identifier(profile["provider"]) || !profile["settings"].isObject() || !profile["credentials"].isObject())
            return invalid("/profiles", putgd::strings::core::settings::profile_fields_identifiers_are_invalid());
        const auto id = profile["id"].toString();
        if (profileIds.contains(id)) return invalid("/profiles", putgd::strings::core::settings::profile_identifiers_must_be_unique());
        profileIds.append(id);
        const auto credentials = profile["credentials"].toObject();
        for (const auto& ref : {credentials, profile["encrypt"].toObject()["passphraseCredentials"].toObject()})
            if (ref["reference"].toString().startsWith("putgd/shorteners/"))
                return invalid("/profiles/credentials", strings::core::shorteners::reserved());
        if (!keys(credentials, {"mode", "reference"}) || !choice(credentials["mode"], {"keychain", "session"}) ||
            (credentials["mode"] == "keychain" && !text(credentials["reference"], 1, 256)) ||
            (credentials["mode"] == "session" && !credentials["reference"].isNull()))
            return invalid("/profiles/credentials", putgd::strings::core::settings::choose_save_to_keychain_use());
        // Encrypted links (#2079): the destination's default, off unless set.
        if (profile.contains("encrypt")) {
            const auto encrypt = profile["encrypt"].toObject();
            const auto pass = encrypt["passphraseCredentials"].toObject();
            const bool passOk = keys(pass, {"mode", "reference"}) && choice(pass["mode"], {"keychain", "session"}) &&
                ((pass["mode"] == "keychain" && text(pass["reference"], 1, 256)) || (pass["mode"] == "session" && pass["reference"].isNull()));
            if (!profile["encrypt"].isObject() || !keys(encrypt, encrypt.contains("passphraseCredentials") ? QStringList{"mode", "passphraseCredentials"} : QStringList{"mode"}) || !choice(encrypt["mode"], {"off", "on", "passphrase"}) ||
                (encrypt["mode"] == "passphrase" && !passOk) || (encrypt.contains("passphraseCredentials") && !passOk))
                return invalid("/profiles/encrypt", putgd::strings::core::settings::choose_off_on_on_with());
            // Proton Drive is end-to-end encrypted already; Nextcloud, Google Drive, Dropbox, Catbox and
            // Litterbox links don't serve HTML pages directly, and Uguu servers refuse .html files by default. Mirrors those providers' encryptUnavailable
            // for a hand-edited file; every other surface asks the provider's capabilities.
            if (encrypt["mode"] != "off" && encryptRefusingProviders().contains(profile["provider"].toString()))
                return invalid("/profiles/encrypt", putgd::strings::core::settings::destination_type_cant_encrypt_links());
            if (pass["mode"] == "keychain" && pass["reference"] == profile["credentials"].toObject()["reference"])
                return invalid("/profiles/encrypt", putgd::strings::core::settings::the_encrypted_links_passphrase_needs());
        }
        if (!validateProfile) return invalid("/profiles/provider", putgd::strings::core::settings::provider_validation_is_unavailable());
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
            if (used.contains(pass["reference"].toString())) return invalid("/profiles/encrypt", putgd::strings::core::settings::passphrase_reference_conflict());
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
            return invalid("/profiles/otherUploads", putgd::strings::core::settings::other_uploads_go_to_must());
        for (const auto& other : doc["profiles"].toArray())
            if (other.toObject().value("id") == link && other.toObject().contains("otherUploads"))
                return invalid("/profiles/otherUploads", putgd::strings::core::settings::fallback_destination_type());
    }
    if(doc.contains("captureDefaults")) {
        const auto output=doc["captureDefaults"].toObject();
        if(!doc["captureDefaults"].isObject()||!keys(output,{"destination","profileId","publicationMode"})||
           !choice(output["destination"],{"upload","local"})||!choice(output["publicationMode"],{"default","share","private"})||
           !(output["profileId"].isNull()||(identifier(output["profileId"])&&profileIds.contains(output["profileId"].toString()))))
            return invalid("/captureDefaults",putgd::strings::core::settings::choose_a_valid_output_destination());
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
        return invalid("/actions", putgd::strings::core::settings::define_exactly_region_window_desktop());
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
            return invalid("/actions/" + name, putgd::strings::core::settings::repeat_last_region_only_takes());
        // Copy text has no route: nothing but its hotkey is accepted.
        if (name == textActionName() && !(value.isObject() && keys(action, {"shortcut"})))
            return invalid("/actions/" + name, putgd::strings::core::settings::copy_text_only_takes_a());
        if (name == imageCopyActionName() && !(value.isObject() && keys(action, {"shortcut"})))
            return invalid("/actions/" + name, putgd::strings::core::settings::copy_image_only_takes_a());
        // Capture scrolling region & edit is a key only: it always uses the Capture region & edit output.
        if (name == scrollEditActionName() && !(value.isObject() && keys(action, {"shortcut"})))
            return invalid("/actions/" + name, putgd::strings::core::settings::capture_scrolling_region_edit_only());
        if (extraShortcutActionNames().contains(name) && !(value.isObject() && keys(action, {"shortcut"})))
            return invalid("/actions/" + name, putgd::strings::core::settings::action_only_takes_hotkey(actionLabel(name)));
        // A shortcut-only record entry follows the region route.
        const bool inheritedRecord = (name == recordingActionName() || name == repeatActionName() || name == textActionName() || name == imageCopyActionName() || name == scrollEditActionName() || extraShortcutActionNames().contains(name)) && value.isObject() && keys(action, {"shortcut"});
        if (inheritedRecord) {
            if (!text(action["shortcut"], 0, 128)) return invalid("/actions/" + name, putgd::strings::core::settings::action_fields_profile_references_are());
        } else if (!value.isObject() || !(keys(action, {"destination", "profileId", "shortcut"}) || keys(action, {"destination", "profileId", "shortcut", "publicationMode"})) ||
            !choice(action["destination"], {"upload", "local", "default"}) || !text(action["shortcut"], 0, 128) ||
            !(action["profileId"].isNull() || (identifier(action["profileId"]) && profileIds.contains(action["profileId"].toString()))))
            return invalid("/actions/" + name, putgd::strings::core::settings::action_fields_profile_references_are());
        if(!inheritedRecord&&action["destination"]=="default"&&(!doc.contains("captureDefaults")||!action["profileId"].isNull()||action["publicationMode"].toString("default")!="default"))
            return invalid("/actions/"+name,putgd::strings::core::settings::inherited_actions_need_capture_defaults());
        if(action.contains("publicationMode") && !choice(action["publicationMode"],{"default","share","private"}))
            return invalid("/actions/"+name+"/publicationMode",putgd::strings::core::settings::choose_share_publication());
        if (!action["shortcut"].toString().isEmpty()) {
            const auto shortcut = action["shortcut"].toString();
            const auto sequence = QKeySequence::fromString(shortcut, QKeySequence::PortableText);
            if (sequence.count() != 1 || sequence[0].key() == Qt::Key_unknown || sequence[0].key() == 0)
                return invalid("/actions/" + name + "/shortcut", putgd::strings::core::settings::hotkeys_must_contain_one_valid());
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
        return invalid("/archive", putgd::strings::core::settings::archive_settings_require_an_absolute());
    for (const auto& category : QStringList{"images", "videos", "text", "other"})
        if (!folder(archive["folders"].toObject()[category], true))
            return invalid("/archive/folders/" + category, putgd::strings::core::settings::folder_overrides_must_be_null());
    const auto naming = doc["naming"].toObject();
    const QStringList templateKeys{"fileTemplate", "captureTemplate", "imageTemplate", "textTemplate", "recordingTemplate"};
    auto namingKeys = templateKeys;
    namingKeys.append({"mode", "collisionPolicy", "randomStyle", "randomLength", "randomUppercase", "randomDigits"});
    if (!doc["naming"].isObject() || !naming.contains("mode") || !naming.contains("collisionPolicy") ||
        !choice(naming["mode"], {"generated", "original", "template"}) || !choice(naming["collisionPolicy"], {"rename", "skip", "overwrite"}))
        return invalid("/naming", putgd::strings::core::settings::upload_naming_collision_policy_is());
    for (auto field = naming.begin(); field != naming.end(); ++field)
        if (!namingKeys.contains(field.key())) return invalid("/naming", putgd::strings::core::settings::upload_naming_contains_an_unsupported());
    if (naming.contains("randomStyle") && !choice(naming["randomStyle"], {"uuid", "string"}))
        return invalid("/naming/randomStyle", putgd::strings::core::settings::choose_uuid_string_random_names());
    if (naming.contains("randomLength") && !integer(naming["randomLength"], 4, 64))
        return invalid("/naming/randomLength", putgd::strings::core::settings::random_names_are_4_to());
    for (const auto& field : {QStringLiteral("randomUppercase"), QStringLiteral("randomDigits")})
        if (naming.contains(field) && !naming[field].isBool())
            return invalid("/naming/" + field, putgd::strings::core::settings::random_name_character_choices_are());
    for (const auto& field : templateKeys) {
        if (!naming.contains(field)) continue;
        if (!text(naming[field], 1, 4096)) return invalid("/naming/" + field, putgd::strings::core::settings::filename_templates_must_be_nonempty());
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
    if (!doc["limits"].isObject() || !keys(requiredLimits, limitKeys)) return invalid("/limits", putgd::strings::core::settings::resource_limit_fields_are_incomplete());
    if (limits.contains("pendingImageBytes") && !integer(limits["pendingImageBytes"], 1, 1099511627776LL))
        return invalid("/limits/pendingImageBytes", putgd::strings::core::settings::the_pending_image_budget_must());
    if (limits.contains("recordingAnimationSeconds") && !integer(limits["recordingAnimationSeconds"], 1, 86400))
        return invalid("/limits/recordingAnimationSeconds", putgd::strings::core::settings::animation_duration_range());
    if (limits.contains("recordingAnimationEdge") && !integer(limits["recordingAnimationEdge"], 16, 16384))
        return invalid("/limits/recordingAnimationEdge", putgd::strings::core::settings::animation_size_range());
    for (const auto& key : limitKeys) {
        qint64 maximum = 1099511627776LL; // 1 TiB, well within exact JSON integer representation
        if (key == "maxFiles") maximum = 10000;
        if (key == "pendingOperations") maximum = 1024;
        if (key == "concurrentUploads") maximum = 32;
        if (key == "imagePixels") maximum = 1000000000;
        if (artifactByteLimitKeys().contains(key)) {
            if (!byteLimit(limits[key])) return invalid("/limits/" + key, putgd::strings::core::settings::byte_limits_invalid());
            continue;
        }
        if (!integer(limits[key], 1, maximum)) return invalid("/limits/" + key, putgd::strings::core::settings::resource_limits_must_be_positive());
    }
    const auto retention = doc["retention"].toObject();
    QStringList retentionKeys{"failedArtifactDays", "recentActivityLimit", "previewCacheBytes", "historyRetentionDays"};
    for (const auto* optional : {"logDays", "logBytes", "keepHistoryThumbnails", "unlimitedPreviews"})
        if (retention.contains(optional)) retentionKeys.append(optional);
    if (!doc["retention"].isObject() || !keys(retention, retentionKeys) ||
        !integer(retention["failedArtifactDays"], 0, 36500) || !integer(retention["recentActivityLimit"], 1, 10000) ||
        (retention.contains("keepHistoryThumbnails") && !retention["keepHistoryThumbnails"].isBool()) ||
        (retention.contains("unlimitedPreviews") && !retention["unlimitedPreviews"].isBool()) ||
        !integer(retention["previewCacheBytes"], 0, 1099511627776LL) ||
        !(retention["historyRetentionDays"].isNull() || integer(retention["historyRetentionDays"], 1, 36500)))
        return invalid("/retention", putgd::strings::core::settings::retention_limits_are_invalid_to());
    if (retention.contains("logDays") && !integer(retention["logDays"], 1, 365))
        return invalid("/retention/logDays", putgd::strings::core::settings::log_retention_is_1_to());
    if (retention.contains("logBytes") && !integer(retention["logBytes"], 1048576, 1073741824))
        return invalid("/retention/logBytes", putgd::strings::core::settings::log_storage_invalid());
    const auto preferences = doc["preferences"].toObject();
    QStringList preferenceKeys{"notifications", "launchAtLogin"};
    for (const auto* optional : {"annotationDefaults", "historyPreviewQuality", "scrollCaptureMaxHeight", "scrollCaptureFromTop", "scrollCaptureAutoScroll", "uploadClipboardBehavior", "linkFormat", "mainCaptureAction", "regionSelectionMode", "captureDelaySeconds", "captureDelayShortcuts", "recordingFrameRate", "recordingMicrophone", "recordingMicrophoneDevice", "recordingClickHighlights", "unlockCredentialsAtStartup", "editorRecentColors", "textRecognitionEngine", "textRecognitionLanguages", "quickRedactTerms", "quickRedactPatterns", "sensitiveTextCheck", "captureStyle", "diagnostics", "appearance", "updates", "fileManagerFolders", "fileManagerMenu", "commandLineTools", "unhingedMode"})
        if (preferences.contains(optional)) preferenceKeys.append(optional);
    if (!doc["preferences"].isObject() || !keys(preferences, preferenceKeys) ||
        !preferences["notifications"].isBool() || !preferences["launchAtLogin"].isBool())
        return invalid("/preferences", putgd::strings::core::settings::notifications_launch_at_login_must());
    if (preferences.contains("unlockCredentialsAtStartup") && !preferences["unlockCredentialsAtStartup"].isBool())
        return invalid("/preferences/unlockCredentialsAtStartup", putgd::strings::core::settings::unlocking_saved_credentials_at_startup());
    if (!annotationDefaults::valid(preferences["annotationDefaults"]))
        return invalid("/preferences/annotationDefaults", strings::core::settings::invalid_annotation_defaults());
    if (preferences.contains("editorRecentColors")) {
        const auto colors = preferences["editorRecentColors"];
        bool valid = colors.isArray() && colors.toArray().size() <= Settings::maximumRecentColors;
        static const QRegularExpression recentColor("^#[0-9a-f]{6}$");
        if (valid) for (const auto& color : colors.toArray())
            valid = valid && color.isString() && recentColor.match(color.toString()).hasMatch();
        if (!valid) return invalid("/preferences/editorRecentColors", putgd::strings::core::settings::recent_editor_colors_are_up());
    }
    if (preferences.contains("diagnostics")) {
        // debugLogging, and the folder Create diagnostics package last saved to (#122).
        const auto diagnostics = preferences["diagnostics"].toObject();
        const bool hasFolder = diagnostics.contains("packageFolder");
        if (!preferences["diagnostics"].isObject() || !keys(diagnostics, hasFolder ? QStringList{"debugLogging", "packageFolder"} : QStringList{"debugLogging"}) ||
            !diagnostics["debugLogging"].isBool() || (hasFolder && !folder(diagnostics["packageFolder"], true)))
            return invalid("/preferences/diagnostics", putgd::strings::core::settings::diagnostics_preferences_hold_debuglogging_an());
    }
    if (preferences.contains("updates")) {
        // #293: every key optional; check and versionCount default to true, channel to "build".
        const auto updates = preferences["updates"].toObject();
        QStringList updateKeys;
        for (const auto* optional : {"check", "channel", "versionCount"}) if (updates.contains(optional)) updateKeys.append(optional);
        if (!preferences["updates"].isObject() || !keys(updates, updateKeys) || (updates.contains("check") && !updates["check"].isBool()) ||
            (updates.contains("versionCount") && !updates["versionCount"].isBool()) ||
            (updates.contains("channel") && !choice(updates["channel"], {"build", "stable", "nightly"})))
            return invalid("/preferences/updates", putgd::strings::core::settings::updates_hold_an_optional_check());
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
            return invalid("/preferences/appearance", putgd::strings::core::settings::appearance_takes_theme_system_dark());
    }
    if (preferences.contains("uploadClipboardBehavior") && !choice(preferences["uploadClipboardBehavior"], {"each_link", "list"}))
        return invalid("/preferences/uploadClipboardBehavior", putgd::strings::core::settings::choose_each_link_list_upload());
    if (preferences.contains("linkFormat") && !choice(preferences["linkFormat"], {"link", "markdown", "html"}))
        return invalid("/preferences/linkFormat", putgd::strings::core::settings::choose_link_markdown_html_the());
    if (preferences.contains("scrollCaptureMaxHeight") && !integer(preferences["scrollCaptureMaxHeight"],2000,60000)) return invalid("/preferences/scrollCaptureMaxHeight", putgd::strings::core::settings::choose_2000_to_60000_pixels());
    if (preferences.contains("scrollCaptureFromTop") && !preferences["scrollCaptureFromTop"].isBool()) return invalid("/preferences/scrollCaptureFromTop", putgd::strings::core::settings::choose());
    if (preferences.contains("scrollCaptureAutoScroll") && !preferences["scrollCaptureAutoScroll"].isBool()) return invalid("/preferences/scrollCaptureAutoScroll", putgd::strings::core::settings::choose());
    if (preferences.contains("mainCaptureAction") && !choice(preferences["mainCaptureAction"], mainCaptureChoices()))
        return invalid("/preferences/mainCaptureAction", putgd::strings::core::settings::choose_main_capture());
    if (preferences.contains("regionSelectionMode") && !choice(preferences["regionSelectionMode"], {"live", "screenshot_first"}))
        return invalid("/preferences/regionSelectionMode", putgd::strings::core::settings::choose_live_screenshot_first_region());
    if (preferences.contains("captureDelaySeconds") && !(preferences["captureDelaySeconds"].isDouble() && integer(preferences["captureDelaySeconds"], 0, 10) && captureDelayChoices().contains(preferences["captureDelaySeconds"].toInt())))
        return invalid("/preferences/captureDelaySeconds", putgd::strings::core::settings::capture_delay_choices());
    if (preferences.contains("captureDelayShortcuts") && !preferences["captureDelayShortcuts"].isBool())
        return invalid("/preferences/captureDelayShortcuts", putgd::strings::core::settings::delaying_hotkey_captures_is());
    if (preferences.contains("recordingFrameRate") && !(integer(preferences["recordingFrameRate"], 30, 30) || integer(preferences["recordingFrameRate"], 60, 60)))
        return invalid("/preferences/recordingFrameRate", putgd::strings::core::settings::choose_30_60_frames_per());
    if (preferences.contains("recordingMicrophone") && !preferences["recordingMicrophone"].isBool())
        return invalid("/preferences/recordingMicrophone", putgd::strings::core::settings::the_recording_microphone_toggle_is());
    if (preferences.contains("recordingMicrophoneDevice") && !recording::validMicrophoneDevice(preferences["recordingMicrophoneDevice"]))
        return invalid("/preferences/recordingMicrophoneDevice", putgd::strings::core::settings::the_recording_microphone_must_be());
    if (preferences.contains("recordingClickHighlights") && !preferences["recordingClickHighlights"].isBool())
        return invalid("/preferences/recordingClickHighlights", putgd::strings::core::settings::click_highlights_in_recordings_are());
    if (preferences.contains("historyPreviewQuality") && !choice(preferences["historyPreviewQuality"], {"low", "high"}))
        return invalid("/preferences/historyPreviewQuality", putgd::strings::core::settings::choose_preview_quality());
    if (preferences.contains("unhingedMode") && !preferences["unhingedMode"].isBool())
        return invalid("/preferences/unhingedMode", putgd::strings::core::settings::unhinged_mode_is());
    if (preferences.contains("fileManagerFolders") && !choice(preferences["fileManagerFolders"], {"zip", "files"}))
        return invalid("/preferences/fileManagerFolders", putgd::strings::core::settings::choose_zip_files_folders_uploaded());
    if (preferences.contains("fileManagerMenu") && !preferences["fileManagerMenu"].isBool())
        return invalid("/preferences/fileManagerMenu", putgd::strings::core::settings::the_file_manager_menu_setting());
    if (preferences.contains("commandLineTools") && !preferences["commandLineTools"].isBool())
        return invalid("/preferences/commandLineTools", putgd::strings::core::settings::the_command_line_tools_setting());
    if (preferences.contains("textRecognitionEngine") && !choice(preferences["textRecognitionEngine"], {"tesseract", "paddle"}))
        return invalid("/preferences/textRecognitionEngine", putgd::strings::core::settings::choose_tesseract_paddle_the_text());
    if (preferences.contains("textRecognitionLanguages")) {
        // Identifiers only: whether a language's data is installed is checked when a job loads it.
        const auto languages = preferences["textRecognitionLanguages"];
        QStringList identifiers;
        bool valid = languages.isArray();
        if (valid) for (const auto& language : languages.toArray()) { valid = valid && language.isString(); identifiers.append(language.toString()); }
        if (!valid || !textjob::validLanguages(identifiers))
            return invalid("/preferences/textRecognitionLanguages", putgd::strings::core::settings::text_recognition_languages_are_one());
    }
    // #1618: Quick redact's saved words and patterns. Errors name the entry's position, never its text.
    if (preferences.contains("quickRedactTerms")) {
        const auto terms = preferences["quickRedactTerms"];
        const auto wrong = putgd::strings::core::settings::quick_redact_words_invalid();
        if (!terms.isArray() || terms.toArray().size() > textjob::maxRedactTerms) return invalid("/preferences/quickRedactTerms", wrong);
        int index = 0;
        for (const auto& term : terms.toArray()) {
            ++index;
            if (!term.isString()) return invalid("/preferences/quickRedactTerms", wrong);
            const auto problem = textjob::redactTermError(term.toString());
            if (!problem.isEmpty()) return invalid(QStringLiteral("/preferences/quickRedactTerms/%1").arg(index - 1), putgd::strings::core::settings::word_index_problem(index, problem));
        }
    }
    if (preferences.contains("quickRedactPatterns")) {
        const auto patterns = preferences["quickRedactPatterns"];
        const auto wrong = putgd::strings::core::settings::quick_redact_patterns_invalid();
        if (!patterns.isArray() || patterns.toArray().size() > textjob::maxRedactPatterns) return invalid("/preferences/quickRedactPatterns", wrong);
        int index = 0;
        for (const auto& pattern : patterns.toArray()) {
            ++index;
            if (!pattern.isString()) return invalid("/preferences/quickRedactPatterns", wrong);
            const auto problem = quickRedactPatternError(pattern.toString());
            if (!problem.isEmpty()) return invalid(QStringLiteral("/preferences/quickRedactPatterns/%1").arg(index - 1), putgd::strings::core::settings::pattern_index_problem(index, problem));
        }
    }
    // #1893: capture style; absent means off.
    if (preferences.contains("captureStyle"))
        if (auto error = CaptureStyle::validate(preferences["captureStyle"])) return error;
    // #1804: the check before uploading and the Quick redact categories it looks for.
    // #1820: kinds gives each one off, warn or redact; categories is #1804's list, each one read as warn.
    if (preferences.contains("sensitiveTextCheck")) {
        const auto check = preferences["sensitiveTextCheck"].toObject();
        const auto wrong = putgd::strings::core::settings::sensitive_text_check_invalid();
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
    for (const auto& extra : QStringList{uploadFilesActionName(), uploadEncryptedActionName(), albumActionName(), albumImagesActionName(), shortenActionName()})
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
    settings.highResolutionPreviews = doc["preferences"].toObject()["historyPreviewQuality"] != "low";
    settings.previewCacheBytes = retention["previewCacheBytes"].toInteger();
    settings.keepHistoryThumbnails = retention["keepHistoryThumbnails"].toBool(true);
    if (settings.previewCacheBytes && retention["unlimitedPreviews"].toBool())
        settings.previewCacheBytes = std::numeric_limits<qint64>::max();
    settings.historyRetentionDays = retention["historyRetentionDays"].toInt();
    settings.logDays = retention["logDays"].toInt(14);
    settings.logBytes = retention["logBytes"].toInteger(52428800LL);
    settings.debugLogging = doc["preferences"].toObject()["diagnostics"].toObject()["debugLogging"].toBool();
    settings.uploadClipboardBehavior = doc["preferences"].toObject()["uploadClipboardBehavior"].toString("each_link");
    settings.linkFormat = doc["preferences"].toObject()["linkFormat"].toString("link");
    settings.scrollCaptureMaxHeight = doc["preferences"].toObject()["scrollCaptureMaxHeight"].toInt(30000);
    settings.scrollCaptureFromTop = doc["preferences"].toObject()["scrollCaptureFromTop"].toBool(false);
    settings.scrollCaptureAutoScroll = doc["preferences"].toObject()["scrollCaptureAutoScroll"].toBool(false);
    settings.mainCaptureAction = doc["preferences"].toObject()["mainCaptureAction"].toString("region");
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
    settings.sendVersionCount = doc["preferences"].toObject()["updates"].toObject()["versionCount"].toBool(true);
    settings.fileManagerFolders = doc["preferences"].toObject()["fileManagerFolders"].toString("zip");
    settings.fileManagerMenu = doc["preferences"].toObject()["fileManagerMenu"].toBool(true);
    settings.commandLineTools = doc["preferences"].toObject()["commandLineTools"].toBool(true);
    settings.annotationDefaults = doc["preferences"].toObject()["annotationDefaults"].toObject();
    for (const auto& color : doc["preferences"].toObject()["editorRecentColors"].toArray()) settings.editorRecentColors.append(color.toString());
    settings.textRecognitionEngine = doc["preferences"].toObject()["textRecognitionEngine"].toString("paddle");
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
        if (!value.isString()) return {"profile_order_invalid", putgd::strings::core::settings::the_order_must_be_a(), {}};
        const auto id = value.toString();
        if (seen.contains(id)) { if (!duplicate.contains(id)) duplicate.append(id); continue; }
        seen.append(id);
        if (!byId.contains(id)) extra.append(id);
    }
    for (const auto& entry : profiles) if (!seen.contains(entry.toObject()["id"].toString())) missing.append(entry.toObject()["id"].toString());
    if (!missing.isEmpty() || !extra.isEmpty() || !duplicate.isEmpty())
        return {"profile_order_invalid", putgd::strings::core::settings::the_order_must_list_every(),
            {{"missing", QJsonArray::fromStringList(missing)}, {"extra", QJsonArray::fromStringList(extra)}, {"duplicate", QJsonArray::fromStringList(duplicate)}}};
    QJsonArray result;
    for (const auto& id : seen) result.append(byId.value(id));
    reordered = document;
    reordered["profiles"] = result;
    return {};
}
}
