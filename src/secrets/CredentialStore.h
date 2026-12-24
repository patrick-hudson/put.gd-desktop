#pragma once
#include "core/Error.h"
#include <QObject>
#include <QMutex>
#include <QHash>
#include <QMap>
#include <QQueue>
#include <QSet>
#include <atomic>
#include <functional>
#include <optional>
namespace putgd {
// Named values of one destination (#1361): how many one entry may hold, and their
// combined size in characters, names included. Setup and the store apply the same two.
inline constexpr int maximumNamedValues = 160;
inline constexpr qsizetype maximumNamedValueChars = 131072;
// Ephemeral test credentials use generations in the top half of quint64 so they never collide with
// CredentialStore generations and drivers skip retaining clients built with them.
inline constexpr quint64 ephemeralCredentialGenerationBit = quint64(1) << 63;
inline quint64 nextEphemeralCredentialGeneration() {
    static std::atomic<quint64> counter{0};
    return ephemeralCredentialGenerationBit | (++counter);
}
struct Credentials {
    QString accessKey, secretKey, sessionToken;
    quint64 generation = 0;
    // A custom HTTP uploader's secret header, parameter and argument values by their
    // credential-store key (#1361); such an entry has no access or secret key.
    QMap<QString, QString> values = {};
};
// Only explicit setup calls perform secret-store IO. Request workers read this cache.
class CredentialStore : public QObject {
public:
    explicit CredentialStore(QObject* parent = nullptr);
    void setSession(const QString& profileId, Credentials credentials);
    void forget(const QString& profileId, const QJsonObject& reference);
    virtual std::optional<Credentials> cached(const QString& profileId, const QJsonObject& reference) const;
    // Error details for a destination whose credentials aren't in cached(): {"reason":"unlock_required"} when
    // they are saved in the keychain and only have to be unlocked, empty when they have to be entered (again).
    QJsonObject notLoaded(const QString& profileId, const QJsonObject& reference) const;
    // Optional predicate reporting whether put.gd has ever written to a keychain reference.
    // When set, an entry put.gd never saved does not report unlock_required.
    void setKeychainKnown(std::function<bool(const QString& reference)> known);
    // Whether unlock() may ask a locked Secret Service to unlock its default collection (#3969).
    void setAllowCollectionUnlock(bool allow) { allowCollectionUnlock_ = allow; }
    bool collectionUnlockAllowed() const { return allowCollectionUnlock_; }
    virtual void unlock(const QString& profileId, const QJsonObject& reference, std::function<void(Error)>);
    // Whether the keychain is locked now. It only asks for the state and never opens a password prompt.
    virtual bool keychainLocked() const;
    // save and erase can wait on the secret store for as long as its prompt stays open.
    // Virtual so a test can stand in a store that never answers.
    virtual void save(const QString& profileId, const QJsonObject& reference, Credentials, std::function<void(Error)>);
    // Updates cached (and for keychain mode, stored) credentials only if the current cached
    // entry still has expectedGeneration and was not erased since the operation began.
    // Keychain operations for the same key run serially on CredentialStore's thread and
    // re-check generation before starting, before retrying, and after completion.
    // Replies with the exact committed generation on success, or fails with credential_stale
    // (committedGeneration = 0) without updating cache if generation changed. When a keychain
    // write was skipped before reaching the secret store, error.details["durableWriteCommitted"]
    // is false; if the durable keychain write already succeeded before cache commit detected
    // staleness, error.details["durableWriteCommitted"] is true and error.details["eraseQueued"]
    // reports whether a queued erase() will remove that written entry next.
    virtual void updateIfGeneration(const QString& profileId, const QJsonObject& reference, quint64 expectedGeneration,
                                    Credentials, std::function<void(Error, quint64 committedGeneration)>);
    // Removes what save stored: the cached values at once, and the secret-store entry
    // of a keychain reference. An entry that is not there is not an error.
    virtual void erase(const QString& profileId, const QJsonObject& reference, std::function<void(Error)>);
    // For a destination that is being removed (#3090): only the secret-store entry goes. Values already loaded
    // stay until put.gd quits, so uploads that still run or wait with them finish.
    virtual void eraseEntry(const QString& profileId, const QJsonObject& reference, std::function<void(Error)>);
protected:
    // What an unlock read, kept as unlock() keeps it: for a stand-in keychain in tests.
    void rememberRead(const QString& profileId, const QJsonObject& reference, Credentials value) { remember(cacheKey(profileId, reference), std::move(value)); }
private:
    void eraseKeychain(const QString& key, const QString& name, std::function<void(Error)>);
    static QString cacheKey(const QString&, const QJsonObject&);
    void enqueueKeychain(const QString& key, std::function<void(std::function<void()>)> work);
    void startNextKeychain(const QString& key);
    void write(const QString& name, const QByteArray& bytes, const QString& key, quint64 erasedBefore,
               std::optional<quint64> expectedGeneration, bool again, std::function<void(Error)> reply);
    void remember(const QString&, Credentials);
    mutable QMutex mutex_;
    QHash<QString, Credentials> cache_;
    // Erasures per cache key: a keychain read that started before one never fills the cache after it.
    QHash<QString, quint64> erased_;
    // Keychain entries that aren't there: the last read of an open keychain found none (or an unusable one), or erase() removed it.
    QSet<QString> missing_;
    // In-flight/queued keychain DeletePasswordJob counts per cache key (under mutex_).
    QHash<QString, int> pendingErases_;
    quint64 generation_ = 0;
    // Per-key FIFO serialization for asynchronous QKeychain jobs on this object's thread.
    QHash<QString, QQueue<std::function<void(std::function<void()>)>>> keychainQueue_;
    QSet<QString> keychainBusy_;
    std::function<bool(const QString&)> keychainKnown_;
    bool allowCollectionUnlock_ = true;
};
}
