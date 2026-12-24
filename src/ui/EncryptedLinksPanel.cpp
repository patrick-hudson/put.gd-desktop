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
#include "putgd/strings/settings.h"
namespace putgd {
namespace {
// What the destination's type and settings say before any check: its provider's own
// encryptUnavailable, from the capabilities the resident reports for each destination type. Only
// SFTP depends on its settings (a Link address), which a per-type answer can't know. Without that
// report (a session that hasn't answered yet) the types known not to encrypt are named here.
QString typeReason(const QJsonObject& profile,const QJsonObject& providers) {
 const auto provider=profile.value("provider").toString();
 if(provider=="sftp")return profile.value("settings").toObject().value("publicUrlBase").isString()?QString():putgd::strings::settings::encrypted_links_panel::encrypted_links_need_a_link();
 // A custom uploader set to take Images only is an image host (HttpProvider::capabilities): its settings decide.
 if(provider=="custom-http"){const auto accepts=profile.value("settings").toObject().value("accepts").toArray();if(accepts.size()==1&&accepts.first().toString()=="image")return putgd::strings::settings::encrypted_links_panel::uploader_takes_only_images_so();}
 const auto caps=providers.value(provider).toObject();
 if(caps.contains("encryptedLinks"))return caps.value("encryptedLinks").toBool()?QString():caps.value("encryptUnavailable").toString(putgd::strings::settings::encrypted_links_panel::destination_type_doesnt_support_encrypted());
 if(provider=="proton-drive")return putgd::strings::settings::encrypted_links_panel::proton_drive_already_encrypts_files();
 if(provider=="nextcloud")return putgd::strings::settings::encrypted_links_panel::nextcloud_share_links_download_html();
 if(provider=="google-drive")return putgd::strings::settings::encrypted_links_panel::google_drive_share_links_open();
 if(provider=="dropbox")return putgd::strings::settings::encrypted_links_panel::dropbox_share_links_open_a();
 if(provider=="uguu")return putgd::strings::settings::encrypted_links_panel::uguu_servers_refuse_html_files();
 if(provider=="catbox")return putgd::strings::settings::encrypted_links_panel::catbox_serves_html_files_as();
 if(provider=="imgur")return putgd::strings::settings::encrypted_links_panel::imgur_only_hosts_images_so();
 if(provider=="litterbox")return putgd::strings::settings::encrypted_links_panel::litterbox_serves_html_files_as();
 if(provider=="sftp"&&!profile.value("settings").toObject().value("publicUrlBase").isString())return putgd::strings::settings::encrypted_links_panel::encrypted_links_need_a_link();
 return {};
}
}
QString EncryptedLinksPanel::typeUnavailable(const QJsonObject& profile,const QJsonObject& providers){return typeReason(profile,providers);}
EncryptedLinksPanel::EncryptedLinksPanel(QWidget* parent):QObject(parent) {}
void EncryptedLinksPanel::build(QFormLayout* form,const Setting& setting) {
 form_=form;auto* parent=qobject_cast<QWidget*>(this->parent());
 mode_=Ui::choiceBox(parent);mode_->setObjectName("encryptedLinksMode");
 mode_->addItem(putgd::strings::settings::encrypted_links_panel::off(),"off");mode_->addItem(putgd::strings::settings::encrypted_links_panel::on(),"on");mode_->addItem(putgd::strings::settings::encrypted_links_panel::on_with_a_passphrase(),"passphrase");
 const auto hint=putgd::strings::settings::encrypted_links_panel::uploads_here_become_encrypted_pages();
 mode_->setToolTip(hint);mode_->setAccessibleDescription(hint);mode_->setProperty("settingDescription",hint);
 auto* row=setting(form,putgd::strings::settings::encrypted_links_panel::encrypted_links(),mode_,hint);
 state_=new QLabel(parent);state_->setObjectName("encryptedLinksState");state_->setWordWrap(true);state_->setTextFormat(Qt::PlainText);Ui::role(state_,"muted");row->layout()->addWidget(state_);
 // #2118: the one test On needs, right where it is missing; the header's Test upload and link does the same.
 test_=new QPushButton(putgd::strings::settings::encrypted_links_panel::test_upload_link(),parent);test_->setObjectName("encryptedLinksTest");test_->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);
 test_->setToolTip(putgd::strings::settings::encrypted_links_panel::test_destination_including_encrypted_pages());
 // Left-aligned under the words that ask for it, as wide as its label: Settings' row layout drops
 // stretches from a choice row's lines, so the alignment is the button's own.
 {auto* holder=new QWidget(parent);holder->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);auto* line=new QHBoxLayout(holder);line->setContentsMargins(0,0,0,0);line->addWidget(test_,0,Qt::AlignLeft|Qt::AlignVCenter);row->layout()->addWidget(holder);}
 passphrase_=new QLineEdit(parent);passphrase_->setObjectName("encryptedLinksPassphrase");passphrase_->setEchoMode(QLineEdit::Password);passphrase_->setPlaceholderText(putgd::strings::settings::encrypted_links_panel::type_a_passphrase());
 const auto passHint=putgd::strings::settings::encrypted_links_panel::needed_beside_the_link_to();
 passphrase_->setToolTip(passHint);passphrase_->setAccessibleDescription(passHint);
 auto* holder=new QWidget(parent);auto* line=new QHBoxLayout(holder);line->setContentsMargins(0,0,0,0);line->setSpacing(Ui::scaled(8));
 store_=new QPushButton(putgd::strings::settings::encrypted_links_panel::save_passphrase(),holder);store_->setObjectName("encryptedLinksStorePassphrase");
 unlock_=new QPushButton(putgd::strings::settings::encrypted_links_panel::unlock_passphrase(),holder);unlock_->setObjectName("encryptedLinksUnlockPassphrase");
 line->addWidget(passphrase_,1);line->addWidget(store_);line->addWidget(unlock_);
 passphraseRow_=setting(form,putgd::strings::settings::encrypted_links_panel::passphrase_label(),holder,passHint);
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
bool EncryptedLinksPanel::hasTypedPassphrase() const {return passphrase_&&!passphrase_->text().isEmpty();}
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
 if(!reason.isEmpty()){text=reason;if(mode()!="off")text=strings::settings::notice::followed_by(text,putgd::strings::settings::encrypted_links_panel::fails_until_then());}
 else if(passed)text=putgd::strings::settings::encrypted_links_panel::test_upload_link_showed_destination();
 else if(testing_)text=putgd::strings::settings::encrypted_links_panel::testing_upload_link_how_put();
 else {
  if(checkState_=="failed"||checkState_=="unsupported")text=strings::settings::notice::followed_by(checkReason_.isEmpty()?putgd::strings::settings::encrypted_links_panel::destination_didnt_pass_the_check():checkReason_,strings::settings::encrypted_links_panel::fix_then_test());
  else if(checkState_=="changed")text=putgd::strings::settings::encrypted_links_panel::needs_test_upload_link_again();
  else if(connectionPassed_)text=putgd::strings::settings::encrypted_links_panel::needs_one_more_test_upload();
  else text=putgd::strings::settings::encrypted_links_panel::needs_one_passed_test_upload();
  if(mode()!="off")text=strings::settings::notice::followed_by(text,putgd::strings::settings::encrypted_links_panel::fails_until_passes());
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
 stored_->setText(loaded_?putgd::strings::settings::encrypted_links_panel::passphrase_loaded():credentialMode_=="session"?putgd::strings::settings::encrypted_links_panel::no_passphrase_session_yet():putgd::strings::settings::encrypted_links_panel::passphrase_not_loaded());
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
  if(index<0){*refusal=putgd::strings::settings::encrypted_links_panel::mode_is_off_on_passphrase();return false;}
  if(index>0&&!available()&&mode_->currentIndex()!=index){*refusal=state_->text();return false;}
  mode_->setCurrentIndex(index);refresh();emit edited();return true;
 }
 if(action=="unlock"){
  if(mode()!="passphrase"){*refusal=putgd::strings::settings::encrypted_links_panel::choose_on_with_a_passphrase();return false;}
  // As the card offers Unlock: only for a passphrase saved to the keychain that isn't loaded (#2199).
  if(loaded_){*refusal=putgd::strings::settings::encrypted_links_panel::the_passphrase_is_already_loaded();return false;}
  if(credentialMode_!="keychain"){*refusal=putgd::strings::settings::encrypted_links_panel::unlock_reads_a_passphrase_saved();return false;}
  emit unlockPassphrase();return true;
 }
 // #2118: the card's Test upload and link, as a click on it.
 if(action=="test"){
  if(!testOffered()){*refusal=available()?putgd::strings::settings::encrypted_links_panel::test_upload_link_already_passed():state_->text();return false;}
  if(testing_){*refusal=putgd::strings::settings::encrypted_links_panel::test_upload_link_is_already();return false;}
  if(!testStartable_){*refusal=putgd::strings::settings::destination::setup_pending();return false;}
  test_->click();return true;
 }
 *refusal=putgd::strings::settings::encrypted_links_panel::action_is_inspect_mode_unlock();return false;
}
}
