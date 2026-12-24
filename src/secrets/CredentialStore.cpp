#include "CredentialStore.h"
#include "KeyringState.h"
#include "putgd/strings/core.h"
#include "core/Log.h"
#include <qt6keychain/keychain.h>
#include <QJsonDocument>
#include <QMutexLocker>
#include <QPointer>
#include <memory>
#if defined(Q_OS_LINUX)
#include <dlfcn.h>
#endif
namespace putgd {
namespace {
// oo7-daemon up to at least 0.7.3, built with OpenSSL as Fedora builds it, derives a session's AES key
// from the DH shared secret wrongly when that secret starts with a zero byte, about 1 session in 256
// (fixed upstream in oo7 commit 9427bc7). libsecret keeps one session for its whole process, so in
// such a resident every read comes back as "not found" and every store is refused. Dropping
// libsecret's shared service makes its next call open a new session with a new key (#2305). Only a
// libsecret that is already loaded (QtKeychain's libsecret backend) is touched; with KWallet it does nothing.
void freshSecretSession() {
#if defined(Q_OS_LINUX)
    void* library = dlopen("libsecret-1.so.0", RTLD_LAZY | RTLD_NOLOAD);
    if (!library) return;
    if (auto* disconnect = reinterpret_cast<void (*)()>(dlsym(library, "secret_service_disconnect"))) disconnect();
    dlclose(library);
#endif
}
Error storeError(QKeychain::Job* job);
// Reads one entry. One the store says is missing is read once more on a new session: a session
// that can't decrypt answers "not found" too (#2305). A keychain still locked after its password
// question was cancelled does as well, and another read would only ask again (#3081).
// A locked Secret Service that hides entries (oo7) never prompts during SearchItems; when allowed,
// unlock its default collection once and read again (#3969).
void readEntry(QObject* parent, const QString& name, std::function<void(Error, QByteArray)> done,
               bool again = true, bool tryUnlock = true) {
    auto* job = new QKeychain::ReadPasswordJob("putgd", parent);
    job->setInsecureFallback(false);
    job->setKey(name);
    QObject::connect(job, &QKeychain::Job::finished, parent,
                     [parent, name, done = std::move(done), again, tryUnlock](QKeychain::Job* base) mutable {
        auto* read = static_cast<QKeychain::ReadPasswordJob*>(base);
        if (read->error() == QKeychain::EntryNotFound) {
            const bool locked = loginKeyringLocked();
            if (tryUnlock && locked) {
                const auto fallback = storeError(read);
                unlockDefaultKeyring(parent, name, [parent, name, done = std::move(done), fallback](KeyringUnlock outcome) mutable {
                    if (outcome == KeyringUnlock::Unlocked) {
                        readEntry(parent, name, std::move(done), true, false);
                        return;
                    }
                    if (outcome == KeyringUnlock::Dismissed)
                        done({"credential_access_denied", putgd::strings::core::credential_store::couldnt_access_the_system_keychain(), {{"locked", true}}}, {});
                    else done(fallback, {});
                });
                return;
            }
            if (again && !locked) {
                qCInfo(logApp) << "Keychain entry read as missing; reading it again on a new secret-service session";
                freshSecretSession();
                readEntry(parent, name, std::move(done), false, false);
                return;
            }
        }
        if (!again) qCInfo(logApp) << "Keychain read on a new secret-service session" << (read->error() ? "still failed" : "succeeded");
        done(storeError(read), read->error() ? QByteArray{} : read->binaryData());
    });
    job->start();
}
Error storeError(QKeychain::Job* job) {
    if (!job->error()) return {};
    // Backend error strings can contain service details; expose stable categories only.
    const auto denied = job->error() == QKeychain::AccessDenied || job->error() == QKeychain::AccessDeniedByUser;
    // An entry that isn't there says so in its details, for a caller that only reads one if it exists.
    // A locked keychain can answer "not found" too, so the message offers both ways out.
    if (job->error() == QKeychain::EntryNotFound)
        return {"credential_store_unavailable",
                putgd::strings::core::credential_store::couldnt_find_the_saved_credentials(),
                QJsonObject{{"missing", true}}};
    return {denied ? "credential_access_denied" : "credential_store_unavailable",
            putgd::strings::core::credential_store::couldnt_access_the_system_keychain(), {}};
}
Error validCredentials(const Credentials& value) {
    if (!value.values.isEmpty()) {
        // Named values of a custom HTTP uploader: no key pair beside them.
        qsizetype total = 0;
        for (auto it = value.values.cbegin(); it != value.values.cend(); ++it) {
            if (it.key().isEmpty() || it.key().size() > 300 || it.value().size() > 65536) return {"credential_invalid", putgd::strings::core::credential_store::a_stored_value_is_too(), {}};
            total += it.key().size() + it.value().size();
        }
        if (!value.accessKey.isEmpty() || !value.secretKey.isEmpty() || !value.sessionToken.isEmpty()) return {"credential_invalid", putgd::strings::core::credential_store::named_values_are_stored_without(), {}};
        if (value.values.size() > maximumNamedValues || total > maximumNamedValueChars)
            return {"credential_invalid", putgd::strings::core::credential_store::destinations_secret_values_cant_be(), {}};
        return {};
    }
    if (value.accessKey.isEmpty() || value.secretKey.isEmpty() || value.accessKey.size() > 4096 ||
        value.secretKey.size() > 4096 || value.sessionToken.size() > 16384)
        return {"credential_invalid", putgd::strings::core::credential_store::provide_an_access_key_secret(), {}};
    return {};
}
QByteArray encode(const Credentials& value) {
    if (value.values.isEmpty())
        return QJsonDocument(QJsonObject{{"accessKey", value.accessKey}, {"secretKey", value.secretKey}, {"sessionToken", value.sessionToken}}).toJson(QJsonDocument::Compact);
    QJsonObject values;
    for (auto it = value.values.cbegin(); it != value.values.cend(); ++it) values[it.key()] = it.value();
    return QJsonDocument(QJsonObject{{"values", values}}).toJson(QJsonDocument::Compact);
}
Credentials decode(const QByteArray& bytes) {
    const auto object = QJsonDocument::fromJson(bytes).object();
    Credentials value{object["accessKey"].toString(), object["secretKey"].toString(), object["sessionToken"].toString()};
    const auto values = object["values"].toObject();
    for (auto it = values.begin(); it != values.end(); ++it) if (it.value().isString()) value.values.insert(it.key(), it.value().toString());
    return value;
}
}
CredentialStore::CredentialStore(QObject* parent) : QObject(parent) {}
QString CredentialStore::cacheKey(const QString& profile, const QJsonObject& reference) {
    const auto mode = reference["mode"].toString();
    const auto name = reference["reference"].toString();
    if (name.startsWith("putgd/shorteners/") != profile.startsWith("shortener:")) return {};
    if (mode == "keychain" && !name.isEmpty() && name.size() <= 256)
        return "keychain:" + name;
    if (mode == "session" && reference["reference"].isNull())
        return "session:" + profile;
    return {};
}
void CredentialStore::remember(const QString& key, Credentials value) {
    QMutexLocker lock(&mutex_);
    value.generation = ++generation_;
    missing_.remove(key);
    cache_.insert(key, std::move(value));
}
void CredentialStore::setSession(const QString& profile, Credentials value) {
    if (!validCredentials(value)) remember("session:" + profile, std::move(value));
}
void CredentialStore::forget(const QString& profile, const QJsonObject& reference) {
    QMutexLocker lock(&mutex_);
    const auto key = cacheKey(profile, reference);
    cache_.remove(key);
    ++erased_[key];
}
std::optional<Credentials> CredentialStore::cached(const QString& profile, const QJsonObject& reference) const {
    QMutexLocker lock(&mutex_);
    const auto key = cacheKey(profile, reference);
    if (key.isEmpty()) return std::nullopt;
    const auto it = cache_.constFind(key);
    if (it == cache_.cend()) return std::nullopt;
    return *it;
}
void CredentialStore::setKeychainKnown(std::function<bool(const QString& reference)> known) {
    QMutexLocker lock(&mutex_);
    keychainKnown_ = std::move(known);
}
QJsonObject CredentialStore::notLoaded(const QString& profile, const QJsonObject& reference) const {
    std::function<bool(const QString&)> known;
    QString name;
    {
        QMutexLocker lock(&mutex_);
        const auto key = cacheKey(profile, reference);
        if (!key.startsWith("keychain:") || cache_.contains(key) || missing_.contains(key) || pendingErases_.value(key) > 0) return {};
        known = keychainKnown_;
        name = reference["reference"].toString();
    }
    if (known && !known(name)) return {};
    return {{"reason", "unlock_required"}};
}
void CredentialStore::enqueueKeychain(const QString& key, std::function<void(std::function<void()>)> work) {
    keychainQueue_[key].enqueue(std::move(work));
    if (!keychainBusy_.contains(key)) startNextKeychain(key);
}
void CredentialStore::startNextKeychain(const QString& key) {
    auto it = keychainQueue_.find(key);
    if (it == keychainQueue_.end() || it->isEmpty()) {
        if (it != keychainQueue_.end()) keychainQueue_.erase(it);
        keychainBusy_.remove(key);
        return;
    }
    keychainBusy_.insert(key);
    auto work = it->dequeue();
    if (it->isEmpty()) keychainQueue_.erase(it);
    QPointer<CredentialStore> guard(this);
    auto completed = std::make_shared<bool>(false);
    work([guard, key, completed]() {
        if (*completed) return;
        *completed = true;
        if (!guard) return;
        guard->keychainBusy_.remove(key);
        guard->startNextKeychain(key);
    });
}
bool CredentialStore::keychainLocked() const { return loginKeyringLocked(); }
void CredentialStore::unlock(const QString& profile, const QJsonObject& reference, std::function<void(Error)> reply) {
    if (reference["mode"] != "keychain" || cacheKey(profile, reference).isEmpty()) {
        reply({"credential_setup_required", putgd::strings::core::credential_store::no_keychain_credentials_are_saved(), {}});
        return;
    }
    const auto key = cacheKey(profile, reference);
    const auto name = reference["reference"].toString();
    quint64 erasedBefore = 0;
    {
        QMutexLocker lock(&mutex_);
        erasedBefore = erased_.value(key);
    }
    const bool allowPrompt = allowCollectionUnlock_;
    enqueueKeychain(key, [this, name, key, erasedBefore, allowPrompt, reply = std::move(reply)](std::function<void()> done) mutable {
        {
            QMutexLocker lock(&mutex_);
            if (erased_.value(key) != erasedBefore) {
                lock.unlock();
                reply({"credential_setup_required", putgd::strings::core::credential_store::these_credentials_were_removed_put(), {}});
                done();
                return;
            }
        }
        readEntry(this, name, [this, reply = std::move(reply), key, erasedBefore, done = std::move(done)](Error error, QByteArray data) mutable {
            // Unlocking it again doesn't help: it has to be entered again. A sign-out meanwhile knows better.
            // A locked keychain says nothing about its entries: GNOME answers "not found", KDE an empty value.
            const auto gone = [this, &key, erasedBefore] {
                if (loginKeyringLocked()) return false;
                QMutexLocker lock(&mutex_);
                if (erased_.value(key) == erasedBefore) missing_.insert(key);
                return true;
            };
            auto finish = [&reply, &done](Error e) {
                reply(std::move(e));
                done();
            };
            if (error) {
                if (error.details["missing"].toBool()) gone();
                finish(error);
                return;
            }
            auto value = decode(data);
            if (auto invalid = validCredentials(value)) {
                finish(gone() ? invalid : Error{"credential_access_denied", putgd::strings::core::credential_store::couldnt_access_the_system_keychain(), {}});
                return;
            }
            {
                // Erased (a sign-out) while this read was in flight: what it read is not kept.
                QMutexLocker lock(&mutex_);
                if (erased_.value(key) != erasedBefore) {
                    lock.unlock();
                    finish({"credential_setup_required", putgd::strings::core::credential_store::these_credentials_were_removed_put(), {}});
                    return;
                }
            }
            remember(key, std::move(value));
            finish({});
        }, true, allowPrompt);
    });
}
void CredentialStore::save(const QString& profile, const QJsonObject& reference, Credentials value, std::function<void(Error)> reply) {
    if (auto error = validCredentials(value)) {
        reply(error);
        return;
    }
    if (reference["mode"] == "session" && !cacheKey(profile, reference).isEmpty()) {
        setSession(profile, std::move(value));
        reply({});
        return;
    }
    if (reference["mode"] != "keychain" || cacheKey(profile, reference).isEmpty()) {
        reply({"credential_setup_required", putgd::strings::core::credential_store::choose_save_to_keychain_use(), {}});
        return;
    }
    const auto key = cacheKey(profile, reference);
    const auto name = reference["reference"].toString();
    quint64 erasedBefore = 0;
    {
        QMutexLocker lock(&mutex_);
        erasedBefore = erased_.value(key);
    }
    enqueueKeychain(key, [this, name, key, value = std::move(value), erasedBefore, reply = std::move(reply)](std::function<void()> done) mutable {
        {
            QMutexLocker lock(&mutex_);
            if (erased_.value(key) != erasedBefore) {
                lock.unlock();
                reply({"credential_setup_required", putgd::strings::core::credential_store::removed_while_saving(),
                       {{"durableWriteCommitted", false}}});
                done();
                return;
            }
        }
        const auto bytes = encode(value);
        write(name, bytes, key, erasedBefore, std::nullopt, true,
              [this, key, value = std::move(value), erasedBefore, reply = std::move(reply), done = std::move(done)](Error error) mutable {
                  if (error) {
                      reply(error);
                      done();
                      return;
                  }
                  {
                      // Erased (a sign-out) while this store was in flight: what it stored is not kept.
                      QMutexLocker lock(&mutex_);
                      missing_.remove(key);
                      if (erased_.value(key) != erasedBefore) {
                          const bool eraseQueued = pendingErases_.value(key) > 0;
                          lock.unlock();
                          reply({"credential_setup_required", putgd::strings::core::credential_store::removed_while_saving(),
                                 {{"durableWriteCommitted", true}, {"eraseQueued", eraseQueued}}});
                          done();
                          return;
                      }
                      value.generation = ++generation_;
                      cache_.insert(key, std::move(value));
                  }
                  reply({});
                  done();
              });
    });
}
void CredentialStore::updateIfGeneration(const QString& profile, const QJsonObject& reference, quint64 expectedGeneration,
                                         Credentials value, std::function<void(Error, quint64)> reply) {
    if (auto error = validCredentials(value)) {
        reply(error, 0);
        return;
    }
    const auto key = cacheKey(profile, reference);
    if (key.isEmpty()) {
        reply({"credential_setup_required", putgd::strings::core::credential_store::choose_save_to_keychain_use(), {}}, 0);
        return;
    }
    if (reference["mode"] == "session") {
        QMutexLocker lock(&mutex_);
        const auto it = cache_.constFind(key);
        if (it == cache_.cend() || it->generation != expectedGeneration) {
            lock.unlock();
            reply({"credential_stale", putgd::strings::core::credential_store::credentials_changed_before_the_refreshed(),
                   {{"durableWriteCommitted", false}}}, 0);
            return;
        }
        const quint64 committedGen = ++generation_;
        value.generation = committedGen;
        cache_.insert(key, std::move(value));
        lock.unlock();
        reply({}, committedGen);
        return;
    }
    if (reference["mode"] != "keychain") {
        reply({"credential_setup_required", putgd::strings::core::credential_store::choose_save_to_keychain_use(), {}}, 0);
        return;
    }
    const auto name = reference["reference"].toString();
    quint64 erasedBefore = 0;
    {
        QMutexLocker lock(&mutex_);
        const auto it = cache_.constFind(key);
        if (it == cache_.cend() || it->generation != expectedGeneration) {
            lock.unlock();
            reply({"credential_stale", putgd::strings::core::credential_store::credentials_changed_before_the_refreshed(),
                   {{"durableWriteCommitted", false}}}, 0);
            return;
        }
        erasedBefore = erased_.value(key);
    }
    enqueueKeychain(key, [this, name, key, value = std::move(value), expectedGeneration, erasedBefore, reply = std::move(reply)](std::function<void()> done) mutable {
        {
            QMutexLocker lock(&mutex_);
            const auto it = cache_.constFind(key);
            if (erased_.value(key) != erasedBefore || it == cache_.cend() || it->generation != expectedGeneration) {
                lock.unlock();
                reply({"credential_stale", putgd::strings::core::credential_store::credentials_changed_before_the_refreshed(),
                       {{"durableWriteCommitted", false}}}, 0);
                done();
                return;
            }
        }
        const auto bytes = encode(value);
        write(name, bytes, key, erasedBefore, expectedGeneration, true,
              [this, key, value = std::move(value), expectedGeneration, erasedBefore, reply = std::move(reply), done = std::move(done)](Error error) mutable {
                  if (error) {
                      reply(error, 0);
                      done();
                      return;
                  }
                  quint64 committedGen = 0;
                  {
                      QMutexLocker lock(&mutex_);
                      missing_.remove(key);
                      const auto it = cache_.constFind(key);
                      if (erased_.value(key) != erasedBefore || it == cache_.cend() || it->generation != expectedGeneration) {
                          const bool eraseQueued = pendingErases_.value(key) > 0;
                          lock.unlock();
                          reply({"credential_stale",
                                 putgd::strings::core::credential_store::the_system_keychain_was_updated(),
                                 {{"durableWriteCommitted", true}, {"eraseQueued", eraseQueued}}}, 0);
                          done();
                          return;
                      }
                      committedGen = ++generation_;
                      value.generation = committedGen;
                      cache_.insert(key, std::move(value));
                  }
                  reply({}, committedGen);
                  done();
              });
    });
}
// Writes one entry. A store refused for any reason but access is written once more on a new
// session (#2305), unless the entry was erased (a sign-out) or its generation changed since the save began.
void CredentialStore::write(const QString& name, const QByteArray& bytes, const QString& key, quint64 erasedBefore,
                            std::optional<quint64> expectedGeneration, bool again, std::function<void(Error)> reply) {
    auto* job = new QKeychain::WritePasswordJob("putgd", this);
    job->setInsecureFallback(false);
    job->setKey(name);
    job->setBinaryData(bytes);
    connect(job, &QKeychain::Job::finished, this, [this, name, bytes, key, erasedBefore, expectedGeneration, again, reply](QKeychain::Job* base) {
        // KWallet answers that it stored the login although it stayed locked and kept nothing (#3123).
        if (!base->error() && loginKeyringLocked()) {
            reply({"credential_access_denied", putgd::strings::core::credential_store::couldnt_access_the_system_keychain(), {{"locked", true}}});
            return;
        }
        // A denied store is the user's answer: never asked again.
        if (!again || base->error() != QKeychain::OtherError) {
            reply(storeError(base));
            return;
        }
        {
            QMutexLocker lock(&mutex_);
            if (erased_.value(key) != erasedBefore) {
                lock.unlock();
                reply({"credential_setup_required", putgd::strings::core::credential_store::removed_while_saving(),
                       {{"durableWriteCommitted", false}}});
                return;
            }
            if (expectedGeneration) {
                const auto it = cache_.constFind(key);
                if (it == cache_.cend() || it->generation != *expectedGeneration) {
                    lock.unlock();
                    reply({"credential_stale", putgd::strings::core::credential_store::credentials_changed_before_the_refreshed(),
                           {{"durableWriteCommitted", false}}});
                    return;
                }
            }
        }
        qCInfo(logApp) << "Keychain store refused; storing it again on a new secret-service session";
        freshSecretSession();
        write(name, bytes, key, erasedBefore, expectedGeneration, false, reply);
    });
    job->start();
}
void CredentialStore::erase(const QString& profile, const QJsonObject& reference, std::function<void(Error)> reply) {
    const auto key = cacheKey(profile, reference);
    if (key.isEmpty()) {
        reply({"credential_setup_required", putgd::strings::core::credential_store::no_stored_credentials_are_selected(), {}});
        return;
    }
    const bool keychain = reference["mode"] == "keychain";
    if (keychain) {     // before forget(): notLoaded() must not take it for a locked one in between
        QMutexLocker lock(&mutex_);
        ++pendingErases_[key];
    }
    forget(profile, reference);
    if (!keychain) {
        reply({});
        return;
    }
    eraseKeychain(key, reference["reference"].toString(), std::move(reply));
}
void CredentialStore::eraseEntry(const QString& profile, const QJsonObject& reference, std::function<void(Error)> reply) {
    const auto key = cacheKey(profile, reference);
    if (!key.startsWith("keychain:")) {
        reply({"credential_setup_required", putgd::strings::core::credential_store::no_keychain_credentials_are_saved(), {}});
        return;
    }
    {
        QMutexLocker lock(&mutex_);
        ++pendingErases_[key];
    }
    eraseKeychain(key, reference["reference"].toString(), std::move(reply));
}
void CredentialStore::eraseKeychain(const QString& key, const QString& name, std::function<void(Error)> reply) {
    enqueueKeychain(key, [this, key, name, reply = std::move(reply)](std::function<void()> done) mutable {
        // REFUSED: the keychain's own error. HIDDEN: it is locked, so the entry is still there.
        auto ended = [this, key, reply = std::move(reply), done = std::move(done)](Error refused, bool hidden) {
            {
                QMutexLocker lock(&mutex_);
                if (missing_.contains(key)) hidden = false;     // it was gone before
                if (!refused && !hidden) missing_.insert(key);
                auto it = pendingErases_.find(key);
                if (it != pendingErases_.end() && --(*it) <= 0) pendingErases_.erase(it);
            }
            if (refused) reply(refused);
            else if (hidden) reply({"credential_access_denied", putgd::strings::core::credential_store::keychain_locked_not_deleted(), {{"locked", true}}});
            else reply({});
            done();
        };
        auto remove = [this, name, ended] {
            auto* job = new QKeychain::DeletePasswordJob("putgd", this);
            job->setInsecureFallback(false);
            job->setKey(name);
            connect(job, &QKeychain::Job::finished, this, [ended](QKeychain::Job* base) {
                // A refused deletion leaves the entry. So does a locked keychain that hides it, and that one reports no error (#3080).
                const bool refused = base->error() && base->error() != QKeychain::EntryNotFound;
                ended(refused ? storeError(base) : Error{}, !refused && loginKeyringLocked());
            });
            job->start();
        };
        if (!loginKeyringLocked()) {
            remove();
            return;
        }
        // Deleting from a locked KWallet asks for its password. When that is cancelled, KWallet keeps the login but
        // not its labels, and it can't be read again (#3080). A read asks the same question and changes nothing.
        readEntry(this, name, [ended, remove](Error, QByteArray) {
            if (loginKeyringLocked()) ended({}, true);
            else remove();
        }, true, false);
    });
}
}
