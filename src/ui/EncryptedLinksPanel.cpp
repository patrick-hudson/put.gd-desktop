#include "EncryptedLinksPanel.h"
#include "PreferenceRows.h"
#include "Ui.h"
#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QJsonArray>
#include <QStandardItemModel>
namespace putgd {
namespace {
// What the destination's type and settings say before any check: its provider's own
// encryptUnavailable, from the capabilities the resident reports for each destination type. Only
// SFTP depends on its settings (a Link address), which a per-type answer can't know. Without that
// report (a session that hasn't answered yet) the types known not to encrypt are named here.
QString typeReason(const QJsonObject& profile,const QJsonObject& providers) {
 const auto provider=profile.value("provider").toString();
 if(provider=="sftp")return profile.value("settings").toObject().value("publicUrlBase").isString()?QString():QStringLiteral("Encrypted links need a Link address for this destination.");
 // A custom uploader set to take Images only is an image host (HttpProvider::capabilities): its settings decide.
 if(provider=="custom-http"){const auto accepts=profile.value("settings").toObject().value("accepts").toArray();if(accepts.size()==1&&accepts.first().toString()=="image")return QStringLiteral("This uploader takes only images, so it can't serve encrypted links.");}
 const auto caps=providers.value(provider).toObject();
 if(caps.contains("encryptedLinks"))return caps.value("encryptedLinks").toBool()?QString():caps.value("encryptUnavailable").toString(QStringLiteral("This destination type doesn't support encrypted links."));
 if(provider=="proton-drive")return QStringLiteral("Proton Drive already encrypts files end to end.");
 if(provider=="nextcloud")return QStringLiteral("Nextcloud share links download HTML files instead of opening them, so an encrypted page can't open there.");
 if(provider=="google-drive")return QStringLiteral("Google Drive share links open a viewer page instead of serving HTML files directly, so an encrypted page can't open there.");
 if(provider=="dropbox")return QStringLiteral("Dropbox share links open a preview page instead of serving HTML files directly, so an encrypted page can't open there.");
 if(provider=="uguu")return QStringLiteral("Uguu servers refuse .html files by default and can't replace or delete a file, so an encrypted page can't be published there.");
 if(provider=="catbox")return QStringLiteral("Catbox serves HTML files as plain text, so an encrypted page can't open there.");
 if(provider=="imgur")return QStringLiteral("Imgur only hosts images, so it can't serve encrypted links.");
 if(provider=="litterbox")return QStringLiteral("Litterbox serves HTML files as plain text, so an encrypted page can't open there.");
 if(provider=="sftp"&&!profile.value("settings").toObject().value("publicUrlBase").isString())return QStringLiteral("Encrypted links need a Link address for this destination.");
 return {};
}
}
QString EncryptedLinksPanel::typeUnavailable(const QJsonObject& profile,const QJsonObject& providers){return typeReason(profile,providers);}
EncryptedLinksPanel::EncryptedLinksPanel(QWidget* parent):QObject(parent) {}
void EncryptedLinksPanel::build(QFormLayout* form,const Setting& setting) {
 form_=form;auto* parent=qobject_cast<QWidget*>(this->parent());
 mode_=Ui::choiceBox(parent);mode_->setObjectName("encryptedLinksMode");
 mode_->addItem("Off","off");mode_->addItem("On","on");mode_->addItem("On with a passphrase","passphrase");
 const auto hint=QStringLiteral("New uploads here become encrypted pages whose link carries the key after # (default: off). Encrypted links show no preview in chat apps.");
 mode_->setToolTip(hint);mode_->setAccessibleDescription(hint);mode_->setProperty("settingDescription",hint);
 auto* row=setting(form,"Encrypted links",mode_,hint);
 state_=new QLabel(parent);state_->setObjectName("encryptedLinksState");state_->setWordWrap(true);state_->setTextFormat(Qt::PlainText);Ui::role(state_,"muted");row->layout()->addWidget(state_);
 // #2118: the one test On needs, right where it is missing; the header's Test upload and link does the same.
 test_=new QPushButton("Test upload and link",parent);test_->setObjectName("encryptedLinksTest");test_->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);
 test_->setToolTip(QStringLiteral("Test this destination, including encrypted pages"));
 // Left-aligned under the words that ask for it, as wide as its label: Settings' row layout drops
 // stretches from a choice row's lines, so the alignment is the button's own.
 {auto* holder=new QWidget(parent);holder->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);auto* line=new QHBoxLayout(holder);line->setContentsMargins(0,0,0,0);line->addWidget(test_,0,Qt::AlignLeft|Qt::AlignVCenter);row->layout()->addWidget(holder);}
 passphrase_=new QLineEdit(parent);passphrase_->setObjectName("encryptedLinksPassphrase");passphrase_->setEchoMode(QLineEdit::Password);passphrase_->setPlaceholderText("Type a new passphrase");
 const auto passHint=QStringLiteral("Needed beside the link to open it. Send it to recipients separately. Kept in the keychain like the destination's keys.");
 passphrase_->setToolTip(passHint);passphrase_->setAccessibleDescription(passHint);
 auto* holder=new QWidget(parent);auto* line=new QHBoxLayout(holder);line->setContentsMargins(0,0,0,0);line->setSpacing(Ui::scaled(8));
 store_=new QPushButton("Save passphrase",holder);store_->setObjectName("encryptedLinksStorePassphrase");
 unlock_=new QPushButton("Unlock passphrase",holder);unlock_->setObjectName("encryptedLinksUnlockPassphrase");
 line->addWidget(passphrase_,1);line->addWidget(store_);line->addWidget(unlock_);
 passphraseRow_=setting(form,"Passphrase",holder,passHint);
 stored_=new QLabel(parent);stored_->setObjectName("encryptedLinksPassphraseState");Ui::role(stored_,"muted");passphraseRow_->layout()->addWidget(stored_);
 connect(mode_,&QComboBox::activated,this,[this]{refresh();emit edited();});
 connect(store_,&QPushButton::clicked,this,[this]{const auto text=passphrase_->text();if(text.isEmpty())return;emit storePassphrase(text);});
 connect(passphrase_,&QLineEdit::returnPressed,store_,&QPushButton::click);
 connect(passphrase_,&QLineEdit::textChanged,this,[this]{refresh();});
 connect(unlock_,&QPushButton::clicked,this,[this]{emit unlockPassphrase();});
 connect(test_,&QPushButton::clicked,this,[this]{if(testOffered()&&!testing_&&testStartable_)emit testRequested();});
 refresh();
}
void EncryptedLinksPanel::load(const QJsonObject& profile,const QJsonObject& status,bool passphraseLoaded,bool edited) {
 typeReason_=typeReason(profile,providers_);keepsMode_=profile.value("encrypt").toObject().value("mode").toString("off")!="off";if(profileId_!=profile.value("id").toString())hintFor_.clear();profileId_=profile.value("id").toString();
 // Where the passphrase itself is kept: its own reference when saved, else the destination's kind of storage.
 const auto passReference=profile.value("encrypt").toObject().value("passphraseCredentials").toObject();
 credentialMode_=(passReference.isEmpty()?profile.value("credentials").toObject():passReference).value("mode").toString("keychain");
 const auto check=status.value("encrypt").toObject();checkState_=check.value("state").toString("untested");checkReason_=check.value("reason").toString();
 // #2118: a destination whose uploads already work but whose check never ran, such as one set up
 // before Encrypted links existed, is told it needs one more test rather than a first one.
 connectionPassed_=status.value("state").toString()=="passed";
 // A status refresh (edited) keeps what the credential hint said; a newly shown destination waits for it.
 const auto id=profile.value("id").toString();if(!edited||id!=hintFor_){loaded_=passphraseLoaded;}
 if(!edited){const auto mode=profile.value("encrypt").toObject().value("mode").toString("off");mode_->setCurrentIndex(qMax(0,mode_->findData(mode)));passphrase_->clear();}
 refresh();
}
void EncryptedLinksPanel::setProviderCapabilities(const QJsonObject& providers) {providers_=providers;}
void EncryptedLinksPanel::clearPassphrase() {if(passphrase_)passphrase_->clear();}
void EncryptedLinksPanel::setPassphraseLoaded(bool loaded) {loaded_=loaded;hintFor_=profileId_;refresh();}
void EncryptedLinksPanel::setTesting(bool running,bool startable) {if(testing_==running&&testStartable_==startable)return;testing_=running;testStartable_=startable;refresh();}
bool EncryptedLinksPanel::available() const {return typeReason_.isEmpty()&&checkState_=="passed";}
bool EncryptedLinksPanel::testOffered() const {return typeReason_.isEmpty()&&checkState_!="passed";}
// A mode still on where encrypting can't work (an SFTP destination whose Link address was cleared)
// keeps the card, so Off stays one choice away.
bool EncryptedLinksPanel::shown() const {return typeReason_.isEmpty()||keepsMode_;}
QWidget* EncryptedLinksPanel::control() const {return mode_;}
QString EncryptedLinksPanel::mode() const {return mode_?mode_->currentData().toString():QStringLiteral("off");}
QJsonObject EncryptedLinksPanel::apply(QJsonObject profile) const {
 const auto chosen=mode();
 // The mode as saved is left exactly as saved, fields and all: no edit, no change.
 if(chosen==profile.value("encrypt").toObject().value("mode").toString(QStringLiteral("off")))return profile;
 if(chosen=="off"){if(profile.contains("encrypt"))profile["encrypt"]=QJsonObject{{"mode","off"}};return profile;}
 QJsonObject encrypt{{"mode",chosen}};
 if(chosen=="passphrase") {
  // A saved reference stays as it is; a new one is its own entry, beside the destination's keys,
  // in the same kind of storage.
  const auto saved=profile.value("encrypt").toObject().value("passphraseCredentials").toObject();
  const bool session=profile.value("credentials").toObject().value("mode")=="session";
  encrypt["passphraseCredentials"]=!saved.isEmpty()?saved:QJsonObject{{"mode",session?"session":"keychain"},{"reference",session?QJsonValue(QJsonValue::Null):QJsonValue("putgd/encrypt/"+profile.value("id").toString())}};
 }
 profile["encrypt"]=encrypt;return profile;
}
void EncryptedLinksPanel::refresh() {
 if(!mode_)return;
 const auto& reason=typeReason_;
 const bool passed=available();
 // #2118: what On needs and why, beside the choice, in plain words; the button below does it.
 // #2179: the check proves put.gd's viewer pages, plain or encrypted, which encrypted links and albums both open in,
 // so the lines speak of both (council 2026-12-02).
 QString text;
 if(!reason.isEmpty()){text=reason;if(mode()!="off")text+=QStringLiteral(" Until then, encrypted uploads here fail. Choose Off to upload without encryption.");}
 else if(passed)text=QStringLiteral("Test upload and link showed this destination opens put.gd's encrypted links and albums in a browser over https (or over http on this computer).");
 else if(testing_)text=QStringLiteral("Testing upload, link and how put.gd's links open…");
 else {
  if(checkState_=="failed"||checkState_=="unsupported")text=(checkReason_.isEmpty()?QStringLiteral("This destination didn't pass the check for encrypted links and albums."):checkReason_)+QStringLiteral(" Fix that, then select Test upload and link again.");
  else if(checkState_=="changed")text=QStringLiteral("Needs Test upload and link again. The destination changed after its last check for encrypted links and albums.");
  else if(connectionPassed_)text=QStringLiteral("Needs one more Test upload and link. Uploads work here, but the test hasn't checked that put.gd's encrypted links and albums open in a browser over https (or over http on this computer).");
  else text=QStringLiteral("Needs one passed Test upload and link first. The test checks that this destination opens put.gd's encrypted links and albums in a browser over https (or over http on this computer).");
  if(mode()!="off")text+=QStringLiteral(" Encrypted uploads here fail until it passes.");
 }
 state_->setText(text);
 test_->setVisible(testOffered());test_->setEnabled(!testing_&&testStartable_);
 test_->setAccessibleDescription(text);
 // On stays offered only after a passed check; Off is always there.
 for(int i=1;i<mode_->count();++i)if(auto* model=qobject_cast<QStandardItemModel*>(mode_->model()))if(auto* item=model->item(i))item->setEnabled(passed||mode_->currentIndex()==i);
 mode_->setEnabled(passed||mode()!="off");
 const bool pass=mode()=="passphrase";
 if(form_&&passphraseRow_)form_->setRowVisible(passphraseRow_,pass);
 store_->setEnabled(!passphrase_->text().isEmpty());
 unlock_->setVisible(pass&&!loaded_&&credentialMode_=="keychain");
 stored_->setText(loaded_?QStringLiteral("Passphrase loaded"):credentialMode_=="session"?QStringLiteral("No passphrase for this session yet"):QStringLiteral("Passphrase not loaded"));
}
QJsonObject EncryptedLinksPanel::viewState() const {
 // available: whether encrypting can be turned on here; modeEnabled: whether the choice can change (Off always can).
 // #2145: shown: whether Settings shows the card at all; false where the destination's type or
 // settings can never encrypt, with reason saying why.
 // #2118: testOffered: the card shows its Test upload and link; testing: one runs; testEnabled: it can start now.
 return {{"mode",mode()},{"check",checkState_},{"reason",state_?state_->text():QString()},{"available",available()},{"shown",shown()},{"modeEnabled",mode_&&mode_->isEnabled()},
  {"passphraseLoaded",loaded_},{"passphraseTyped",passphrase_&&!passphrase_->text().isEmpty()},{"unlockOffered",unlock_&&unlock_->isVisibleTo(unlock_->parentWidget())},
  {"testOffered",test_&&testOffered()},{"testing",testing_},{"testEnabled",test_&&testOffered()&&!testing_&&testStartable_}};
}
bool EncryptedLinksPanel::drive(const QJsonObject& command,QString* refusal) {
 const auto action=command.value("action").toString();
 if(action=="mode") {
  const int index=mode_->findData(command.value("mode").toString());
  if(index<0){*refusal=QStringLiteral("mode is off, on or passphrase");return false;}
  if(index>0&&!available()&&mode_->currentIndex()!=index){*refusal=state_->text();return false;}
  mode_->setCurrentIndex(index);refresh();emit edited();return true;
 }
 if(action=="unlock"){
  if(mode()!="passphrase"){*refusal=QStringLiteral("Choose On with a passphrase first");return false;}
  // As the card offers Unlock: only for a passphrase saved to the keychain that isn't loaded (#2199).
  if(loaded_){*refusal=QStringLiteral("The passphrase is already loaded");return false;}
  if(credentialMode_!="keychain"){*refusal=QStringLiteral("Unlock reads a passphrase saved to the keychain; this one is kept for this session only");return false;}
  emit unlockPassphrase();return true;
 }
 // #2118: the card's Test upload and link, as a click on it.
 if(action=="test"){
  if(!testOffered()){*refusal=available()?QStringLiteral("Test upload and link already passed the check for encrypted links and albums here."):state_->text();return false;}
  if(testing_){*refusal=QStringLiteral("Test upload and link is already running.");return false;}
  if(!testStartable_){*refusal=QStringLiteral("Wait for destination setup to finish.");return false;}
  test_->click();return true;
 }
 *refusal=QStringLiteral("action is inspect, mode, unlock or test");return false;
}
}
