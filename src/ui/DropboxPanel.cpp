#include "DropboxPanel.h"
#include "PreferenceRows.h"
#include "Ui.h"
#include "storage/dropbox/DropboxCommon.h"
#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include "putgd/strings/settings.h"

namespace putgd {
namespace {
constexpr int dropboxFolderNameRole = Qt::UserRole + 1;
}

using Ui::Space;
using Ui::space;

QString DropboxPanel::provider() { return dropbox::providerId; }
QJsonObject DropboxPanel::defaultSettings() { return dropbox::defaults(); }

DropboxPanel::DropboxPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("dropboxDestinationEditor"));
    hide();
}

DropboxPanel::~DropboxPanel() = default;

void DropboxPanel::build(const RowBuilder& row, const RowBuilder& credentialRow) {
    if (built_) return;
    built_ = true;

    auto* page = new QVBoxLayout(this);
    page->setContentsMargins(0, 0, 0, 0);
    page->setSpacing(space(Space::xxl));

    // Account card: Dropbox OAuth2 PKCE browser sign-in (App folder, no app secret).
    accountForm_ = PreferenceRows::card(
        page, putgd::strings::settings::dropbox_panel::account(),
        putgd::strings::settings::dropbox_panel::sign_in_with_dropbox_to());
    accountForm_->parentWidget()->setObjectName(QStringLiteral("dropboxAccountSection"));

    auto* accountBox = new QWidget(this);
    accountBox->setObjectName(QStringLiteral("dropboxAccount"));
    auto* accountColumn = new QVBoxLayout(accountBox);
    accountColumn->setContentsMargins(0, 0, 0, 0);
    accountColumn->setSpacing(space(Space::s));

    accountStatus_ = new QLabel(putgd::strings::settings::dropbox_panel::signed_out(), accountBox);
    accountStatus_->setObjectName(QStringLiteral("dropboxAccountStatus"));
    accountStatus_->setWordWrap(true);
    accountStatus_->setTextFormat(Qt::PlainText);
    accountStatus_->setProperty("uiStatus", true);
    accountStatus_->setProperty("preferenceNote", true);
    Ui::role(accountStatus_, "secondary");
    accountColumn->addWidget(accountStatus_);

    clientRequirementHint_ = new QLabel(
        putgd::strings::settings::dropbox_panel::add_a_dropbox_app_key(),
        accountBox);
    clientRequirementHint_->setObjectName(QStringLiteral("dropboxClientRequiredHint"));
    clientRequirementHint_->setWordWrap(true);
    clientRequirementHint_->setTextFormat(Qt::PlainText);
    clientRequirementHint_->setProperty("preferenceNote", true);
    Ui::role(clientRequirementHint_, "muted");
    accountColumn->addWidget(clientRequirementHint_);

    auto* buttons = new QHBoxLayout;
    buttons->setSpacing(space(Space::s));
    signInButton_ = new QPushButton(putgd::strings::settings::dropbox_panel::sign_in_with_dropbox(), accountBox);
    signInButton_->setObjectName(QStringLiteral("dropboxSignIn"));
    Ui::role(signInButton_, "primary");
    cancelSignIn_ = new QPushButton(putgd::strings::settings::dropbox_panel::cancel_sign_in(), accountBox);
    cancelSignIn_->setObjectName(QStringLiteral("dropboxCancelSignIn"));
    retryBrowser_ = new QPushButton(putgd::strings::settings::dropbox_panel::open_browser_again(), accountBox);
    retryBrowser_->setObjectName(QStringLiteral("dropboxRetryBrowser"));
    signOutButton_ = new QPushButton(putgd::strings::settings::dropbox_panel::sign_out(), accountBox);
    signOutButton_->setObjectName(QStringLiteral("dropboxSignOut"));
    for (auto* button : {signInButton_, cancelSignIn_, retryBrowser_, signOutButton_}) {
        button->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        buttons->addWidget(button);
    }
    buttons->addStretch(1);
    accountColumn->addLayout(buttons);

    customClientToggle_ = new QPushButton(putgd::strings::settings::dropbox_panel::use_your_own_app_key(), accountBox);
    customClientToggle_->setObjectName(QStringLiteral("dropboxUseCustomClient"));
    customClientToggle_->setFlat(true);
    customClientToggle_->setCheckable(true);
    customClientToggle_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    accountColumn->addWidget(customClientToggle_, 0, Qt::AlignLeft);

    auto* scopeNote = new QLabel(
        putgd::strings::settings::dropbox_panel::sign_in_opens_dropbox_in(),
        accountBox);
    scopeNote->setObjectName(QStringLiteral("dropboxScopeNote"));
    scopeNote->setWordWrap(true);
    scopeNote->setTextFormat(Qt::PlainText);
    scopeNote->setProperty("preferenceNote", true);
    Ui::role(scopeNote, "muted");
    accountColumn->addWidget(scopeNote);

    row(accountForm_, putgd::strings::settings::dropbox_panel::dropbox_account(), accountBox, {});

    connect(signInButton_, &QPushButton::clicked, this, &DropboxPanel::signInRequested);
    connect(cancelSignIn_, &QPushButton::clicked, this, &DropboxPanel::cancelSignInRequested);
    connect(retryBrowser_, &QPushButton::clicked, this, &DropboxPanel::browserRequested);
    connect(signOutButton_, &QPushButton::clicked, this, &DropboxPanel::signOutRequested);
    connect(customClientToggle_, &QPushButton::toggled, this, [this](bool shown) {
        customClientShown_ = shown;
        sync();
        emit customClientToggled(shown);
    });

    // Where files go card: App folder root + subfolders, Refresh, New folder…
    folderForm_ = PreferenceRows::card(page, putgd::strings::settings::dropbox_panel::where_files_go());
    folderForm_->parentWidget()->setObjectName(QStringLiteral("dropboxFolderSection"));

    auto* folderBox = new QWidget(this);
    folderBox->setObjectName(QStringLiteral("dropboxFolderPickerBox"));
    auto* folderLine = new QHBoxLayout(folderBox);
    folderLine->setContentsMargins(0, 0, 0, 0);
    folderLine->setSpacing(space(Space::s));

    folderCombo_ = Ui::choiceBox(folderBox);
    folderCombo_->setObjectName(QStringLiteral("dropboxFolder"));
    folderCombo_->setAccessibleName(putgd::strings::settings::dropbox_panel::upload_folder());
    folderCombo_->setAccessibleDescription(putgd::strings::settings::dropbox_panel::upload_folder());
    folderLine->addWidget(folderCombo_, 1);

    refreshFolders_ = new QPushButton(folderBox);
    refreshFolders_->setObjectName(QStringLiteral("dropboxRefreshFolders"));
    refreshFolders_->setAccessibleName(putgd::strings::settings::dropbox_panel::refresh_folders());
    refreshFolders_->setIcon(Ui::icon("refresh"));
    refreshFolders_->setFixedSize(Ui::scaled(36), Ui::scaled(36));
    refreshFolders_->setProperty("uiIconBase", QSize(20, 20));
    refreshFolders_->setIconSize(QSize(Ui::scaled(20), Ui::scaled(20)));
    refreshFolders_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    refreshFolders_->setToolTip(putgd::strings::settings::dropbox_panel::reload_subfolders_inside_your_dropbox());
    folderLine->addWidget(refreshFolders_);

    createFolder_ = new QPushButton(putgd::strings::settings::dropbox_panel::folder(), folderBox);
    createFolder_->setObjectName(QStringLiteral("dropboxCreateFolder"));
    createFolder_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    createFolder_->setToolTip(putgd::strings::settings::dropbox_panel::create_a_subfolder_inside_apps());
    folderLine->addWidget(createFolder_);

    auto* folderRow = row(folderForm_, putgd::strings::settings::dropbox_panel::upload_folder(), folderBox,
                          putgd::strings::settings::dropbox_panel::shows_your_app_folder_apps());
    folderRow->setProperty("preferenceStacked", true);

    connect(folderCombo_, &QComboBox::activated, this, [this](int idx) {
        if (loading_ || idx < 0) return;
        folderPath_ = folderCombo_->itemData(idx).toString();
        folderName_ = folderCombo_->itemData(idx, dropboxFolderNameRole).toString();
        sync();
        emit edited(QStringLiteral("folderPath"));
    });
    connect(refreshFolders_, &QPushButton::clicked, this, &DropboxPanel::refreshFoldersRequested);
    connect(createFolder_, &QPushButton::clicked, this, &DropboxPanel::createFolderRequested);

    // Links card: Share link vs Keep private (upload only).
    linksForm_ = PreferenceRows::card(page, putgd::strings::settings::dropbox_panel::links());
    linksForm_->parentWidget()->setObjectName(QStringLiteral("dropboxLinksSection"));

    shareRadio_ = new QRadioButton(putgd::strings::settings::dropbox_panel::create_a_share_link(), this);
    shareRadio_->setObjectName(QStringLiteral("dropboxCreateShareLink"));
    privateRadio_ = new QRadioButton(putgd::strings::settings::dropbox_panel::keep_upload_only(), this);
    privateRadio_->setObjectName(QStringLiteral("dropboxKeepPrivate"));

    linksForm_->addRow(PreferenceRows::radio(
        shareRadio_,
        putgd::strings::settings::dropbox_panel::anyone_with_the_link_can(),
        {}));
    linksForm_->addRow(PreferenceRows::radio(
        privateRadio_,
        putgd::strings::settings::dropbox_panel::no_share_link_is_created(),
        {}));

    connect(shareRadio_, &QRadioButton::clicked, this, [this] {
        if (loading_) return;
        shareByDefault_ = true;
        sync();
        emit edited(QStringLiteral("shareByDefault"));
    });
    connect(privateRadio_, &QRadioButton::clicked, this, [this] {
        if (loading_) return;
        shareByDefault_ = false;
        sync();
        emit edited(QStringLiteral("shareByDefault"));
    });

    notice_ = new QLabel(this);
    notice_->setObjectName(QStringLiteral("dropboxNotice"));
    notice_->setWordWrap(true);
    notice_->setTextFormat(Qt::PlainText);
    notice_->setProperty("uiStatus", true);
    Ui::role(notice_, "secondary");
    page->addWidget(notice_);
    notice_->hide();

    // Credentials card row: optional Dropbox App key override (masked input + Clear).
    auto* clientBox = new QWidget(this);
    clientBox->setObjectName(QStringLiteral("dropboxClientBox"));
    auto* clientLayout = new QHBoxLayout(clientBox);
    clientLayout->setContentsMargins(0, 0, 0, 0);
    clientLayout->setSpacing(space(Space::s));

    appKeyInput_ = new QLineEdit(clientBox);
    appKeyInput_->setObjectName(QStringLiteral("dropboxAppKey"));
    appKeyInput_->setEchoMode(QLineEdit::Password);
    appKeyInput_->setPlaceholderText(putgd::strings::settings::dropbox_panel::enter_a_dropbox_app_key());
    appKeyInput_->setAccessibleName(putgd::strings::settings::dropbox_panel::dropbox_app_key());
    clientLayout->addWidget(appKeyInput_, 1);

    clearClientButton_ = new QPushButton(putgd::strings::settings::dropbox_panel::clear(), clientBox);
    clearClientButton_->setObjectName(QStringLiteral("dropboxClearClient"));
    clearClientButton_->setAccessibleName(putgd::strings::settings::dropbox_panel::clear_custom_app_key());
    clearClientButton_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    clientLayout->addWidget(clearClientButton_);

    auto* credRow = credentialRow(
        nullptr, putgd::strings::settings::dropbox_panel::app_key(), clientBox,
        putgd::strings::settings::dropbox_panel::optional_client_app_key_from());
    credentialRows_.append(credRow);

    clientFeedback_ = new QLabel(credRow);
    clientFeedback_->setObjectName(QStringLiteral("dropboxClientFeedback"));
    clientFeedback_->setWordWrap(true);
    clientFeedback_->setTextFormat(Qt::PlainText);
    Ui::role(clientFeedback_, "muted");
    clientFeedback_->hide();
    if (auto* rowLayout = credRow->layout()) rowLayout->addWidget(clientFeedback_);

    connect(clearClientButton_, &QPushButton::clicked, this, &DropboxPanel::clearClientRequested);
    connect(appKeyInput_, &QLineEdit::textChanged, this, [this] {
        if (loading_) return;
        validateClientInput();
        emit secretsEdited();
    });

    setSettings(dropbox::defaults());
}

