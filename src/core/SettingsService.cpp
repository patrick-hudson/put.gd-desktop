#include "core/ByteSize.h"
#include "SettingsService.h"
#include "AnnotationDefaults.h"
#include "Log.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QSaveFile>
#include <QPointer>
#include <QRegularExpression>
#include <algorithm>
#include "putgd/strings/core.h"

namespace putgd {
namespace {
constexpr qint64 maximumConfigBytes = 1024 * 1024;
QString revisionOf(const QByteArray& bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}
Error readConfig(const QString& path, QByteArray& bytes, bool& exists) {
    exists = QFile::exists(path);
    if (!exists) return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {"config_unreadable", putgd::strings::core::settings_service::cannot_read_the_configuration_file(), {}};
    if (file.size() > maximumConfigBytes) return {"config_too_large", putgd::strings::core::settings_service::configuration_too_large(), {}};
    bytes = file.read(maximumConfigBytes + 1);
    if (file.error() != QFile::NoError) return {"config_unreadable", putgd::strings::core::settings_service::cannot_read_the_configuration_file(), {}};
    if (bytes.size() > maximumConfigBytes) return {"config_too_large", putgd::strings::core::settings_service::configuration_too_large(), {}};
    return {};
}
QJsonObject overlay(const QJsonObject& original, const QJsonObject& patch) {
    auto result = original;
    for (auto i = patch.begin(); i != patch.end(); ++i) {
        if (i.value().isObject()) result[i.key()] = overlay(result[i.key()].toObject(), i.value().toObject());
        else result[i.key()] = i.value();
    }
    return result;
}
// The patch API accepts a one-shot action in place of a single editor profile.
// Only resolved values enter the saved document, just like the Settings controls.
QJsonObject applyPatch(const QJsonObject& original, const QJsonObject& patch) {
    auto result = overlay(original, patch);
    const auto actions = patch["preferences"].toObject()["annotationDefaults"].toObject();
    if (actions.size() != 1) return result;
    const auto editor = actions.begin().key();
    if (editor != "photo" && editor != "video") return result;
    auto profiles = original["preferences"].toObject()["annotationDefaults"].toObject();
    if (actions[editor] == "reset") profiles.remove(editor);
    else if (actions[editor] == "mirror") annotationDefaults::mirror(profiles, editor == "video");
    else return result;
    auto preferences = result["preferences"].toObject();
    preferences["annotationDefaults"] = profiles;
    result["preferences"] = preferences;
    return result;
}
// Whether put.gd can load these bytes. `candidate` is the document they hold.
Error parseConfig(const QByteArray& bytes, const ProfileValidator& validator, const CredentialValidator& credentialValidator, QJsonObject& candidate) {
    QJsonParseError parseError;
    const auto json = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !json.isObject())
        return {"config_invalid", putgd::strings::core::settings_service::configuration_must_be_a_valid(), {{"offset", parseError.offset}}};
    candidate = json.object();
    // Retire the old layout choice only on disk input. Keep the revision
    // of the original bytes so the next ordinary save remains guarded.
    auto preferences = candidate["preferences"].toObject();
    if (preferences.value("silverUi").isBool()) {
        preferences.remove("silverUi");
        candidate["preferences"] = preferences;
    }
    return Settings::validate(candidate, validator, credentialValidator, true);
}
struct LoadedSettings { QJsonObject candidate; QString revision; Error error; };
LoadedSettings loadValidated(const QString& path,const ProfileValidator& validator,const CredentialValidator& credentialValidator) {
    LoadedSettings loaded;
    QByteArray bytes;
    bool exists = false;
    auto error = readConfig(path, bytes, exists);
    loaded.revision = exists && !error ? revisionOf(bytes) : QString{};
    if (!error && !exists) error = {"config_missing", putgd::strings::core::settings_service::choose_restore_a_configuration_in(), {}};
    QJsonObject candidate;
    if (!error) error = parseConfig(bytes, validator, credentialValidator, candidate);
    loaded.candidate=candidate;loaded.error=error;return loaded;
}
// A destination keeps the rules it was saved under while the file holds it with the same id,
// provider and settings, so fixing one destination or any other setting never needs every
// other one fixed first. Any other destination, a copy under a new id included, meets
// today's rules. `current` is the file as the revision check read it.
// Already-saved legacy hotkeys (such as a bare letter) keep working while unchanged; any new
// or changed hotkey must pass Settings::validateShortcut.
Error currentRules(const QJsonObject& proposed,const QByteArray& current,const ProfileValidator& validator) {
    const auto savedDoc = Settings::normalized(QJsonDocument::fromJson(current).object());
    const auto proposedDoc = Settings::normalized(proposed);
    if (validator) {
        QHash<QString,QJsonObject> saved;
        for(const auto& entry:savedDoc["profiles"].toArray())
            saved.insert(entry.toObject()["id"].toString(),entry.toObject());
        for(const auto& entry:proposedDoc["profiles"].toArray()) {
            const auto profile=entry.toObject();const auto kept=saved.value(profile["id"].toString());
            if(!kept.isEmpty()&&kept["provider"]==profile["provider"]&&kept["settings"]==profile["settings"])continue;
            if(auto error=validator(profile["provider"].toString(),profile["settings"].toObject())){error.details["profileId"]=profile["id"];error.details["profileLabel"]=profile["label"];return error;}
        }
    }
    const auto savedActions = savedDoc["actions"].toObject();
    const auto proposedActions = proposedDoc["actions"].toObject();
    for (const auto& name : Settings::shortcutOrder()) {
        const auto next = proposedActions[name].toObject()["shortcut"].toString();
        const auto kept = savedActions[name].toObject()["shortcut"].toString();
        if (next.isEmpty() || (!current.isEmpty() && next == kept)) continue;
        if (auto error = Settings::validateShortcut(next)) {
            error.details["path"] = QStringLiteral("/actions/") + name + QStringLiteral("/shortcut");
            return error;
        }
    }
    return {};
}
// #2803: put.gd copies the configuration beside itself before a save replaces one it can't load,
// and before a switch to an older version, whose next save may replace it. `kind` says which, and
// each kind keeps its newest few. All of this runs with the configuration locked.
constexpr int maximumCopies = 5;
const auto unreadableCopy = QStringLiteral("unreadable");
const auto olderVersionCopy = QStringLiteral("before-older-version");
// The copies put.gd made, oldest first. A name of the user's own never counts as one.
QFileInfoList configCopies(const QDir& folder, const QString& kind) {
    const QRegularExpression name(QStringLiteral("\\Aconfig\\.%1-[0-9]{8}-[0-9]{6}-[0-9]{3}\\.json\\z").arg(kind));
    QFileInfoList copies;
    const auto files = folder.entryInfoList({QStringLiteral("config.%1-*.json").arg(kind)}, QDir::Files | QDir::Hidden | QDir::NoSymLinks, QDir::Name);
    for (const auto& info : files) if (name.match(info.fileName()).hasMatch()) copies.append(info);
    std::stable_sort(copies.begin(), copies.end(), [](const QFileInfo& a, const QFileInfo& b) { return a.lastModified() < b.lastModified(); });
    return copies;
}
// Copies the exact bytes, owner-only, and names the copy in `kept`. One that already holds them is
// used again and counts as new. False when there is no copy, so the caller must stop.
bool copyConfig(const QString& path, const QString& kind, const QByteArray& bytes, QString& kept) {
    constexpr auto ownerOnly = QFile::ReadOwner | QFile::WriteOwner;
    const QDir folder(QFileInfo(path).absolutePath());
    const auto copies = configCopies(folder, kind);
    // Newer than every other copy, also within one millisecond or after the clock went back.
    const auto keep = [&](const QString& file) {
        auto time = QDateTime::currentDateTimeUtc();
        if (!copies.isEmpty()) time = qMax(time, copies.last().lastModified().toUTC().addMSecs(1));
        QFile copy(file);
        if (copy.open(QIODevice::ReadOnly)) copy.setFileTime(time, QFileDevice::FileModificationTime);
        kept = file;
    };
    for (const auto& info : copies) {
        QFile copy(info.filePath());
        if (info.size() != bytes.size() || !copy.open(QIODevice::ReadOnly) || copy.readAll() != bytes || !copy.setPermissions(ownerOnly)) continue;
        keep(info.filePath());
        return true;
    }
    auto time = QDateTime::currentDateTimeUtc();
    QString target;
    do {
        target = folder.filePath(QStringLiteral("config.%1-%2.json").arg(kind, time.toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"))));
        time = time.addMSecs(1);
    } while (QFileInfo::exists(target) || QFileInfo(target).isSymLink());
    QSaveFile output(target);
    output.setDirectWriteFallback(false);
    // flush() first, here and in writeCandidate: Qt 6.4's commit() puts a file in place that a full disk
    // cut short, and still reports success.
    if (!output.open(QIODevice::WriteOnly) || !output.setPermissions(ownerOnly) || output.write(bytes) != bytes.size() || !output.flush() || !output.commit())
        return false;
    keep(target);
    return true;
}
// `kept` always stays.
void pruneCopies(const QString& kind, const QString& kept) {
    auto copies = configCopies(QFileInfo(kept).absoluteDir(), kind);
    copies.removeIf([&](const QFileInfo& info) { return info.fileName() == QFileInfo(kept).fileName(); });
    while (copies.size() >= maximumCopies) QFile::remove(copies.takeFirst().filePath());
}
Error lockConfig(QLockFile& lock) {
    lock.setStaleLockTime(30000);
    if (lock.tryLock(0)) return {};
    if (lock.error() == QLockFile::LockFailedError)
        return {"config_busy", putgd::strings::core::settings_service::another_process_is_saving_settings(), {}};
    return {"config_unwritable", putgd::strings::core::settings_service::couldnt_lock_the_configuration_file(), {}};
}
// `kept` names the copy of the file this save replaced, when put.gd couldn't load that file.
Error writeCandidate(const QString& path,const ProfileValidator& validator,const ProfileValidator& stored,const CredentialValidator& credentialValidator,const QJsonObject& proposed,const QString& expectedRevision,QString& kept) {
    // What was sent is checked as sent, so 201 repeats of one word are refused like 201 words; only then
    // are Quick redact's saved lists written trimmed and without repeats, whoever sent them (#1618).
    // The rules a saved destination met first; today's rules once the file is locked and read.
    if (auto error = Settings::validate(proposed, stored ? stored : validator, credentialValidator, true)) return error;
    const auto candidate = Settings::withoutUnsetKeys(Settings::withCleanRedactLists(proposed));
    const auto bytes = QJsonDocument(candidate).toJson(QJsonDocument::Indented);
    if (bytes.size() > maximumConfigBytes) return {"config_too_large", putgd::strings::core::settings_service::configuration_too_large(), {}};
    const auto parent = QFileInfo(path).absolutePath();
    if (!QDir(parent).exists()) {
        if (!QDir().mkpath(parent) || !QFile::setPermissions(parent, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner))
            return {"config_unwritable", putgd::strings::core::settings_service::couldnt_create_put_gds_configuration(), {}};
    }
    QLockFile lock(path + QStringLiteral(".lock"));
    if (auto error = lockConfig(lock)) return error;
    QByteArray current;
    bool exists = false;
    if (auto error = readConfig(path, current, exists)) return error;
    const auto actualRevision = exists ? revisionOf(current) : QString{};
    if (actualRevision != expectedRevision)
        return {"config_conflict", putgd::strings::core::settings_service::settings_changed_elsewhere_reload_them(), {{"observedRevision", actualRevision}}};
    if (auto error = currentRules(proposed, current, validator)) return error;
    if (QJsonObject unused; exists && parseConfig(current, stored ? stored : validator, credentialValidator, unused))
        if (!copyConfig(path, unreadableCopy, current, kept))
            return {"config_copy_failed", putgd::strings::core::settings_service::couldnt_copy_unreadable_file(), {}};
    QSaveFile output(path);
    output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly) || !output.setPermissions(QFile::ReadOwner | QFile::WriteOwner) ||
        output.write(bytes) != bytes.size() || !output.flush() || !output.commit())
        return {"config_unwritable", putgd::strings::core::settings_service::couldnt_save_settings_your_earlier(), {}};
    // Only once the save went through.
    if (!kept.isEmpty()) pruneCopies(unreadableCopy, kept);
    return {};
}

}

