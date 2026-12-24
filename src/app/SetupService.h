#pragma once
#include "OperationService.h"
#include "secrets/CredentialStore.h"
#include "DestinationStatus.h"
#include <QQueue>
#include <QSet>
#include <atomic>
#include <memory>
#include <mutex>

namespace putgd {
class SetupService final : public QObject {
 Q_OBJECT
public:
 using DestinationTester=std::function<void(const QString&,const QJsonObject&,std::function<void(Error)>)>;
 SetupService(SettingsService&,CredentialStore&,DestinationTester,QObject* parent=nullptr);
 ~SetupService() override;
 using ProviderSetup=std::function<void(const QString&,const Destination&,const QJsonObject&,JsonReply,std::function<void(QJsonObject)>)>;
 void setProviderSetup(ProviderSetup handler){providerSetup_=std::move(handler);}
 // Encrypted links (#2079): after a passed Test, the encrypted-page check of the same destination.
 // It answers {state, reason?, cleanup} or an empty object when the destination type can't
 // encrypt at all; the test's result gains it as `encrypt`, and a failed check never fails the test.
 using EncryptChecker=std::function<void(const QString& profileId,const QJsonObject& profile,std::shared_ptr<std::atomic_bool> cancelled,std::function<void(QJsonObject)>)>;
 void setEncryptChecker(EncryptChecker checker){encryptChecker_=std::move(checker);}
 // A provider whose credentials are named values instead of a key pair (a custom
 // HTTP uploader, #1361). Given a saved profile and typed values, it fills `names`
 // with the credential-store keys the profile's settings need and checks the values;
 // setup_unsupported for any other provider. storeCredentials then merges the typed
 // values over the cached ones and stores the set.
 using NamedCredentials=std::function<Error(const QJsonObject& profile,const QMap<QString,QString>& values,QStringList* names)>;
 void setNamedCredentials(NamedCredentials handler){namedCredentials_=std::move(handler);}
 // The destination types that always sign in with keys put.gd's credential store holds: S3, B2,
 // R2, Nextcloud and WebDAV (#2118: also DestinationStatus's session rule). usesCredentialStore
 // adds a custom uploader's named values.
 static bool storesKeys(const QJsonObject& profile);
 // What a key pair stored for a profile is bound to (#1872): the non-secret text the provider
 // keeps beside it, in place of a session token; empty for a provider that binds nothing.
 using CredentialBinding=std::function<QString(const QJsonObject& profile)>;
 void setCredentialBinding(CredentialBinding handler){credentialBinding_=std::move(handler);}
 // Where a Test's result and a store of new credentials are recorded (#1692).
 void setDestinationStatus(DestinationStatus* status){status_=status;}
 void start(const QString& kind,const QString& profileId,const QString& expectedRevision,const QJsonObject& input,JsonReply);
 void inspect(const QString& id,JsonReply);
 // Asks a running provider setup job to stop (a Nextcloud sign-in waiting for the browser,
 // #1872). The job then ends on its own with its provider's answer.
 void cancel(const QString& id,JsonReply);
 // The stop flag of the running provider setup job of this kind for this destination, for the
 // provider handler; a fresh unset flag when none is running.
 std::shared_ptr<std::atomic_bool> cancellation(const QString& profileId,const QString& kind) const;
 void credentialHint(const QString& profileId,const QString& expectedRevision,JsonReply);
 void revealCredentialSecret(const QString& profileId,const QString& expectedRevision,JsonReply);
 // Once per resident: starts an unlock job for each saved S3 keychain profile
 // that is not cached, unless the preference is off. The desktop keyring may
 // show its own unlock prompt: the first job runs alone, and when the keychain is
 // still locked after it, the rest are left for this start (#3136).
 void unlockSavedCredentials();
 QJsonObject shortenerStatus() const;
 QJsonObject destinationCredentials() const;
 // Whether that startup read has run and every job it started has ended. A
 // file-manager upload waits for it (#1105): a resident started for one would
 // otherwise reach the destination before its saved credentials are read.
 bool savedCredentialsSettled() const {return startupUnlockDone_&&startupUnlocks_.isEmpty();}
 // Counts finished storeCredentials and unlockCredentials jobs, whoever started
 // them. ui.snapshot carries it so an open Destinations page asks for its key
 // hint again when the startup unlock ends after the page opened (#600).
 quint64 credentialGeneration() const {return credentialGeneration_;}
 // Whether any destination test, sign-in or credential setup job is running (#2976).
 bool busy() const {return !active_.isEmpty();}
signals:
 void changed(const QString& setupId);
private:
 bool startupUnlockDone_=false;
 // True only while the startup read starts its jobs: one per saved entry, so the 32-job cap doesn't skip any.
 bool startupUnlocking_=false;
 quint64 credentialGeneration_=0;
 QSet<QString> startupUnlocks_;
 // The startup read that runs before the others.
 QString firstStartupUnlock_;
 void startStartupReads();
 struct CompletionContext {std::mutex mutex;SetupService* owner=nullptr;};
 void finish(const QString& id,Error,QJsonObject result={});
 // Whether another destination names this keychain entry too.
 bool entryUsedElsewhere(const QString& profileId,const QString& name) const;
 SettingsService& settings_;
 CredentialStore& credentials_;
 DestinationTester tester_;
 ProviderSetup providerSetup_;
 EncryptChecker encryptChecker_;
 QSet<QString> encryptChecking_;
 NamedCredentials namedCredentials_;
 CredentialBinding credentialBinding_;
 DestinationStatus* status_=nullptr;
 // A running Test's connection fingerprint and credential revision when it started.
 struct TestStart {QString fingerprint;quint64 credentialRevision=0;bool ephemeral=false;};
 QHash<QString,TestStart> testStarts_;
 QSet<QString> ephemeralTests_;
 bool usesCredentialStore(const QJsonObject& profile) const;
 QHash<QString,QJsonObject> jobs_;
 QHash<QString,QJsonObject> shortenerTests_;
 QHash<QString,QString> shortenerStates_;
 QQueue<QString> completed_;
 QSet<QString> active_;
 QHash<QString,QString> entrySlots_;  // setup ID → the keychain entry its store holds
 QHash<QString,std::shared_ptr<std::atomic_bool>> cancellations_; // by job ID
 std::shared_ptr<CompletionContext> completion_;
};
}