void DropboxPanel::setSettings(const QJsonObject& s) {
    if (!built_) return;
    loading_ = true;
    apiUrl_ = s["apiUrl"].toString(dropbox::defaultApiUrl);
    accountId_ = s["accountId"].toString();
    accountName_ = s["accountName"].toString();
    folderPath_ = s["folderPath"].toString();
    folderName_ = s["folderName"].toString();
    shareByDefault_ = s["shareByDefault"].toBool(true);
    connectTimeoutMs_ = s["connectTimeoutMs"].toInt(10000);
    requestTimeoutMs_ = s["requestTimeoutMs"].toInt(600000);
    rebuildFolderItems();
    loading_ = false;
    validateClientInput();
    sync();
}

QJsonObject DropboxPanel::settings() const {
    auto s = dropbox::defaults();
    if (!built_) return s;
    s["apiUrl"] = apiUrl_.isEmpty() ? dropbox::defaultApiUrl : apiUrl_;
    s["accountId"] = accountId_;
    s["accountName"] = accountName_;
    s["folderPath"] = folderPath_;
    s["folderName"] = folderName_;
    s["shareByDefault"] = shareByDefault_;
    s["connectTimeoutMs"] = connectTimeoutMs_;
    s["requestTimeoutMs"] = requestTimeoutMs_;
    return s;
}