SettingsService::SettingsService(QString path, ProfileValidator validator, QObject* parent, CredentialValidator credentialValidator, ProfileValidator storedValidator)
    : QObject(parent), path_(QFileInfo(path).absoluteFilePath()), validator_(std::move(validator)), storedValidator_(storedValidator?std::move(storedValidator):validator_), credentialValidator_(std::move(credentialValidator)),
      settings_(Settings::fromValidated(Settings::defaults())) {
    debounce_.setSingleShot(true);
    debounce_.setInterval(75);
    fallback_.setInterval(2000);
    connect(&watcher_, &QFileSystemWatcher::fileChanged, this, &SettingsService::scheduleReload);
    connect(&watcher_, &QFileSystemWatcher::directoryChanged, this, &SettingsService::scheduleReload);
    connect(&debounce_, &QTimer::timeout, this, [this] { reloadAsync(); });
    connect(&fallback_, &QTimer::timeout, this, [this] { if (!watching_) reloadAsync(); });
    worker_=new QObject;worker_->moveToThread(&workerThread_);
    connect(&workerThread_,&QThread::finished,worker_,&QObject::deleteLater);workerThread_.start();
    reload();
    fallback_.start();
}

void SettingsService::scheduleReload() { debounce_.start(); }

void SettingsService::armWatcher() {
    const auto parent = QFileInfo(path_).absolutePath();
    if (QDir(parent).exists() && !watcher_.directories().contains(parent)) watcher_.addPath(parent);
    if (QFile::exists(path_) && !watcher_.files().contains(path_)) watcher_.addPath(path_);
    watching_ = watcher_.directories().contains(parent) && (!QFile::exists(path_) || watcher_.files().contains(path_));
}

