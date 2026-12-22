#include "core/AnnotationDefaults.h"
#include "ViewState.h"
#include "core/Shorteners.h"
#include <QRegularExpression>
#include <QJsonArray>
#include <QDir>
#include <QJsonDocument>
#include <QStringList>
#include <cmath>
#include "putgd/strings/ui.h"
namespace putgd {
namespace {
const QStringList& s3Keys() {static const QStringList value{"linkMode","linkValidityDays","bucket","region","endpoint","objectPrefix","storageClass","aclMode","publicUrlBase","addressing","connectTimeoutMs","requestTimeoutMs","lowSpeedBytesPerSecond","lowSpeedTimeSeconds"};return value;}
const QStringList& protonKeys() {static const QStringList value{"accountRootUid","folderUid","folderName","shareByDefault","linkExpirationDays","sharePasswordReference","requestTimeoutMs"};return value;}
const QStringList& b2Keys() {static const QStringList value{"apiUrl","bucket","objectPrefix","linkMode","linkValidityDays","publicUrlBase","connectTimeoutMs","requestTimeoutMs"};return value;}
const QStringList& r2Keys() {static const QStringList value{"accountId","jurisdiction","bucket","objectPrefix","linkMode","linkValidityDays","publicUrlBase","connectTimeoutMs","requestTimeoutMs","lowSpeedBytesPerSecond","lowSpeedTimeSeconds"};return value;}
// Nextcloud and WebDAV (#1872): addresses, the folder, the plain HTTP switch and the account's name.
const QStringList& davKeys() {static const QStringList value{"server","folder","allowInsecureHttp","accountName","address","linkBase"};return value;}
const QStringList& sftpKeys() {static const QStringList value{"server","user","folder","publicUrlBase","hostKeyFingerprint","keyFile"};return value;}
const QStringList& gcsKeys() {static const QStringList value{"apiUrl","bucket","objectPrefix","linkMode","linkValidityDays","publicUrlBase","storageClass","connectTimeoutMs","requestTimeoutMs"};return value;}
const QStringList& gdriveKeys() {static const QStringList value{"apiUrl","accountId","accountName","folderId","folderName","shareByDefault","connectTimeoutMs","requestTimeoutMs"};return value;}
const QStringList& dropboxKeys() {static const QStringList value{"apiUrl","accountId","accountName","folderPath","folderName","shareByDefault","connectTimeoutMs","requestTimeoutMs"};return value;}
// Uguu: the server address and its connection settings.
const QStringList& uguuKeys() {static const QStringList value{"server","allowInsecureHttp","connectTimeoutMs","requestTimeoutMs"};return value;}
// Catbox and Litterbox: the service address, how Catbox uploads and how long Litterbox keeps files.
const QStringList& catboxKeys() {static const QStringList value{"apiUrl","useUserhash","expiry","connectTimeoutMs","requestTimeoutMs"};return value;}
const QStringList& imgurKeys() {static const QStringList value{"account","browser","browserPath","uploadUrl","requestTimeoutMs"};return value;}
const QStringList& providerKeys(const QString& provider){return provider=="s3"?s3Keys():provider=="backblaze-b2"?b2Keys():provider=="cloudflare-r2"?r2Keys():provider=="nextcloud"||provider=="webdav"?davKeys():provider=="sftp"?sftpKeys():provider=="gcs"?gcsKeys():provider=="google-drive"?gdriveKeys():provider=="dropbox"?dropboxKeys():provider=="uguu"?uguuKeys():provider=="catbox"||provider=="litterbox"?catboxKeys():provider=="imgur"?imgurKeys():protonKeys();}
// A custom HTTP uploader (#1361) keeps lists of rows. A row marked secret may carry
// its name only, so a typed or imported token can never ride in a checkpoint.
const QStringList& uploaderScalars() {static const QStringList value{"allowInsecureHttp","body","connectTimeoutMs","data","dataSecret","deletionUrl","errorMessage","fileFormName","requestMethod","requestTimeoutMs","requestUrl","responseUrl","thumbnailUrl"};return value;}
const QStringList& limitKeys() {static const QStringList value{"maxFiles","pendingOperations","concurrentUploads","maxFileBytes","maxBatchBytes","pendingArtifactBytes","pendingImageBytes","clipboardTextBytes","imagePixels","imageBytes","recordingAnimationSeconds","recordingAnimationEdge"};return value;}
const QStringList& retentionKeys() {static const QStringList value{"failedArtifactDays","recentActivityLimit","previewCacheBytes","historyRetentionDays","keepHistoryThumbnails","unlimitedPreviews","logDays","logBytes"};return value;}
const QStringList& filterKeys() {static const QStringList value{"search","category","mime","profileId","uploadStatus","localStatus","remoteStatus","from","to"};return value;}
bool fields(const QJsonValue& value,const QStringList& allowed){if(!value.isObject())return false;const auto object=value.toObject();for(auto it=object.begin();it!=object.end();++it)if(!allowed.contains(it.key()))return false;return true;}
bool scalars(const QJsonValue& value,const QStringList& allowed,bool strings=false){if(!fields(value,allowed))return false;const auto object=value.toObject();for(auto v:object)if(strings?!v.isString():(v.isArray()||v.isObject()||v.isUndefined()))return false;return true;}
bool stringArray(const QJsonValue& value,int maximum=1000);
bool appearanceDraft(const QJsonValue& value){
 if(!fields(value,{"theme","accent","overrides"}))return false;
 const auto appearance=value.toObject();const auto overrides=appearance["overrides"];
 if(!appearance["theme"].isString()||!(appearance["accent"].isUndefined()||appearance["accent"].isNull()||appearance["accent"].isString()))return false;
 if(overrides.isUndefined())return true;
 if(!fields(overrides,{"dark","light"}))return false;
 for(const auto& scheme:overrides.toObject())if(!scalars(scheme,QStringList(scheme.toObject().keys()),true)||scheme.toObject().size()>64)return false;
 return true;
}
// #1804: Check captures for sensitive text before uploading, {enabled, categories}.
// #1820: kinds maps each kind to off, warn or redact.
bool sensitiveDraft(const QJsonValue& value){
 if(!fields(value,{"enabled","categories","kinds"}))return false;
 const auto check=value.toObject();const auto kinds=check["kinds"];
 if(!kinds.isUndefined()&&(!kinds.isObject()||kinds.toObject().size()>7))return false;
 for(const auto& choice:kinds.toObject())if(!choice.isString()||choice.toString().size()>16)return false;
 return (check["enabled"].isUndefined()||check["enabled"].isBool())&&(check["categories"].isUndefined()||stringArray(check["categories"],7));
}
// #1893: capture style; the picture is a path, like the archive folders.
bool styleDraft(const QJsonValue& value){
 if(!fields(value,{"enabled","backdrop","padding","corners","shadow"}))return false;
 const auto style=value.toObject();const auto backdrop=style["backdrop"];
 if(!backdrop.isUndefined()&&!scalars(backdrop,{"kind","color","colorEnd","picture"}))return false;
 return scalars(QJsonObject{{"enabled",style["enabled"]},{"padding",style["padding"]},{"corners",style["corners"]},{"shadow",style["shadow"]}},{"enabled","padding","corners","shadow"});
}
bool preferencesDraft(const QJsonValue& value){
 auto object=value.toObject();
 if(!annotationDefaults::valid(object.take("annotationDefaults")))return false;
 const auto style=object.take("captureStyle");const auto sensitive=object.take("sensitiveTextCheck");const auto colors=object.take("editorRecentColors");const auto diagnostics=object.take("diagnostics");const auto appearance=object.take("appearance");const auto updates=object.take("updates");const auto languages=object.take("textRecognitionLanguages");const auto terms=object.take("quickRedactTerms");const auto patterns=object.take("quickRedactPatterns");
 return value.isObject()&&(languages.isUndefined()||stringArray(languages,3))&&(terms.isUndefined()||stringArray(terms,200))&&(patterns.isUndefined()||stringArray(patterns,50))&&scalars(object,{"historyPreviewQuality", "scrollCaptureMaxHeight","scrollCaptureFromTop","scrollCaptureAutoScroll","notifications","launchAtLogin","uploadClipboardBehavior","linkFormat","mainCaptureAction","regionSelectionMode","captureDelaySeconds","captureDelayShortcuts","recordingFrameRate","recordingMicrophone","recordingMicrophoneDevice","recordingClickHighlights","unlockCredentialsAtStartup","fileManagerFolders","fileManagerMenu","commandLineTools","unhingedMode","textRecognitionEngine"})&&(colors.isUndefined()||stringArray(colors,6))
  &&(diagnostics.isUndefined()||scalars(diagnostics,{"debugLogging","packageFolder"}))&&(appearance.isUndefined()||appearanceDraft(appearance))&&(updates.isUndefined()||scalars(updates,{"check","channel","versionCount"}))&&(sensitive.isUndefined()||sensitiveDraft(sensitive))&&(style.isUndefined()||styleDraft(style));
}
bool stringArray(const QJsonValue& value,int maximum){if(!value.isArray()||value.toArray().size()>maximum)return false;for(auto v:value.toArray())if(!v.isString())return false;return true;}
bool geometry(const QJsonValue& v){if(!v.isArray()||v.toArray().size()!=4)return false;for(auto n:v.toArray())if(!n.isDouble()||std::floor(n.toDouble())!=n.toDouble()||std::abs(n.toDouble())>2147483647)return false;return v.toArray()[2].toInt()>0&&v.toArray()[3].toInt()>0;}
// Raw JSON is deliberately classified independently of syntactic validity. Only
// a flat object whose named fields are known nonsecret S3 settings can leave the
// helper. Incomplete values/trailing commas are drafts; unknown or incomplete
// field names and nested values cannot be classified and keep the window open.
bool rawS3(const QString& text){
 int i=0;auto space=[&]{while(i<text.size()&&text[i].isSpace())++i;};
 auto quoted=[&](QString& decoded){if(i>=text.size()||text[i]!='"')return false;const int start=i++;bool escaped=false;while(i<text.size()){const auto c=text[i++];if(!escaped&&c=='"'){auto array=QJsonDocument::fromJson(("["+text.mid(start,i-start)+"]").toUtf8());if(!array.isArray())return false;decoded=array.array().first().toString();return true;}if(!escaped&&c=='\\')escaped=true;else escaped=false;}return false;};
 space();if(i==text.size())return true;if(text[i++]!='{')return false;
 while(true){space();if(i==text.size())return true;if(text[i]=='}'){++i;space();return i==text.size();}QString key;if(!quoted(key)||!s3Keys().contains(key))return false;space();if(i==text.size())return true;if(text[i++]!=':')return false;space();if(i==text.size())return true;
  if(text[i]=='"'){QString ignored;if(!quoted(ignored))return true;}else{while(i<text.size()&&text[i]!=','&&text[i]!='}'){if(text[i]=='{'||text[i]=='['||text[i]==']'||text[i]=='"'||text[i]==':')return false;++i;}}
  space();if(i==text.size())return true;if(text[i]=='}'){++i;space();return i==text.size();}if(text[i++]!=',')return false;
 }
}
bool uploaderSettings(const QJsonValue& value){
 if(!value.isObject())return false;
 auto settings=value.toObject();
 const auto accepts=settings.take("accepts");
 if(!accepts.isUndefined()&&!stringArray(accepts,3))return false;
 for(const auto* list:{"headers","parameters","arguments"}){
  const auto rows=settings.take(list);
  if(rows.isUndefined())continue;
  if(!rows.isArray()||rows.toArray().size()>32)return false;
  for(const auto& entry:rows.toArray()){
   const auto row=entry.toObject();
   if(!entry.isObject()||!row["name"].isString()||!row["secret"].isBool())return false;
   if(row["secret"].toBool()?row.size()!=2:(row.size()!=3||!row["value"].isString()))return false;
  }
 }
 // Other secret values: names only.
 if(const auto extra=settings.take("secrets");!extra.isUndefined()){
  if(!extra.isArray()||extra.toArray().size()>32)return false;
  for(const auto& entry:extra.toArray()){const auto row=entry.toObject();if(!entry.isObject()||row.size()!=2||!row["name"].isString()||row["secret"]!=true)return false;}
 }
 // A secret request body has no text in settings.
 if(settings["dataSecret"].toBool()&&!settings["data"].toString().isEmpty())return false;
 return scalars(settings,uploaderScalars());
}
bool providerSettings(const QString& provider,const QJsonValue& settings){return provider=="custom-http"?uploaderSettings(settings):scalars(settings,providerKeys(provider));}
// #2079: Encrypted links' choice, shaped as settings keep it: a mode and, for a passphrase, its credential reference.
bool encryptDraft(const QJsonValue& value){
 if(!fields(value,{"mode","passphraseCredentials"}))return false;
 const auto encrypt=value.toObject();
 return QStringList{"off","on","passphrase"}.contains(encrypt["mode"].toString())&&(!encrypt.contains("passphraseCredentials")||scalars(encrypt["passphraseCredentials"],{"mode","reference"}));
}
bool safeProfile(const QJsonValue& value){
 if(!fields(value,{"id","label","provider","settings","credentials","encrypt","otherUploads","shortener"}))return false;
 const auto profile=value.toObject();const auto provider=profile["provider"].toString();
 return profile["id"].isString()&&profile["label"].isString()&&QStringList{"s3","proton-drive","backblaze-b2","cloudflare-r2","custom-http","nextcloud","webdav","sftp","gcs","google-drive","dropbox","uguu","catbox","litterbox","imgur"}.contains(provider)
  &&(!profile.contains("shortener")||profile["shortener"].isString())&&providerSettings(provider,profile["settings"])&&scalars(profile["credentials"],{"mode","reference"})&&(!profile.contains("encrypt")||encryptDraft(profile["encrypt"]))&&(!profile.contains("otherUploads")||profile["otherUploads"].isString());
}
bool safeDocument(const QJsonValue& value){
 if(!fields(value,{"schemaVersion","actions","profiles","archive","naming","limits","retention","preferences","captureDefaults","shorteners","clipboardShortener"}))return false;
 const auto d=value.toObject();
 if(d.contains("clipboardShortener")&&!d["clipboardShortener"].isNull()&&!d["clipboardShortener"].isString())return false;
 if(d.contains("shorteners")){
  if(!d["shorteners"].isArray()||d["shorteners"].toArray().size()>32)return false;
  for(const auto& def:d["shorteners"].toArray())if(!shorteners::valid(def.toObject()))return false;
 }
 if(d.contains("captureDefaults")&&!scalars(d["captureDefaults"],{"destination","profileId","publicationMode"}))return false;
 if(d["schemaVersion"]!=1||!fields(d["actions"],{"region","window","desktop","clipboard","edit","scroll","record","monitor","repeat","text","copyimage","scrolledit","regionencrypted","uploadfiles","uploadencrypted","album","albumimages","shorten"}))return false;
 for(auto action:d["actions"].toObject())if(!scalars(action,{"destination","profileId","shortcut","publicationMode"}))return false;
 if(!d["profiles"].isArray()||d["profiles"].toArray().size()>32)return false;
 for(auto v:d["profiles"].toArray())if(!safeProfile(v))return false;
 if(!fields(d["archive"],{"root","keepUploads","folders"}))return false;
 const auto archive=d["archive"].toObject();if(!archive["root"].isString()||!archive["keepUploads"].isBool()||!scalars(archive["folders"],{"images","videos","text","other"}))return false;
 return scalars(d["naming"],{"mode","collisionPolicy","fileTemplate","captureTemplate","imageTemplate","textTemplate","recordingTemplate","randomStyle","randomLength","randomUppercase","randomDigits"})&&scalars(d["limits"],limitKeys())&&scalars(d["retention"],retentionKeys())&&preferencesDraft(d["preferences"]);
}
bool protonEditor(const QJsonValue& value){
 if(!fields(value,{"accountRootUid","accountEmail","folders","folderIndex","share","expiration","timeout"}))return false;
 const auto editor=value.toObject();const auto folders=editor["folders"];
 if(!editor["accountRootUid"].isString()||!editor["share"].isBool()||!editor["expiration"].isString()||!editor["timeout"].isString()||!folders.isArray()||folders.toArray().size()>10003)return false;
 if(editor.contains("accountEmail")&&(!editor["accountEmail"].isString()||editor["accountEmail"].toString().size()>320||editor["accountEmail"].toString().contains('\n')||editor["accountEmail"].toString().contains('\r')||editor["accountEmail"].toString().contains(QChar(0))))return false;
 const auto index=editor["folderIndex"].toDouble(-2);
 if(index!=std::floor(index)||index<-1||index>=folders.toArray().size())return false;
 for(const auto& folder:folders.toArray())if(!scalars(folder,{"uid","name","label"},true))return false;
 return true;
}
bool profileEditor(const QJsonValue& value,bool includeProviders=true){
 if(value.isNull())return true;
 auto allowed=QStringList{"id","label","credentialMode","reference","acl","addressing","s3","providerJson","proton","r2"};if(includeProviders)allowed.append("providers");
 if(!fields(value,allowed))return false;
 const auto editor=value.toObject();
 for(const auto& key:QStringList{"id","label","credentialMode","reference","acl","addressing","providerJson"})if(!editor[key].isString())return false;
 if(!scalars(editor["s3"],s3Keys(),true)||!rawS3(editor["providerJson"].toString()))return false;
 if(editor.contains("proton")&&!protonEditor(editor["proton"]))return false;
 if(editor.contains("r2")&&!scalars(editor["r2"],{"accountId","jurisdiction"},true))return false;
 if(!editor.contains("providers"))return true;
 if(!fields(editor["providers"],{"s3","proton-drive","backblaze-b2","cloudflare-r2","custom-http","nextcloud","webdav","sftp","gcs","google-drive","dropbox","uguu","catbox","litterbox","imgur"}))return false;
 const auto providers=editor["providers"].toObject();
 for(auto it=providers.begin();it!=providers.end();++it){
  if(!fields(it.value(),{"settings","credentials","editor"}))return false;
  const auto retained=it.value().toObject();
  if(!providerSettings(it.key(),retained["settings"])||!scalars(retained["credentials"],{"mode","reference"})
     ||!retained["editor"].isObject()||!profileEditor(retained["editor"],false))return false;
 }
 return true;
}

// Derived, read-only presentation of Settings → Save & share → Capture output for CLI/MCP readers;
// restoring a view recomputes it from the draft.
bool captureRouting(const QJsonValue& value){
 if(!fields(value,{"default","region","window","desktop","clipboard","edit","scroll","record","monitor"})||!value.toObject().contains("default"))return false;
 const auto routes=value.toObject();
 for(auto it=routes.begin();it!=routes.end();++it){
  const bool action=it.key()!="default";const QStringList text{"profileId","destination","publicationMode","sharing","effectivePublicationMode","status"};QStringList flags{"destinationEnabled","sharingEnabled"};if(action)flags.append("inherited");
  if(!fields(it.value(),text+flags))return false;
  const auto route=it.value().toObject();
  for(const auto& key:text)if(!route[key].isString())return false;
  for(const auto& key:std::as_const(flags))if(!route[key].isBool())return false;
  if(!QStringList{"default","share","private"}.contains(route["publicationMode"].toString())||!QStringList{"","share","private"}.contains(route["effectivePublicationMode"].toString()))return false;
 }
 return true;
}
bool settingsState(const QJsonObject& s){
 if(s.contains("autosaveBlocked")&&!s["autosaveBlocked"].isBool())return false;
 if(!fields(s,{"autosaveBlocked","draft","baseDocument","numbers","profileEditors","baseRevision","observedRevision","dirty","conflict","initialProfile","profileIndex","section","advanced","resourceLimits","desktopSupportDetails","geometry","setupJobs","provisionalProfile","captureRouting"}))return false;
 if(s.contains("resourceLimits")&&!s["resourceLimits"].isBool())return false;
 if(s.contains("desktopSupportDetails")&&!s["desktopSupportDetails"].isBool())return false;
 if(s.contains("captureRouting")&&!captureRouting(s["captureRouting"]))return false;
 // #1704: the configuration the draft was based on, so a restored draft replays only its own edits.
 if(s.contains("baseDocument")&&!safeDocument(s["baseDocument"]))return false;
 if(!safeDocument(s["draft"])||!scalars(s["numbers"],limitKeys()+retentionKeys(),true)||!geometry(s["geometry"]))return false;
 for(const auto& key:QStringList{"dirty","conflict","initialProfile","advanced"})if(!s[key].isBool())return false;
 for(const auto& key:QStringList{"baseRevision","observedRevision"})if(!s[key].isString())return false;
 // #2151: section is the page's key; a view saved before the split has its old index.
 const bool section=s["section"].isDouble()||QStringList{"General","Capture","Output","Shorteners","Text","Shortcuts","Advanced","Errors"}.contains(s["section"].toString());
 if(!s["profileIndex"].isDouble()||!section||!s["profileEditors"].isArray()||s["profileEditors"].toArray().size()>32)return false;
 for(auto v:s["profileEditors"].toArray())if(!profileEditor(v))return false;
 if(s.contains("provisionalProfile")){
  const auto provisional=s["provisionalProfile"];
  if(!fields(provisional,{"profile","editor"}))return false;
  if(!provisional.toObject().isEmpty()&&(!safeProfile(provisional.toObject()["profile"])||!profileEditor(provisional.toObject()["editor"])))return false;
 }
 if(!s["setupJobs"].isArray())return false;
 for(auto v:s["setupJobs"].toArray()){if(!scalars(v,{"setupId","kind","profileId","revision","fingerprint","sftpClear","sftpInspect"},true))return false;auto job=v.toObject();
  // The connection a Test started with (#1692): a SHA-256 in lowercase hex, never settings.
  if(job.contains("fingerprint")&&!QRegularExpression(QRegularExpression::anchoredPattern("[0-9a-f]{64}")).match(job["fingerprint"].toString()).hasMatch())return false;if(job["setupId"].toString().isEmpty()||!QStringList{"storeCredentials","unlockCredentials","testDestination","connectAccount","inspectAccount","createFolder","storeSharePassword","signOut","trustHostKey","storeEncryptPassphrase","unlockEncryptPassphrase"}.contains(job["kind"].toString()))return false;}
 return true;
}
bool historyState(const QJsonObject& s){if(s.contains("savedPath")&&(!s["savedPath"].isString()||s["savedPath"].toString().contains(QChar(0))||(!s["savedPath"].toString().isEmpty()&&!QDir::isAbsolutePath(s["savedPath"].toString()))))return false;for(const auto& key:QStringList{"gridMode","filmstrip","showCancelled","detailsOpen","detailsFromGallery","detailsWanted"})if(s.contains(key)&&!s[key].isBool())return false;if(s.contains("selectedItemId")&&!s["selectedItemId"].isString())return false;if(!fields(s,{"query","filters","selectedIds","deletionId","sharingId","filtersExpanded","managementExpanded","receiptExpanded","geometry","gridMode","filmstrip","showCancelled","selectedItemId","detailsOpen","detailsFromGallery","detailsWanted","galleryScroll","listScroll","savedPath"})||!fields(s["query"],filterKeys()+QStringList{"limit","offset"})||!scalars(s["filters"],filterKeys(),true)||!stringArray(s["selectedIds"])||!s["deletionId"].isString()||(s.contains("sharingId")&&!s["sharingId"].isString())||!geometry(s["geometry"]))return false;auto q=s["query"].toObject();for(auto it=q.begin();it!=q.end();++it)if(it.key()=="limit"||it.key()=="offset"){if(!it.value().isDouble()||std::floor(it.value().toDouble())!=it.value().toDouble()||it.value().toDouble()<0||it.value().toDouble()>2147483647)return false;}else if(!it.value().isString())return false;for(const auto& key:QStringList{"filtersExpanded","managementExpanded","receiptExpanded"})if(!s[key].isBool())return false;for(const auto& key:QStringList{"galleryScroll","listScroll"})if(s.contains(key)&&(!s[key].isDouble()||s[key].toDouble()<0||s[key].toDouble()>2147483647||std::floor(s[key].toDouble())!=s[key].toDouble()))return false;return true;}
}
// The resolved appearance (#60), reported read-only for CLI/MCP readers.
bool appearanceState(const QJsonValue& value){
 if(!fields(value,{"theme","desktop","desktopSource","scheme","tokens"}))return false;
 const auto a=value.toObject();
 if(!QStringList{"system","dark","light"}.contains(a["theme"].toString())||!QStringList{"dark","light"}.contains(a["scheme"].toString()))return false;
 if(!(a["desktop"].isNull()||QStringList{"dark","light"}.contains(a["desktop"].toString()))||!a["desktopSource"].isString()||!a["tokens"].isObject()||a["tokens"].toObject().size()>64)return false;
 for(const auto& token:a["tokens"].toObject())if(!token.isString()||token.toString().size()!=7||!token.toString().startsWith('#'))return false;
 return true;
}
Error validateUiState(const QJsonObject& state){
 if(QJsonDocument(state).toJson(QJsonDocument::Compact).size()>maximumUiStateBytes)return {"ui_state_too_large",putgd::strings::ui::view_state::window_state_is_over_the(),{}};
 for(const auto& key:QStringList{"settings","history","activity"})if(state[key].isObject()&&state[key].toObject().contains("stateError")){
  const auto reason=state[key].toObject()["stateError"].toString();
  if(reason=="ui_state_too_large")return {"ui_state_too_large",putgd::strings::ui::view_state::window_state_is_over_the(),{}};
  if(reason=="request_awaiting_acceptance")return {"ui_request_pending",putgd::strings::ui::view_state::a_request_is_still_being(),{}};
  return {"ui_state_unclassified",putgd::strings::ui::view_state::your_draft_contains_unsupported_destination(),{}};
 }
 bool valid=fields(state,{"schemaVersion","settings","history","activity","main","appearance"})&&state["schemaVersion"]==1&&(!state.contains("appearance")||appearanceState(state["appearance"]));
 if(state.contains("main")){const auto main=state["main"].toObject();valid=valid&&fields(state["main"],{"page","geometry"})&&geometry(main["geometry"])&&main["page"].isDouble()&&main["page"].toDouble()==main["page"].toInt()&&main["page"].toInt()>=0&&main["page"].toInt()<=2;}
 if(state.contains("settings"))valid=valid&&state["settings"].isObject()&&settingsState(state["settings"].toObject());
 if(state.contains("history"))valid=valid&&state["history"].isObject()&&historyState(state["history"].toObject());
 if(state.contains("activity")){const auto s=state["activity"].toObject();valid=valid&&fields(state["activity"],{"selectedId","selectedItemId","collapsedIds","geometry"})&&s["selectedId"].isString()&&s["selectedItemId"].isString()&&stringArray(s["collapsedIds"],10000)&&geometry(s["geometry"]);}
 return valid?Error{}:Error{"ui_state_invalid",putgd::strings::ui::view_state::window_has_unsupported_settings_unsaved(),{}};
}
}