void DropboxPanel::setSignIn(SignIn state, const QUrl& url) {
    signIn_ = state;
    if (state == SignIn::Idle) signInUrl_.clear();
    else if (url.isValid()) signInUrl_ = url;
    sync();
}

void DropboxPanel::setFolders(const QJsonArray& folders, const QString& selectFolderPath, const QString& selectFolderName) {
    folders_ = folders;
    if (!selectFolderPath.isEmpty()) {
        folderPath_ = selectFolderPath;
        folderName_ = selectFolderName;
    } else if (!folderPath_.isEmpty()) {
        for (const auto& val : folders_) {
            const auto obj = val.toObject();
            if (obj["path"].toString().compare(folderPath_, Qt::CaseInsensitive) == 0 && !obj["name"].toString().isEmpty()) {
                folderPath_ = obj["path"].toString();
                folderName_ = obj["name"].toString();
                break;
            }
        }
    }
    rebuildFolderItems();
    sync();
}

void DropboxPanel::selectFolder(const QString& path, const QString& name) {
    folderPath_ = path;
    folderName_ = name;
    if (!path.isEmpty()) {
        bool exists = false;
        for (int i = 0; i < folders_.size(); ++i) {
            if (folders_[i].toObject()["path"].toString().compare(path, Qt::CaseInsensitive) == 0) {
                auto obj = folders_[i].toObject();
                obj["path"] = path;
                if (!name.isEmpty()) obj["name"] = name;
                folders_[i] = obj;
                exists = true;
                break;
            }
        }
        if (!exists && !name.isEmpty()) folders_.append(QJsonObject{{"path", path}, {"name", name}});
    }
    rebuildFolderItems();
    sync();
}