QJsonObject SettingsService::metadata() const {
    QJsonObject result{{"path", path_}, {"schemaVersion", 1}, {"acceptedRevision", acceptedRevision_},
        {"observedRevision", observedRevision_}, {"watching", watching_}, {"fallbackRescanMs", 2000},
        {"validation", QJsonObject{{"ok", !lastError_}, {"error", lastError_.toJson()}}}};
    if (!unreadableCopy_.isEmpty()) result["unreadableCopy"] = unreadableCopy_;
    if (!olderVersionCopy_.isEmpty()) result["olderVersionCopy"] = olderVersionCopy_;
    return result;
}

// The JSON pointer and message only: a rejected value never reaches the log.
static void logRejected(const Error& error,const char* stage) {
    // A stale expected revision or a busy lock is an ordinary retry, not a rejection.
    if(error.code=="config_conflict"||error.code=="config_busy")return;
    logging::warning(logSettings(),"Configuration rejected",{{"stage",stage},{"code",error.code},{"pointer",error.details["path"]},{"message",error.message.left(512)}});
}
// The copy's file name only, never what it holds.
void SettingsService::noteUnreadableCopy(const QString& copy) {
    if (copy.isEmpty()) return;
    unreadableCopy_ = copy;
    logging::warning(logSettings(),"Kept a copy of a configuration file that couldn't be loaded",{{"file",QFileInfo(copy).fileName()}});
}
// Settings names a copy only while it exists.
void SettingsService::refreshCopies() {
    const auto copies = configCopies(QFileInfo(path_).absoluteDir(), olderVersionCopy);
    olderVersionCopy_ = copies.isEmpty() ? QString() : copies.last().filePath();
    if (!unreadableCopy_.isEmpty() && !QFileInfo::exists(unreadableCopy_)) unreadableCopy_.clear();
}
Result SettingsService::acceptLoaded(const QJsonObject& candidate,const QString& revision,const Error& error,quint64 sequence,const QString& kept) {
    const auto before=metadata();
    noteUnreadableCopy(kept);
    if(sequence<appliedSequence_){if(metadata()!=before)emit statusChanged();return {error,false};}
    if(error&&(error.code!=lastError_.code||error.details!=lastError_.details||revision!=observedRevision_))logRejected(error,"load");
    appliedSequence_=sequence;observedRevision_=revision;
    bool changed=false;
    if(!error&&revision!=acceptedRevision_) {settings_=Settings::fromValidated(candidate);acceptedRevision_=revision;changed=true;}
    refreshCopies();
    lastError_=error;armWatcher();if(changed)emit accepted(acceptedRevision_);
    // An unchanged rescan (the fallback timer, or a watcher event for a
    // neighbouring file) is not news: each emission refreshes every open view (#234).
    if(changed||metadata()!=before)emit statusChanged();
    return {error,changed};
}
Result SettingsService::reload() {
    std::lock_guard guard(ioMutex_);auto loaded=loadValidated(path_,storedValidator_,credentialValidator_);
    return acceptLoaded(loaded.candidate,loaded.revision,loaded.error,++sequence_);
}
Result SettingsService::save(const QJsonObject& candidate,const QString& expectedRevision) {
    std::lock_guard guard(ioMutex_);QString kept;if(auto error=writeCandidate(path_,validator_,storedValidator_,credentialValidator_,candidate,expectedRevision,kept)){logRejected(error,"save");return {error};}
    auto loaded=loadValidated(path_,storedValidator_,credentialValidator_);auto result=acceptLoaded(loaded.candidate,loaded.revision,loaded.error,++sequence_,kept);result.written=true;return result;
}
Result SettingsService::patch(const QJsonObject& patchObject, const QString& expectedRevision) {
    return save(applyPatch(document(), patchObject), expectedRevision);
}
Error SettingsService::copyForOlderVersion() {
    std::lock_guard guard(ioMutex_);
    if (!QFile::exists(path_)) return {};
    QLockFile lock(path_ + QStringLiteral(".lock"));
    if (auto error = lockConfig(lock); error.code == "config_busy") return error;
    QByteArray bytes;
    bool exists = false;
    QString copy;
    if (!lock.isLocked() || readConfig(path_, bytes, exists) || !exists || !copyConfig(path_, olderVersionCopy, bytes, copy))
        return {"config_copy_failed", putgd::strings::core::settings_service::couldnt_copy_before_older_version(), {}};
    pruneCopies(olderVersionCopy, copy);
    const auto before = metadata();
    refreshCopies();
    if (metadata() != before) emit statusChanged();
    return {};
}
Error SettingsService::validateDocument(const QJsonObject& candidate) const {
    if (auto error = Settings::validate(candidate, storedValidator_ ? storedValidator_ : validator_, credentialValidator_, true)) return error;
    const QByteArray current = QJsonDocument(settings_.document).toJson(QJsonDocument::Compact);
    return currentRules(candidate, current, validator_);
}
SettingsService::~SettingsService() {workerThread_.quit();workerThread_.wait();}
void SettingsService::asyncLoad(const QJsonObject& candidate,const QString& expected,bool write,std::function<void(Result)> callback) {
    QPointer<SettingsService> guarded(this);const auto path=path_;const auto validator=validator_;const auto stored=storedValidator_;const auto credentialValidator=credentialValidator_;
    QMetaObject::invokeMethod(worker_,[guarded,path,validator,stored,credentialValidator,candidate,expected,write,callback] {
        if(!guarded)return;
        std::lock_guard guard(guarded->ioMutex_);
        Error error;QString kept;if(write)error=writeCandidate(path,validator,stored,credentialValidator,candidate,expected,kept);
        LoadedSettings loaded;if(!error)loaded=loadValidated(path,stored,credentialValidator);
        const auto sequence=++guarded->sequence_;
        QMetaObject::invokeMethod(guarded,[guarded,loaded,error,sequence,callback,write,kept] {
            if(!guarded)return;
            if(error)logRejected(error,"save");
            auto result=error?Result{error}:guarded->acceptLoaded(loaded.candidate,loaded.revision,loaded.error,sequence,kept);
            result.written=write&&!error;
            if(callback)callback(result);
        },Qt::QueuedConnection);
    },Qt::QueuedConnection);
}
void SettingsService::reloadAsync(std::function<void(Result)> callback) {asyncLoad({}, {},false,std::move(callback));}
void SettingsService::saveAsync(const QJsonObject& candidate,const QString& expected,std::function<void(Result)> callback) {asyncLoad(candidate,expected,true,std::move(callback));}
void SettingsService::patchAsync(const QJsonObject& patch,const QString& expected,std::function<void(Result)> callback) {saveAsync(applyPatch(document(),patch),expected,std::move(callback));}

}
