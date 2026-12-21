#pragma once
#include "Settings.h"
#include <QFileSystemWatcher>
#include <QObject>
#include <QTimer>
#include <QThread>
#include <mutex>

namespace putgd {
class SettingsService final : public QObject {
    Q_OBJECT
public:
    // `storedValidator` checks settings already in the file: they load, and a save
    // may keep them unchanged, even after `validator` grew stricter. Empty uses `validator`.
    explicit SettingsService(QString path, ProfileValidator validator = {}, QObject* parent = nullptr, CredentialValidator credentialValidator = {}, ProfileValidator storedValidator = {});
    ~SettingsService() override;
    void reloadAsync(std::function<void(Result)> callback = {});
    void saveAsync(const QJsonObject&, const QString& expectedRevision, std::function<void(Result)>);
    void patchAsync(const QJsonObject&, const QString& expectedRevision, std::function<void(Result)>);
    const QString& path() const { return path_; }
    const QString& revision() const { return acceptedRevision_; }
    const QJsonObject& document() const { return settings_.document; }
    Settings snapshot() const { return settings_; }
    QJsonObject metadata() const;
    Result reload();
    Result save(const QJsonObject& candidate, const QString& expectedRevision);
    Result patch(const QJsonObject& patchObject, const QString& expectedRevision);
    // Validates candidate under the same grandfathering rules as save() against the currently accepted document.
    Error validateDocument(const QJsonObject& candidate) const;
    // Copies the configuration file beside itself before an older version replaces this one (#2803).
    // metadata()["olderVersionCopy"] names the newest such copy while it exists.
    Error copyForOlderVersion();
    static QJsonObject defaults() { return Settings::defaults(); }
signals:
    void accepted(const QString& revision);
    // The accepted settings or metadata() changed; an identical rescan stays silent.
    void statusChanged();
private:
    Result acceptLoaded(const QJsonObject&, const QString&, const Error&, quint64 sequence, const QString& kept = {});
    void asyncLoad(const QJsonObject&, const QString&, bool write, std::function<void(Result)>);
    void noteUnreadableCopy(const QString& copy);
    void refreshCopies();
    void armWatcher();
    void scheduleReload();
    QString path_;
    ProfileValidator validator_;
    ProfileValidator storedValidator_;
    CredentialValidator credentialValidator_;
    Settings settings_;
    QString acceptedRevision_;
    QString observedRevision_;
    Error lastError_;
    // Where the last file a save replaced without being able to load it was kept (#2803); empty until then.
    QString unreadableCopy_, olderVersionCopy_;
    bool watching_ = false;
    QFileSystemWatcher watcher_;
    QTimer debounce_;
    QTimer fallback_;
    QThread workerThread_;
    QObject* worker_ = nullptr;
    std::recursive_mutex ioMutex_;
    quint64 sequence_ = 0, appliedSequence_ = 0;
};
}