bool DropboxPanel::setFolderByPath(const QString& path) {
    if (!folderCombo_) return false;
    int idx = -1;
    for (int i = 0; i < folderCombo_->count(); ++i) {
        if (folderCombo_->itemData(i).toString().compare(path, Qt::CaseInsensitive) == 0) {
            idx = i;
            break;
        }
    }
    if (idx < 0) return false;
    folderCombo_->setCurrentIndex(idx);
    folderPath_ = folderCombo_->itemData(idx).toString();
    folderName_ = folderCombo_->itemData(idx, dropboxFolderNameRole).toString();
    sync();
    return true;
}

void DropboxPanel::setShareByDefault(bool share) {
    shareByDefault_ = share;
    sync();
}

void DropboxPanel::setStored(bool clientStored, bool sessionStored, bool known) {
    clientStored_ = clientStored;
    sessionStored_ = sessionStored;
    storedKnown_ = known;
    if (appKeyInput_) {
        appKeyInput_->setPlaceholderText(clientStored
            ? putgd::strings::settings::dropbox_panel::replace_app_key()
            : putgd::strings::settings::dropbox_panel::enter_a_dropbox_app_key());
    }
    sync();
}

void DropboxPanel::setCustomClientShown(bool shown) {
    if (!built_) return;
    customClientShown_ = shown;
    if (customClientToggle_ && customClientToggle_->isChecked() != shown) {
        const QSignalBlocker block(customClientToggle_);
        customClientToggle_->setChecked(shown);
    }
    sync();
}

bool DropboxPanel::needsCustomClientRow() const {
    return !dropbox::hasBuiltInOAuthClient() || customClientShown_ || clientStored_ || hasTypedSecrets();
}

QString DropboxPanel::currentAppKey() const {
    return appKeyInput_ ? appKeyInput_->text().trimmed() : QString();
}

