#include "SetupService.h"
#include "ShortenerClient.h"
#include "core/Shorteners.h"
#include "putgd/strings/core.h"
#include <QThreadPool>
#include "core/DestinationCheck.h"
#include "core/EncryptJob.h"
#include <QJsonArray>
#include <QPointer>
#include <QUuid>
#include <optional>
#include "putgd/strings/resident.h"

namespace putgd {
namespace {
Error invalid() {return {"invalid_request",putgd::strings::resident::setup_service::invalid_setup_fields_parameter_types(),{}};}
bool validInput(const QString& kind,const QJsonObject& input) {
 // An SFTP folder path may be up to 4096 bytes (#1871); Proton's folder name keeps its own 255 below.
 if(kind=="createFolder"){
  // SFTP also names the path its test found missing (#1871); Google Drive accepts an optional parentId; Dropbox accepts an optional parentPath; Proton names the folder only.
  if(input.contains("path")&&(input.size()!=2||!input["path"].isString()||input["path"].toString().isEmpty()||input["path"].toString().toUtf8().size()>4096))return false;
  if(input.contains("parentId")&&(input.size()!=2||!input["parentId"].isString()||input["parentId"].toString().isEmpty()||input["parentId"].toString().size()>256))return false;
  if(input.contains("parentPath")&&(input.size()!=2||!input["parentPath"].isString()||input["parentPath"].toString().toUtf8().size()>1024))return false;
  const int expectedSize=(input.contains("path")||input.contains("parentId")||input.contains("parentPath"))?2:1;
  return input.size()==expectedSize&&input["name"].isString()&&!input["name"].toString().isEmpty()&&input["name"].toString().toUtf8().size()<=4096;
 }
 if(kind=="signOut"){
  for(auto it=input.begin();it!=input.end();++it)
   if((it.key()!="localOnly"&&it.key()!="eraseAll")||!it.value().isBool())return false;
  return true;
 }
 // SFTP (#1871): the host key fingerprint the user (or agent) was shown, exactly.
 if(kind=="trustHostKey")return input.size()==1&&input["fingerprint"].isString()&&!input["fingerprint"].toString().isEmpty()&&input["fingerprint"].toString().size()<=128;
 if(kind=="storeSharePassword")return input.size()==2&&input["password"].isString()&&input["password"].toString().size()<=4096&&input["reference"].isString()&&!input["reference"].toString().isEmpty()&&input["reference"].toString().size()<=256;
 // #2079: a destination's Encrypted links passphrase, one line of 1 to 1024 bytes.
 if(kind=="storeEncryptPassphrase")return input.size()==1&&input["passphrase"].isString()&&!input["passphrase"].toString().isEmpty()&&input["passphrase"].toString().normalized(QString::NormalizationForm_C).toUtf8().size()<=1024&&!input["passphrase"].toString().contains('\n')&&!input["passphrase"].toString().contains('\r');
 if(kind=="testShortener"&&!input.isEmpty()) {
  const auto def=input["definition"].toObject();
  if(!shorteners::valid(def))return false;
  if(!input.contains("token"))return input.size()==1;
  return input.size()==2&&shorteners::service(def["service"].toString())->auth!=shorteners::Auth::None&&
      validInput("storeShortenerKey",{{"token",input["token"]}});
 }
 if(kind=="storeShortenerKey")return input.size()==1&&shorteners::validKey(input["token"].toString());
 if(kind=="testDestination") {
  if(input.isEmpty())return true;
  if(input.size()==1&&input.contains("values")) {
   const auto values=input["values"].toObject();
   if(!input["values"].isObject()||values.size()>maximumNamedValues)return false;
   for(auto it=values.begin();it!=values.end();++it)if(it.key().isEmpty()||it.key().size()>300||!it.value().isString()||it.value().toString().size()>65536)return false;
   return true;
  }
  if(input.size()<1||input.size()>3)return false;
  for(auto it=input.begin();it!=input.end();++it) {
   if(it.key()!="accessKey"&&it.key()!="secretKey"&&it.key()!="sessionToken")return false;
   if(!it.value().isString())return false;
   const auto limit=it.key()=="sessionToken"?16384:4096;
   if(it.value().toString().size()>limit)return false;
  }
  return true;
 }
 if(kind!="storeCredentials")return input.isEmpty();
 // Named values of a custom HTTP uploader: {"values":{key:value}}; the provider checks them.
 if(input.size()==1&&input.contains("values")) {
  const auto values=input["values"].toObject();
  if(!input["values"].isObject()||values.size()>maximumNamedValues)return false;
  for(auto it=values.begin();it!=values.end();++it)if(it.key().isEmpty()||it.key().size()>300||!it.value().isString()||it.value().toString().size()>65536)return false;
  return true;
 }
 if(input.size()<2||input.size()>3)return false;
 for(auto it=input.begin();it!=input.end();++it)
  if(it.key()!="accessKey"&&it.key()!="secretKey"&&it.key()!="sessionToken")return false;
 for(const auto& key:{"accessKey","secretKey"})
  if(!input[key].isString()||input[key].toString().isEmpty()||input[key].toString().size()>4096)return false;
 return !input.contains("sessionToken")||(input["sessionToken"].isString()&&input["sessionToken"].toString().size()<=16384);
}
// Signing in, signing out, storing credentials, the account inspection that binds them and a Test
// (which binds a hand-stored Nextcloud app password first) use the same credential: one at a time
// per destination (#1872).
QString activeKey(const QString& profileId,const QString& kind) {
 if(kind.endsWith("Shortener")||kind=="storeShortenerKey")return "shortener:"+profileId;
 // #2079: storing and unlocking one Encrypted links passphrase run one at a time, as for a keychain entry.
 if(kind=="storeEncryptPassphrase"||kind=="unlockEncryptPassphrase")return profileId+"/encryptPassphrase";
 return profileId+"/"+(QStringList{"connectAccount","signOut","forgetCredentials","storeCredentials","inspectAccount","testDestination"}.contains(kind)?QStringLiteral("account"):kind);
}
}
// Destinations whose credentials live in put.gd's credential store: S3, Backblaze B2
// (#282), Cloudflare R2 (#1678), Nextcloud and WebDAV (#1872), and a provider with named values
// when its settings need any (#1361).
bool SetupService::storesKeys(const QJsonObject& profile) {
 const auto provider=profile.value("provider").toString();
 return provider=="s3"||provider=="backblaze-b2"||provider=="cloudflare-r2"||provider=="nextcloud"||provider=="webdav";
}
bool SetupService::usesCredentialStore(const QJsonObject& profile) const {
 if(storesKeys(profile))return true;
 QStringList names;
 return namedCredentials_&&!namedCredentials_(profile,{},&names)&&!names.isEmpty();
}
SetupService::SetupService(SettingsService& settings,CredentialStore& credentials,DestinationTester tester,QObject* parent)
 :QObject(parent),settings_(settings),credentials_(credentials),tester_(std::move(tester)),completion_(std::make_shared<CompletionContext>()) {
 completion_->owner=this;
 // When a server is removed or replaced, retire just its own key. Renames keep it.
 connect(&settings_,&SettingsService::accepted,this,[this,previous=settings_.document()["shorteners"].toArray()]() mutable {
  const auto current=settings_.document();
  for(const auto& value:previous) {
   const auto def=value.toObject();
   const auto id=def["id"].toString();
   const auto replacement=shorteners::find(current,id);
   if(def!=replacement)shortenerStates_.remove(id);
   const auto* service=shorteners::service(def["service"].toString());
   if(service&&service->auth!=shorteners::Auth::None&&shorteners::reference(def)!=shorteners::reference(replacement))
    credentials_.erase("shortener:"+id,shorteners::reference(def),[](Error){});
  }
  previous=current["shorteners"].toArray();
 });
}
SetupService::~SetupService() {
 std::lock_guard lock(completion_->mutex);completion_->owner=nullptr;
}
void SetupService::start(const QString& kind,const QString& profileId,const QString& expectedRevision,const QJsonObject& input,JsonReply reply) {
 if(kind=="testShortener"&&shorteners::retiredHost(input["definition"].toObject())){
  reply({"invalid_request",strings::core::shorteners::retired_host(),{}},{});return;
 }
 if(!QStringList{"storeCredentials","unlockCredentials","testDestination","connectAccount","inspectAccount","createFolder","storeSharePassword","signOut","forgetCredentials","trustHostKey","storeEncryptPassphrase","unlockEncryptPassphrase","storeShortenerKey","unlockShortener","testShortener"}.contains(kind)||!validInput(kind,input)) {reply(invalid(),{});return;}
 const auto metadata=settings_.metadata();
 if(expectedRevision!=settings_.revision()||expectedRevision!=metadata["observedRevision"].toString()) {
  reply({"config_conflict",putgd::strings::resident::setup_service::settings_changed_elsewhere_save_reload(),{}},{});return;
 }
 // A first-run draft can be checked before Settings has created config.json.
 const bool draft=kind=="testShortener"&&input.contains("definition");
 const auto validation=metadata["validation"].toObject();
 const bool firstDraft=draft&&validation["error"].toObject()["code"]=="config_missing";
 if(!validation["ok"].toBool()&&!firstDraft) {
  reply({"config_invalid",putgd::strings::resident::setup_service::fix_the_settings_error_before(),{}},{});return;
 }
 const bool shortening=kind=="storeShortenerKey"||kind=="unlockShortener"||kind=="testShortener";
 const auto saved=shortening&&!firstDraft?shorteners::find(settings_.document(),profileId):QJsonObject{};
 const auto definition=draft?input["definition"].toObject():saved;
 if(draft&&definition["id"]!=profileId){reply(invalid(),{});return;}
 if(shortening&&(definition.isEmpty()||(kind!="testShortener"&&shorteners::service(definition["service"].toString())->auth==shorteners::Auth::None))) {
  reply(invalid(),{});return;
 }
 const auto profiles=settings_.snapshot().profiles;
 if(!shortening&&!profiles.contains(profileId)) {reply({"profile_not_found",putgd::strings::resident::setup_service::save_the_destination_first(),{}},{});return;}
 const auto profile=profiles[profileId];const auto reference=profile["credentials"].toObject();
 if(kind=="createFolder"&&profile["provider"]!="sftp"&&input["name"].toString().size()>255){reply(invalid(),{});return;}
 if(kind=="signOut"&&profile["provider"]!="google-drive"&&profile["provider"]!="dropbox"&&!input.isEmpty()){reply({"invalid_request",putgd::strings::resident::setup_service::only_google_drive_dropbox_destinations(),{}},{});return;}
 const auto key=activeKey(profileId,kind);
 // Destinations can share one keychain entry: a store (or Clear) reads, merges and writes it
 // whole, so only one at a time per entry, from the read through the write (#1890).
 // An unlock holds it too, so a read begun before a store can't put older values back after it.
 const auto encryptReference=profile["encrypt"].toObject()["passphraseCredentials"].toObject();
 const bool encryptKind=kind=="storeEncryptPassphrase"||kind=="unlockEncryptPassphrase";
 // #2079: a Encrypted links passphrase's keychain entry takes the same one-at-a-time slot as any entry.
 // Sign-out and connectAccount also hold the shared keychain-entry slot through completion so two
 // destinations sharing one keychain reference serialize sign-out and detachment (#2346).
 const auto entry=encryptKind?(encryptReference["mode"]=="keychain"&&!encryptReference["reference"].toString().isEmpty()?"keychain:"+encryptReference["reference"].toString():QString())
  :(kind=="storeCredentials"||kind=="unlockCredentials"||kind=="signOut"||kind=="connectAccount"||kind=="forgetCredentials")&&reference["mode"]=="keychain"&&!reference["reference"].toString().isEmpty()?"keychain:"+reference["reference"].toString():QString();
 if(active_.contains(key)||(!entry.isEmpty()&&active_.contains(entry))||(!startupUnlocking_&&active_.size()-entrySlots_.size()>=32)) {reply({"setup_busy",putgd::strings::resident::setup_service::another_setup_step_is_already(),{}},{});return;}
 // Whether put.gd ever saved to this keychain entry: only such a save marks it (#1890).
 const bool storedBefore=kind=="storeCredentials"&&!entry.isEmpty()&&status_&&status_->keychainSaved(reference["reference"].toString());
 const auto id=QUuid::createUuid().toString(QUuid::WithoutBraces);
 jobs_.insert(id,{{"setupId",id},{"kind",kind},{"profileId",profileId},{"state","running"},{"error",Error{}.toJson()}});
 if(draft)jobs_[id]["draft"]=true;
 active_.insert(key);
 if(!entry.isEmpty()){active_.insert(entry);entrySlots_.insert(id,entry);}
 if(kind=="testDestination"&&status_)testStarts_.insert(id,{destinationcheck::fingerprint(profile),status_->credentialRevision(profileId)});
 cancellations_.insert(id,std::make_shared<std::atomic_bool>(false));
 // The keys change from here on, so an earlier check never vouches for the new ones, even
 // when the resident stops before this job ends.
 if(status_&&(kind=="storeCredentials"||kind=="connectAccount"||kind=="signOut"))status_->credentialsChanged(profileId);
 // Only a safe job ID and lifetime context cross the asynchronous boundary.
 // Queue under the lock so destruction cannot race the context passed to Qt.
 const auto complete=[context=completion_,id](Error error) {
  std::lock_guard lock(context->mutex);
  if(auto* owner=context->owner)
   QMetaObject::invokeMethod(owner,[owner,id,error=std::move(error)]() mutable {owner->finish(id,std::move(error));},Qt::QueuedConnection);
 };
 QPointer<SetupService> guarded(this);
 reply({},{{"setupId",id}});
 if(!guarded)return;
 emit changed(id);
 if(!guarded)return;
 if(shortening) {
  const auto ref=shorteners::reference(definition);
  const auto name="shortener:"+profileId;
  if(kind=="testShortener"&&!draft)shortenerTests_.insert(id,definition);
  if(kind=="storeShortenerKey") {
   Credentials value;value.values.insert("token",input["token"].toString());
   credentials_.save(name,ref,std::move(value),complete);
  } else if(kind=="unlockShortener") credentials_.unlock(name,ref,complete);
  else {
   // Only an unchanged service and server may reuse a saved key. A typed key
   // lives just for this check, never on the job or in the credential cache.
   const auto token=input.contains("token")?input["token"].toString():
       !saved.isEmpty()&&shorteners::reference(saved)==ref?shorteners::key(saved,credentials_):QString{};
   QThreadPool::globalInstance()->start([definition,token,complete,flag=cancellations_.value(id)] {
    complete(shorteners::request(definition,token,{},flag).error);
   });
  }
  return;
 }
 if((kind=="testDestination"&&providerSetup_)||QStringList{"connectAccount","inspectAccount","createFolder","storeSharePassword","signOut","trustHostKey"}.contains(kind)) {
  if(!providerSetup_){complete({"setup_unsupported",putgd::strings::resident::setup_service::account_setup_is_unavailable(),{}});return;}
  QJsonObject testInput=input;
  const auto markEphemeral=[&]{
   ephemeralTests_.insert(id);
   if(auto it=testStarts_.find(id);it!=testStarts_.end())it->ephemeral=true;
  };
  if(kind=="testDestination"&&!input.isEmpty()) {
   const auto provider=profile["provider"].toString();
   const bool keyPair=storesKeys(profile);
   QStringList names;
   const bool named=!keyPair&&namedCredentials_&&!namedCredentials_(profile,{},&names);
   if(!keyPair&&!named) {
    markEphemeral();
    complete({"credential_invalid",putgd::strings::resident::setup_service::test_credentials_unsupported(),{}});
    return;
   }
   const auto cached=credentials_.cached(profileId,reference);
   const bool locked=!cached&&!credentials_.notLoaded(profileId,reference).isEmpty();
   if(keyPair) {
    if(input.contains("values")) {
     markEphemeral();
     complete({"credential_invalid",putgd::strings::resident::setup_service::destination_stores_an_access_key(),{}});
     return;
    }
    const auto typedAccess=input["accessKey"].toString();
    const auto typedSecret=input["secretKey"].toString();
    const auto typedToken=input["sessionToken"].toString();
    if(provider!="s3"&&!typedToken.isEmpty()) {
     markEphemeral();
     complete({"credential_invalid",putgd::strings::resident::setup_service::test_session_token_unsupported(),{}});
     return;
    }
    if(typedAccess.isEmpty()&&typedSecret.isEmpty()&&typedToken.isEmpty()) {
     testInput={};
    } else {
     markEphemeral();
     const auto access=!typedAccess.isEmpty()?typedAccess:(cached?cached->accessKey:QString());
     const auto secret=!typedSecret.isEmpty()?typedSecret:(cached?cached->secretKey:QString());
     // Replace both key ID and secret key without inheriting an old STS session token from another key pair.
     const auto token=provider=="s3"?(!typedToken.isEmpty()?typedToken:((typedAccess.isEmpty()||typedSecret.isEmpty())&&cached?cached->sessionToken:QString())):QString();
     if(access.isEmpty()||secret.isEmpty()) {
      QString message;
      if(locked) {
       message=provider=="backblaze-b2"?putgd::strings::resident::setup_service::test_missing_b2_locked()
        :provider=="webdav"?putgd::strings::resident::setup_service::test_missing_webdav_locked()
        :provider=="nextcloud"?putgd::strings::resident::setup_service::test_missing_nextcloud_locked()
        :putgd::strings::resident::setup_service::test_missing_s3_locked();
      } else if(access.isEmpty()&&secret.isEmpty()) {
       message=putgd::strings::resident::setup_service::test_missing_s3_pair();
      } else if(access.isEmpty()) {
       message=provider=="backblaze-b2"?putgd::strings::resident::setup_service::test_missing_b2_access_key()
        :provider=="webdav"?putgd::strings::resident::setup_service::test_missing_webdav_user()
        :provider=="nextcloud"?putgd::strings::resident::setup_service::test_missing_nextcloud_user()
        :putgd::strings::resident::setup_service::test_missing_s3_access_key();
      } else {
       message=provider=="backblaze-b2"?putgd::strings::resident::setup_service::test_missing_b2_secret_key()
        :provider=="webdav"?putgd::strings::resident::setup_service::test_missing_webdav_password()
        :provider=="nextcloud"?putgd::strings::resident::setup_service::test_missing_nextcloud_password()
        :putgd::strings::resident::setup_service::test_missing_s3_secret_key();
      }
      complete({"credential_setup_required",message,{{"reason",locked?QStringLiteral("unlock_required"):QStringLiteral("incomplete")}}});
      return;
     }
     testInput={{"accessKey",access},{"secretKey",secret},{"sessionToken",token}};
    }
   } else {
    if(!input.contains("values")) {
     markEphemeral();
     complete({"credential_invalid",putgd::strings::resident::setup_service::destination_stores_named_values_not(),{}});
     return;
    }
    const auto rawValues=input["values"].toObject();
    QMap<QString,QString> typed,unknown;
    for(auto it=rawValues.begin();it!=rawValues.end();++it) {
     if(!names.contains(it.key())||((provider=="google-drive"||provider=="dropbox")&&it.key()=="oauthSessionJson"))unknown.insert(it.key(),it.value().toString());
     else if(!it.value().toString().isEmpty())typed.insert(it.key(),it.value().toString());
    }
    if(!unknown.isEmpty()) {
     markEphemeral();
     if(auto error=namedCredentials_(profile,unknown,&names)){complete(error);return;}
     complete({"credential_invalid",putgd::strings::resident::setup_service::destination_stores_named_values_not(),{}});
     return;
    }
    if(typed.isEmpty()) {
     testInput={};
    } else {
     markEphemeral();
     if(auto error=namedCredentials_(profile,typed,&names)){complete(error);return;}
     const bool optionalNamed=provider=="sftp"||provider=="google-drive"||provider=="dropbox"||provider=="catbox";
     QJsonObject mergedValues;QStringList missing;
     for(const auto& name:std::as_const(names)) {
      if(typed.contains(name))mergedValues.insert(name,typed.value(name));
      else if(cached&&cached->values.contains(name))mergedValues.insert(name,cached->values.value(name));
      else if(optionalNamed)mergedValues.insert(name,QString());
      else missing.append(name);
     }
     if(!missing.isEmpty()&&locked) {
      complete({"credential_setup_required",putgd::strings::resident::setup_service::test_missing_http_locked(),{{"reason","unlock_required"},{"missing",QJsonArray::fromStringList(missing)}}});
      return;
     }
     testInput={{"values",mergedValues}};
    }
   }
  }
  const Destination destination{profile["provider"].toString(),profileId,expectedRevision,profile["settings"].toObject(),reference};
  auto finish=[context=completion_,id](Error error,QJsonObject result){
   std::lock_guard lock(context->mutex);if(auto* owner=context->owner)QMetaObject::invokeMethod(owner,[owner,id,error,result]{owner->finish(id,error,result);},Qt::QueuedConnection);
  };
  auto event=[context=completion_,id](QJsonObject value){
   std::lock_guard lock(context->mutex);if(auto* owner=context->owner)QMetaObject::invokeMethod(owner,[owner,id,value]{if(owner->jobs_.contains(id)&&owner->jobs_[id]["state"]=="running"){auto job=owner->jobs_[id];job["event"]=value;owner->jobs_[id]=job;emit owner->changed(id);}},Qt::QueuedConnection);
  };
  providerSetup_(kind,destination,testInput,std::move(finish),std::move(event));
 }else if(kind=="storeEncryptPassphrase"||kind=="unlockEncryptPassphrase") {
  // #2079: kept like any other secret, in its own entry beside the destination's keys.
  const auto passphraseReference=profile["encrypt"].toObject()["passphraseCredentials"].toObject();
  if(passphraseReference.isEmpty()){complete({"encrypt_passphrase_unset",putgd::strings::resident::setup_service::choose_on_with_a_passphrase(),{}});return;}
  if(kind=="storeEncryptPassphrase"){Credentials value;value.values.insert("passphrase",input["passphrase"].toString());credentials_.save(encryptPassphraseId(profileId),passphraseReference,std::move(value),complete);}
  else credentials_.unlock(encryptPassphraseId(profileId),passphraseReference,complete);
 }else if(kind=="storeCredentials") {
  QStringList names;
  const bool named=namedCredentials_&&!namedCredentials_(profile,{},&names);
  if(named!=input.contains("values")) {complete({"credential_invalid",named?putgd::strings::resident::setup_service::destination_stores_named_values_not():putgd::strings::resident::setup_service::destination_stores_an_access_key(),{}});return;}
  Credentials value;
  if(named) {
   QMap<QString,QString> typed;const auto values=input["values"].toObject();
   for(auto it=values.begin();it!=values.end();++it)typed.insert(it.key(),it.value().toString());
   if(auto error=namedCredentials_(profile,typed,&names)) {complete(error);return;}
   // Values typed now replace stored ones; the rest are kept from the loaded set.
   const bool sftp=profile["provider"]=="sftp";
   const bool gdrive=profile["provider"]=="google-drive";
   const bool dropbox=profile["provider"]=="dropbox";
   const bool oauthProvider=gdrive||dropbox;
   // A Catbox userhash is optional too: an empty one clears it.
   const bool optionalNamed=sftp||oauthProvider||profile["provider"]=="catbox";
   const auto merge=[names,typed,optionalNamed](const std::optional<Credentials>& loaded,Credentials& merged){
    QStringList missing;
    for(const auto& name:std::as_const(names)) {
     if(typed.contains(name))merged.values.insert(name,typed.value(name));
     else if(loaded&&loaded->values.contains(name))merged.values.insert(name,loaded->values.value(name));
     // SFTP password/passphrase (#1871) and OAuth custom client/session (#2346, #2359) are each optional.
     else if(optionalNamed)merged.values.insert(name,QString());
     else missing.append(name);
    }
    return missing;
   };
   const auto cached=credentials_.cached(profileId,reference);
   QStringList untyped;for(const auto& name:std::as_const(names))if(!typed.contains(name))untyped.append(name);
   // OAuth providers (#2349, #2359): coordinate client-only saves with CredentialStore generations so a
   // queued save cannot overwrite a freshly rotated OAuth refresh session with an older snapshot.
   struct OAuthCommit : std::enable_shared_from_this<OAuthCommit> {
    QPointer<SetupService> service;
    CredentialStore* store=nullptr;
    QString profileId;
    QJsonObject reference;
    std::function<QStringList(const std::optional<Credentials>&,Credentials&)> merge;
    std::function<void(Error)> complete;
    std::shared_ptr<std::atomic_bool> cancelled;
    void run(std::optional<Credentials> base,int retriesLeft) {
     if(!service)return;
     if(cancelled&&cancelled->load()){complete({"cancelled",putgd::strings::resident::setup_service::cancelled_credentials_werent_changed(),{}});return;}
     Credentials merged;
     if(const auto missing=merge(base,merged);!missing.isEmpty()){
      complete({"credential_incomplete",putgd::strings::resident::setup_service::enter_all_required_secrets_destination(),{{"missing",QJsonArray::fromStringList(missing)}}});
      return;
     }
     if(merged.values.isEmpty()){complete({"credential_invalid",putgd::strings::resident::setup_service::destination_has_no_secret_values(),{}});return;}
     if(!base){store->save(profileId,reference,std::move(merged),complete);return;}
     auto self=shared_from_this();
     store->updateIfGeneration(profileId,reference,base->generation,std::move(merged),
      [self=std::move(self),retriesLeft](Error e,quint64){
       if(!self->service)return;
       if(!e){self->complete({});return;}
       if(self->cancelled&&self->cancelled->load()&&!e.details["durableWriteCommitted"].toBool()){self->complete({"cancelled",putgd::strings::resident::setup_service::cancelled_credentials_werent_changed(),{}});return;}
       if(e.code==QLatin1String("credential_stale")&&!e.details["durableWriteCommitted"].toBool()&&retriesLeft>0){
        if(const auto latest=self->store->cached(self->profileId,self->reference)){
         self->run(latest,retriesLeft-1);
         return;
        }
       }
       self->complete(std::move(e));
      });
    }
   };
   const auto commitOAuth=[guarded,store=&credentials_,profileId,reference,merge,complete,cancelled=cancellations_.value(id)](std::optional<Credentials> base){
    auto commit=std::make_shared<OAuthCommit>();
    commit->service=guarded;commit->store=store;commit->profileId=profileId;commit->reference=reference;
    commit->merge=merge;commit->complete=complete;commit->cancelled=cancelled;
    commit->run(std::move(base),3);
   };
   // Both SFTP secrets (or OAuth client + session) live in one keychain entry: one stored alone keeps the other.
   if(optionalNamed&&reference["mode"]=="keychain"&&!cached&&!untyped.isEmpty()) {
    credentials_.unlock(profileId,reference,[guarded,profileId,reference,merge,untyped,complete,storedBefore,oauthProvider,dropbox,commitOAuth,cancelled=cancellations_.value(id)](Error error){
     if(!guarded)return;
     // setup.cancel while the entry was being read: nothing is written.
     if(cancelled&&cancelled->load()){complete({"cancelled",putgd::strings::resident::setup_service::cancelled_credentials_werent_changed(),{}});return;}
     // No saved entry yet: nothing to keep. A keychain that still holds the entry locked (after a
     // dismissed prompt) can also answer "not found", so that counts only while put.gd never
     // stored credentials for this destination.
     if(error&&(!error.details["missing"].toBool()||storedBefore)) {
      complete({"credential_incomplete",dropbox
       ?putgd::strings::resident::setup_service::select_unlock_saved_credentials_first()
       :oauthProvider
       ?putgd::strings::resident::setup_service::unlock_oauth_client()
       :putgd::strings::resident::setup_service::unlock_password(),
       {{"missing",QJsonArray::fromStringList(untyped)}}});
      return;
     }
     const auto loaded=error?std::nullopt:guarded->credentials_.cached(profileId,reference);
     if(oauthProvider){commitOAuth(loaded);return;}
     Credentials merged;merge(loaded,merged);
     guarded->credentials_.save(profileId,reference,std::move(merged),complete);
    });
    return;
   }
   if(oauthProvider){commitOAuth(cached);return;}
   if(const auto missing=merge(cached,value);!missing.isEmpty()) {complete({"credential_incomplete",putgd::strings::resident::setup_service::enter_all_required_secrets_destination(),{{"missing",QJsonArray::fromStringList(missing)}}});return;}
   if(value.values.isEmpty()) {complete({"credential_invalid",putgd::strings::resident::setup_service::destination_has_no_secret_values(),{}});return;}
  }else value={input["accessKey"].toString(),input["secretKey"].toString(),input["sessionToken"].toString()};
  // A provider that binds a key pair to where it was given keeps that binding beside it.
  if(!named&&credentialBinding_)if(const auto bound=credentialBinding_(profile);!bound.isEmpty())value.sessionToken=bound;
  credentials_.save(profileId,reference,std::move(value),complete);
 }else if(kind=="forgetCredentials") {
  // #3090: for a destination about to be removed. The entry stays when something else uses it, or when put.gd didn't write it.
  const auto name=reference["reference"].toString();
  const auto kept=entry.isEmpty()?QStringLiteral("session"):entryUsedElsewhere(profileId,name)?QStringLiteral("shared")
   :!status_||!status_->keychainSaved(name)?QStringLiteral("not_saved_by_putgd"):QString();
  const auto done=[context=completion_,id,name,kept](Error error,QJsonObject result) {
   std::lock_guard lock(context->mutex);
   if(auto* owner=context->owner)QMetaObject::invokeMethod(owner,[owner,id,name,kept,error,result] {
    if(!error&&kept.isEmpty()&&owner->status_)owner->status_->keychainErased(name);
    owner->finish(id,error,error?QJsonObject{}:kept.isEmpty()?result:QJsonObject{{"deleted",false},{"kept",kept}});
   },Qt::QueuedConnection);
  };
  if(!kept.isEmpty())done({},{});
  else if(profile["provider"]=="proton-drive") {
   if(!providerSetup_){done({"setup_unsupported",putgd::strings::resident::setup_service::account_setup_is_unavailable(),{}},{});return;}
   // #3151: Proton's helper keeps this login, and the password for share links beside it. An edited configuration
   // can give that password the name of a login, which then stays.
   const auto password=profile["settings"].toObject()["sharePasswordReference"].toString();
   const auto profiles=settings_.snapshot().profiles;bool shared=false;
   for(auto it=profiles.cbegin();it!=profiles.cend();++it)shared|=it.key()!=profileId&&(*it)["settings"].toObject()["sharePasswordReference"]==password;
   providerSetup_(kind,{profile["provider"].toString(),profileId,expectedRevision,profile["settings"].toObject(),reference},
    password.isEmpty()||shared||password==name||entryUsedElsewhere(profileId,password)?QJsonObject{}:QJsonObject{{"passwordReference",password}},done,[](QJsonObject){});
  }else credentials_.eraseEntry(profileId,reference,[done](Error error){done(error,{{"deleted",true}});});
 }else if(kind=="unlockCredentials"){
  // At startup, only destinations with saved credentials may ask a locked oo7 keyring to open (#3969).
  const bool quiet=startupUnlocking_&&status_&&!status_->keychainSaved(reference["reference"].toString());
  if(quiet)credentials_.setAllowCollectionUnlock(false);
  credentials_.unlock(profileId,reference,complete);
  if(quiet)credentials_.setAllowCollectionUnlock(true);
 }
 else if(tester_)tester_(profileId,profile,complete);
 else complete({"test_unsupported",putgd::strings::resident::setup_service::resident_has_no_destination_test(),{}});
}
QJsonObject SetupService::shortenerStatus() const {
 QJsonObject states;
 for(const auto& value:settings_.document()["shorteners"].toArray()){
  const auto def=value.toObject();
  const auto id=def["id"].toString();
  const auto* service=shorteners::service(def["service"].toString());
  const bool locked=service&&service->auth!=shorteners::Auth::None&&shorteners::key(def,credentials_).isEmpty();
  states[id]=locked?QStringLiteral("locked"):shortenerStates_.value(id,"untested");
 }
 return states;
}
QJsonObject SetupService::destinationCredentials() const {
 QJsonObject states;
 const auto profiles=settings_.snapshot().profiles;
 for(auto it=profiles.cbegin();it!=profiles.cend();++it){
  const auto& profile=*it;const auto provider=profile["provider"].toString();
  const auto reference=profile["credentials"].toObject();
  const auto cached=credentials_.cached(it.key(),reference);
  const bool keychain=reference["mode"]==QLatin1String("keychain")&&!reference["reference"].toString().isEmpty();
  const bool locked=keychain&&!cached&&(!status_||status_->keychainSaved(reference["reference"].toString()))&&!credentials_.notLoaded(it.key(),reference).isEmpty();
  bool available=true;
  if(storesKeys(profile))available=bool(cached);
  else if(provider=="google-drive"||provider=="dropbox")available=cached&&!cached->values.value("oauthSessionJson").isEmpty();
  else if(provider=="gcs")available=cached&&!cached->values.value("serviceAccountJson").isEmpty();
  else if(provider=="catbox")available=cached&&!cached->values.value("userhash").isEmpty();
  else if(provider=="custom-http"){QStringList names;if(namedCredentials_&&!namedCredentials_(profile,{},&names))for(const auto& n:std::as_const(names))if(!cached||!cached->values.contains(n)){available=false;break;}}
  states[it.key()]=available?QStringLiteral("available"):locked?QStringLiteral("locked"):QStringLiteral("missing");
 }
 return states;
}
bool SetupService::entryUsedElsewhere(const QString& profileId,const QString& name) const {
 const auto names=[&name](const QJsonValue& value){const auto reference=value.toObject();return reference["mode"]=="keychain"&&reference["reference"]==name;};
 const auto profiles=settings_.snapshot().profiles;
 for(auto it=profiles.cbegin();it!=profiles.cend();++it)
  if(it.key()!=profileId&&names((*it)["credentials"]))return true;     // a passphrase never shares an entry with a login
 return false;
}
void SetupService::unlockSavedCredentials() {
 if(std::exchange(startupUnlockDone_,true))return;
 startStartupReads();
}
// GNOME asks for a locked keychain's password once for each read, also after Cancel (#3136). So the first
// read runs alone, and finish() comes back here for the rest, as the settings are by then.
void SetupService::startStartupReads() {
 const auto snapshot=settings_.snapshot();
 if(!snapshot.unlockCredentialsAtStartup||!settings_.metadata()["validation"].toObject()["ok"].toBool())return;
 QList<QPair<QString,QString>> reads,quietReads; // job kind and profile or shortener ID
 for(const auto& value:snapshot.document["shorteners"].toArray()){
  const auto def=value.toObject();
  if(shorteners::service(def["service"].toString())->auth!=shorteners::Auth::None&&shorteners::key(def,credentials_).isEmpty())
   reads.append({"unlockShortener",def["id"].toString()});
 }
 for(auto it=snapshot.profiles.cbegin();it!=snapshot.profiles.cend();++it){
  // #2079: a Encrypted links passphrase saved to the keychain is read once at startup too.
  const auto encrypt=it.value()["encrypt"].toObject();const auto encryptReference=encrypt["passphraseCredentials"].toObject();
  if(encrypt["mode"]=="passphrase"&&encryptReference["mode"]=="keychain"&&!credentials_.cached(encryptPassphraseId(it.key()),encryptReference))
   reads.append({"unlockEncryptPassphrase",it.key()});
  const auto reference=it.value()["credentials"].toObject();
  if(!usesCredentialStore(it.value())||reference["mode"]!="keychain"||credentials_.cached(it.key(),reference))continue;
  // Run every read that may prompt before quiet reads of unsaved destinations (#3969).
  if(status_&&!status_->keychainSaved(reference["reference"].toString()))quietReads.append({"unlockCredentials",it.key()});
  else reads.append({"unlockCredentials",it.key()});
 }
 reads+=quietReads;
 const bool first=firstStartupUnlock_.isEmpty();
 if(!first){
  const auto done=jobs_.value(firstStartupUnlock_);reads.removeAll({done["kind"].toString(),done["profileId"].toString()});
  // Still locked after its question: someone cancelled it, and put.gd asks no more by itself.
  if(reads.isEmpty()||credentials_.keychainLocked())return;
 }
 const QPointer<SetupService> guarded(this);
 startupUnlocking_=true;
 for(const auto& [kind,profileId]:std::as_const(reads)){
  start(kind,profileId,settings_.revision(),{},[&](Error error,QJsonObject result){
   if(error)return;
   const auto id=result["setupId"].toString();startupUnlocks_.insert(id);
   if(first)firstStartupUnlock_=id;
  });
  if(!guarded)return;
  if(first&&!firstStartupUnlock_.isEmpty())break;
 }
 startupUnlocking_=false;
 // An unlock someone already started for a profile holds the gate as well.
 for(auto job=jobs_.cbegin();job!=jobs_.cend();++job)
  if((*job)["kind"]=="unlockCredentials"&&(*job)["state"]=="running"&&snapshot.profiles.contains((*job)["profileId"].toString()))startupUnlocks_.insert(job.key());
}
void SetupService::credentialHint(const QString& profileId,const QString& expectedRevision,JsonReply reply) {
 if(expectedRevision!=settings_.revision()){reply({"config_conflict",putgd::strings::resident::setup_service::settings_changed_elsewhere_reload_before(),{}},{});return;}
 const auto profiles=settings_.snapshot().profiles;
 if(!profiles.contains(profileId)){reply({"profile_not_found",putgd::strings::resident::setup_service::destination_is_not_saved_yet(),{}},{});return;}
 const auto profile=profiles[profileId];const auto reference=profile["credentials"].toObject();
 // A UI hint never unlocks or reads the OS secret store. Explicit credential
 // setup already owns that consent, and only this bounded hint leaves its cache.
 const auto cached=credentials_.cached(profileId,reference);
 const bool keychain=reference["mode"]==QLatin1String("keychain")&&!reference["reference"].toString().isEmpty();
 const bool locked=keychain&&!cached&&(!status_||status_->keychainSaved(reference["reference"].toString()))&&!credentials_.notLoaded(profileId,reference).isEmpty();
 QJsonObject hint{{"available",bool(cached)},{"mode",reference["mode"]},{"locked",locked}};
 // #2079: whether the Encrypted links passphrase is loaded, never the passphrase.
 if(const auto encryptReference=profile["encrypt"].toObject()["passphraseCredentials"].toObject();!encryptReference.isEmpty())hint["encryptPassphraseLoaded"]=bool(credentials_.cached(encryptPassphraseId(profileId),encryptReference));
 if(cached){hint["accessKeyHint"]=cached->accessKey.size()>4?cached->accessKey.left(4)+QString::fromUtf8("…"):QString::fromUtf8("••••");hint["secretStored"]=!cached->secretKey.isEmpty();hint["tokenStored"]=!cached->sessionToken.isEmpty();}
 // Named values: which of the names the settings need are loaded, never a value.
 QStringList names;
 if(namedCredentials_&&!namedCredentials_(profile,{},&names)) {
  QJsonArray stored,missing;
  // SFTP, Google Drive, and Dropbox store unused optional secrets as empty: those are not stored.
  const bool optionalEmpty=profile["provider"]=="sftp"||profile["provider"]=="google-drive"||profile["provider"]=="dropbox"||profile["provider"]=="catbox";
  for(const auto& name:std::as_const(names))(cached&&cached->values.contains(name)&&(!optionalEmpty||!cached->values.value(name).isEmpty())?stored:missing).append(name);
  hint["storedValues"]=stored;hint["missingValues"]=missing;hint.remove("accessKeyHint");hint.remove("secretStored");hint.remove("tokenStored");
 }
 reply({},hint);
}
void SetupService::revealCredentialSecret(const QString& profileId,const QString& expectedRevision,JsonReply reply) {
 const auto metadata=settings_.metadata();
 if(expectedRevision!=settings_.revision()||expectedRevision!=metadata["observedRevision"].toString()){
  reply({"config_conflict",putgd::strings::resident::setup_service::settings_changed_elsewhere_reload_before(),{}},{});return;
 }
 if(!metadata["validation"].toObject()["ok"].toBool()){
  reply({"config_invalid",putgd::strings::resident::setup_service::view_credentials_invalid_settings(),{}},{});return;
 }
 const auto profiles=settings_.snapshot().profiles;
 if(!profiles.contains(profileId)){reply({"profile_not_found",putgd::strings::resident::setup_service::save_the_destination_before_showing(),{}},{});return;}
 const auto profile=profiles[profileId];
 if(profile["provider"]!="s3"&&profile["provider"]!="backblaze-b2"&&profile["provider"]!="cloudflare-r2"){reply({"setup_unsupported",putgd::strings::resident::setup_service::destination_has_no_stored_secret(),{}},{});return;}
 const auto cached=credentials_.cached(profileId,profile["credentials"].toObject());
 if(!cached){reply({"credential_setup_required",putgd::strings::resident::setup_service::unlock_before_save(),{}},{});return;}
 reply({},{{"secretKey",cached->secretKey}});
}
void SetupService::inspect(const QString& id,JsonReply reply) {
 const auto found=jobs_.constFind(id);
 if(found==jobs_.cend()) {reply({"setup_not_found",putgd::strings::resident::setup_service::setup_job_is_no_longer(),{}},{});return;}
 reply({},*found);
}
void SetupService::cancel(const QString& id,JsonReply reply) {
 const auto found=jobs_.constFind(id);
 if(found==jobs_.cend()){reply({"setup_not_found",putgd::strings::resident::setup_service::setup_job_is_no_longer(),{}},{});return;}
 const auto flag=cancellations_.value(id);
 if((*found)["state"]!="running"||!flag){reply({},{{"cancelRequested",false}});return;}
 flag->store(true);reply({},{{"cancelRequested",true}});
}
std::shared_ptr<std::atomic_bool> SetupService::cancellation(const QString& profileId,const QString& kind) const {
 for(auto job=jobs_.cbegin();job!=jobs_.cend();++job)
  if((*job)["profileId"]==profileId&&(*job)["kind"]==kind&&(*job)["state"]=="running"&&cancellations_.contains(job.key()))return cancellations_.value(job.key());
 return std::make_shared<std::atomic_bool>(false);
}
void SetupService::finish(const QString& id,Error error,QJsonObject result) {
 const auto found=jobs_.find(id);if(found==jobs_.end()||(*found)["state"]!="running")return;
 const bool ephemeral=ephemeralTests_.contains(id);
 // #2079: a passed Test goes on to the encrypted-page check before it reports, unless cancelled or using unsaved test credentials.
 if((*found)["kind"]=="testDestination"&&!error&&!ephemeral&&encryptChecker_&&!encryptChecking_.contains(id)&&!(cancellations_.value(id)&&cancellations_.value(id)->load())) {
  const auto profileId=(*found)["profileId"].toString();const auto profiles=settings_.snapshot().profiles;
  // The check runs only on the connection this Test checked: one saved since it began is untested.
  const auto started=testStarts_.constFind(id);
  if(status_&&profiles.contains(profileId)&&started!=testStarts_.cend()&&(destinationcheck::fingerprint(profiles.value(profileId))!=started->fingerprint||status_->credentialRevision(profileId)!=started->credentialRevision))
   result["encrypt"]=QJsonObject{{"state","untested"},{"reason",putgd::strings::resident::setup_service::the_destination_changed_during_the()}};
  else if(profiles.contains(profileId)) {
   encryptChecking_.insert(id);
   auto event=*found;event["event"]=QJsonObject{{"step","encrypt"},{"status","running"}};*found=event;emit changed(id);
   QPointer<SetupService> guarded(this);
   const auto flag=cancellations_.value(id);
   encryptChecker_(profileId,profiles.value(profileId),flag,[guarded,id,result,flag](QJsonObject encrypt) mutable {
    if(!guarded)return;
    // A Cancel the check saw, or one that came while it cleaned up, ends the Test cancelled; the
    // connection it already checked stays passed.
    const bool cancelled=encrypt.value("state")=="cancelled"||(flag&&flag->load());
    if(cancelled)encrypt["state"]=QStringLiteral("cancelled");
    if(!encrypt.isEmpty())result["encrypt"]=encrypt;
    guarded->finish(id,cancelled?Error{"cancelled",putgd::strings::resident::setup_service::the_connection_test_passed_but(),{{"connectionPassed",true}}}:Error{},result);
    guarded->encryptChecking_.remove(id);
   });
   return;
  }
 }
 cancellations_.remove(id);
 ephemeralTests_.remove(id);
 if(ephemeral&&!error)result["ephemeralCredentials"]=true;
 auto& record=*found;record.remove("event");record["result"]=result;record["state"]=error?"failed":"completed";record["error"]=error.toJson();
 const auto shortenerId=record["profileId"].toString();
 if(record["kind"]=="testShortener"){
  const auto definition=shortenerTests_.take(id);
  if(!definition.isEmpty()&&definition==shorteners::find(settings_.document(),shortenerId))
   shortenerStates_[shortenerId]=error?"failed":"passed";
 }
 if(record["kind"]=="storeShortenerKey"&&!error)shortenerStates_.remove(shortenerId);
 active_.remove(activeKey(record["profileId"].toString(),record["kind"].toString()));
 if(const auto entry=entrySlots_.take(id);!entry.isEmpty()) {
  active_.remove(entry);
  if(!error&&(record["kind"]=="storeCredentials"||record["kind"]=="connectAccount")&&status_)status_->keychainWritten(entry.mid(QStringLiteral("keychain:").size()));
 }
 startupUnlocks_.remove(id);
 if(record["kind"]=="storeCredentials"||record["kind"]=="unlockCredentials"||record["kind"]=="storeEncryptPassphrase"||record["kind"]=="unlockEncryptPassphrase")++credentialGeneration_;
 // The record of the destination's last check changes before anyone hears the job ended.
 const auto started=testStarts_.take(id);
 if(status_) {
  const auto profileId=record["profileId"].toString();
  if(record["kind"]=="testDestination"&&!started.ephemeral)status_->testFinished(profileId,started.fingerprint,started.credentialRevision,error.details.value("connectionPassed").toBool()?Error{}:error);
  // New keys, or a Proton sign-in, are another connection than the one checked before.
  else if(!error&&(record["kind"]=="storeCredentials"||record["kind"]=="connectAccount"||record["kind"]=="signOut"))status_->credentialsChanged(profileId);
 }
 completed_.enqueue(id);while(completed_.size()>64)jobs_.remove(completed_.dequeue());
 if(id==firstStartupUnlock_){const QPointer<SetupService> guarded(this);startStartupReads();if(!guarded)return;}
 emit changed(id);
}
}