void DropboxPanel::validateClientInput() {
    const QString text = currentAppKey();
    if (text.isEmpty()) {
        clientValid_ = false;
        clientProblem_.clear();
        if (clientFeedback_) clientFeedback_->hide();
        return;
    }
    if (dropbox::validAppKey(text)) {
        clientValid_ = true;
        clientProblem_.clear();
        if (clientFeedback_) {
            Ui::role(clientFeedback_, "success");
            clientFeedback_->setText(putgd::strings::settings::dropbox_panel::dropbox_app_key_ready_select());
            clientFeedback_->show();
        }
    } else {
        clientValid_ = false;
        clientProblem_ = putgd::strings::settings::dropbox_panel::enter_a_valid_dropbox_app();
        if (clientFeedback_) {
            Ui::role(clientFeedback_, "error");
            clientFeedback_->setText(clientProblem_);
            clientFeedback_->show();
        }
    }
}

QMap<QString, QString> DropboxPanel::typedSecrets() const {
    const QString text = currentAppKey();
    if (text.isEmpty()) return {};
    return {{dropbox::appKeyKey(), text}};
}

bool DropboxPanel::hasTypedSecrets() const {
    return !currentAppKey().isEmpty();
}

void DropboxPanel::setTypedSecrets(const QMap<QString, QString>& values) {
    const bool prev = loading_;
    loading_ = true;
    const QString text = values.value(dropbox::appKeyKey());
    if (appKeyInput_) {
        const QSignalBlocker block(appKeyInput_);
        appKeyInput_->setText(text);
    }
    loading_ = prev;
    validateClientInput();
    sync();
}

void DropboxPanel::clearTypedSecrets() {
    const bool prev = loading_;
    loading_ = true;
    clientValid_ = false;
    clientProblem_.clear();
    if (appKeyInput_) {
        const QSignalBlocker block(appKeyInput_);
        appKeyInput_->clear();
    }
    if (clientFeedback_) {
        clientFeedback_->clear();
        clientFeedback_->hide();
    }
    loading_ = prev;
    sync();
}

void DropboxPanel::setBusy(bool busy) {
    busy_ = busy;
    sync();
}

void DropboxPanel::setNotice(const QString& text, bool warning) {
    if (!built_) return;
    notice_->setText(text);
    notice_->setVisible(!text.isEmpty());
    Ui::role(notice_, warning ? "warning" : "secondary");
}

QString DropboxPanel::testLabel() const {
    return shareByDefault_ ? putgd::strings::settings::dropbox_panel::test_upload_link() : putgd::strings::settings::dropbox_panel::test_upload();
}

void DropboxPanel::rebuildFolderItems() {
    if (!folderCombo_) return;
    const QSignalBlocker block(folderCombo_);
    folderCombo_->clear();

    folderCombo_->addItem(putgd::strings::settings::dropbox_panel::app_folder_apps_put_gd(), QStringLiteral(""));
    folderCombo_->setItemData(0, QStringLiteral(""), dropboxFolderNameRole);

    bool foundSelected = folderPath_.isEmpty();
    for (const auto& val : folders_) {
        const auto obj = val.toObject();
        const QString path = obj["path"].toString();
        const QString name = obj["name"].toString();
        if (path.isEmpty() || name.isEmpty()) continue;
        const int idx = folderCombo_->count();
        folderCombo_->addItem(name, path);
        folderCombo_->setItemData(idx, name, dropboxFolderNameRole);
        if (path.compare(folderPath_, Qt::CaseInsensitive) == 0) foundSelected = true;
    }

    if (!foundSelected && !folderPath_.isEmpty()) {
        const QString display = folderName_.isEmpty() ? folderPath_.mid(1) : folderName_;
        const int idx = folderCombo_->count();
        folderCombo_->addItem(display, folderPath_);
        folderCombo_->setItemData(idx, display, dropboxFolderNameRole);
    }

    int selectedIdx = 0;
    for (int i = 0; i < folderCombo_->count(); ++i) {
        if (folderCombo_->itemData(i).toString().compare(folderPath_, Qt::CaseInsensitive) == 0) {
            selectedIdx = i;
            break;
        }
    }
    folderCombo_->setCurrentIndex(selectedIdx);
}

void DropboxPanel::sync() {
    if (!built_) return;
    const bool signingIn = signIn_ != SignIn::Idle;
    const bool signedIn = !accountId_.isEmpty() || !accountName_.isEmpty() || sessionStored_;
    const bool hasClient = dropbox::hasBuiltInOAuthClient() || clientStored_;

    QString statusText;
    switch (signIn_) {
    case SignIn::Starting:
        statusText = putgd::strings::settings::dropbox_panel::opening_dropbox_sign_in();
        break;
    case SignIn::Waiting:
        statusText = putgd::strings::settings::dropbox_panel::finish_signing_in_to_dropbox();
        break;
    case SignIn::BrowserFailed:
        statusText = putgd::strings::settings::dropbox_panel::couldnt_open_the_browser_dropbox();
        break;
    case SignIn::Idle:
        if (!signedIn) statusText = putgd::strings::settings::dropbox_panel::signed_out();
        else if (!accountName_.isEmpty()) statusText = putgd::strings::settings::dropbox_panel::signed_in_as(accountName_);
        else if (!accountId_.isEmpty()) statusText = putgd::strings::settings::dropbox_panel::signed_in_as(accountId_);
        else statusText = putgd::strings::settings::dropbox_panel::signed_in();
        break;
    }
    accountStatus_->setText(statusText);

    clientRequirementHint_->setVisible(!signingIn && !hasClient && !signedIn);
    signInButton_->setText(signedIn ? putgd::strings::settings::dropbox_panel::sign_in_again() : putgd::strings::settings::dropbox_panel::sign_in_with_dropbox());
    signInButton_->setVisible(!signingIn);
    signInButton_->setEnabled(!busy_ && hasClient);

    cancelSignIn_->setVisible(signingIn);
    cancelSignIn_->setEnabled(true);

    retryBrowser_->setVisible(signIn_ == SignIn::BrowserFailed || (signIn_ == SignIn::Waiting && signInUrl_.isValid()));
    retryBrowser_->setEnabled(signInUrl_.isValid());
    retryBrowser_->setText(signIn_ == SignIn::Waiting ? putgd::strings::settings::dropbox_panel::open_browser_again()
                                                      : putgd::strings::settings::dropbox_panel::opening_browser_again());

    signOutButton_->setVisible(signedIn && !signingIn);
    signOutButton_->setEnabled(!busy_);

    customClientToggle_->setVisible(dropbox::hasBuiltInOAuthClient() && !signingIn);
    customClientToggle_->setEnabled(!busy_);

    folderCombo_->setEnabled(!busy_ && signedIn);
    refreshFolders_->setEnabled(!busy_ && signedIn);
    createFolder_->setEnabled(!busy_ && signedIn);

    {
        const QSignalBlocker a(shareRadio_), b(privateRadio_);
        shareRadio_->setChecked(shareByDefault_);
        privateRadio_->setChecked(!shareByDefault_);
    }

    clearClientButton_->setVisible(clientStored_);
    clearClientButton_->setEnabled(!busy_ && clientStored_);
}

QJsonObject DropboxPanel::state() const {
    auto out = settings();
    out["provider"] = provider();
    out["builtInOAuthClient"] = dropbox::hasBuiltInOAuthClient();
    out["signIn"] = signIn_ == SignIn::Starting      ? QStringLiteral("starting")
                  : signIn_ == SignIn::Waiting       ? QStringLiteral("waiting")
                  : signIn_ == SignIn::BrowserFailed ? QStringLiteral("browserFailed")
                                                     : QStringLiteral("idle");
    out["signInUrl"] = signInUrl_.isValid() ? QJsonValue(signInUrl_.toString(QUrl::FullyEncoded)) : QJsonValue();
    out["hasClientInput"] = hasTypedSecrets();
    out["clientInputValid"] = clientValid_;
    out["clientStored"] = clientStored_;
    out["sessionStored"] = sessionStored_;
    out["storedKnown"] = storedKnown_;
    out["clientProblem"] = clientProblem_;
    out["customClientShown"] = customClientShown_;
    if (built_) {
        out["account"] = accountStatus_->text();
        out["folderDisplay"] = folderCombo_->currentText();
        out["folders"] = folders_;
        out["notice"] = notice_->isVisibleTo(this) ? QJsonValue(notice_->text()) : QJsonValue();
        out["actions"] = QJsonObject{
            {"signIn", signInButton_->isVisibleTo(this) && signInButton_->isEnabled()},
            {"cancelSignIn", cancelSignIn_->isVisibleTo(this)},
            {"openBrowser", retryBrowser_->isVisibleTo(this) && retryBrowser_->isEnabled()},
            {"signOut", signOutButton_->isVisibleTo(this) && signOutButton_->isEnabled()},
            {"refreshFolders", refreshFolders_->isVisibleTo(this) && refreshFolders_->isEnabled()},
            {"createFolder", createFolder_->isVisibleTo(this) && createFolder_->isEnabled()},
            {"clearClient", clearClientButton_->isVisibleTo(this) && clearClientButton_->isEnabled()}};
    }
    return out;
}
}
