#include "GDrivePanel.h"
#include "FileDialog.h"
#include "PreferenceRows.h"
#include "Ui.h"
#include "storage/gdrive/GDriveCommon.h"
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QVBoxLayout>
#include "putgd/strings/core.h"
#include "putgd/strings/settings.h"

namespace putgd {
namespace {
constexpr int gdriveFolderNameRole = Qt::UserRole + 1;
}

using Ui::Space;
using Ui::space;

QString GDrivePanel::provider() { return gdrive::providerId; }
QJsonObject GDrivePanel::defaultSettings() { return gdrive::defaults(); }

GDrivePanel::GDrivePanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("gdriveDestinationEditor"));
    hide();
}

GDrivePanel::~GDrivePanel() {
    importedClientJson_.fill(QChar('\0'));
}

void GDrivePanel::build(const RowBuilder& row, const RowBuilder& credentialRow) {
    if (built_) return;
    built_ = true;

    auto* page = new QVBoxLayout(this);
    page->setContentsMargins(0, 0, 0, 0);
    page->setSpacing(space(Space::xxl));

    // Account card: Google OAuth2 browser sign-in (RFC 8252 loopback + PKCE).
    accountForm_ = PreferenceRows::card(
        page, putgd::strings::settings::gdrive_panel::account(),
        putgd::strings::settings::gdrive_panel::sign_in_with_google_to());
    accountForm_->parentWidget()->setObjectName(QStringLiteral("gdriveAccountSection"));

    auto* accountBox = new QWidget(this);
    accountBox->setObjectName(QStringLiteral("gdriveAccount"));
    auto* accountColumn = new QVBoxLayout(accountBox);
    accountColumn->setContentsMargins(0, 0, 0, 0);
    accountColumn->setSpacing(space(Space::s));

    accountStatus_ = new QLabel(putgd::strings::settings::gdrive_panel::signed_out(), accountBox);
    accountStatus_->setObjectName(QStringLiteral("gdriveAccountStatus"));
    accountStatus_->setWordWrap(true);
    accountStatus_->setTextFormat(Qt::PlainText);
    accountStatus_->setProperty("uiStatus", true);
    accountStatus_->setProperty("preferenceNote", true);
    Ui::role(accountStatus_, "secondary");
    accountColumn->addWidget(accountStatus_);

    clientRequirementHint_ = new QLabel(
        putgd::strings::settings::gdrive_panel::add_a_google_oauth_desktop(),
        accountBox);
    clientRequirementHint_->setObjectName(QStringLiteral("gdriveClientRequiredHint"));
    clientRequirementHint_->setWordWrap(true);
    clientRequirementHint_->setTextFormat(Qt::PlainText);
    clientRequirementHint_->setProperty("preferenceNote", true);
    Ui::role(clientRequirementHint_, "muted");
    accountColumn->addWidget(clientRequirementHint_);

    auto* buttons = new QHBoxLayout;
    buttons->setSpacing(space(Space::s));
    signInButton_ = new QPushButton(putgd::strings::settings::gdrive_panel::sign_in_with_google(), accountBox);
    signInButton_->setObjectName(QStringLiteral("gdriveSignIn"));
    Ui::role(signInButton_, "primary");
    cancelSignIn_ = new QPushButton(putgd::strings::settings::gdrive_panel::cancel_sign_in(), accountBox);
    cancelSignIn_->setObjectName(QStringLiteral("gdriveCancelSignIn"));
    retryBrowser_ = new QPushButton(putgd::strings::settings::gdrive_panel::open_browser_again(), accountBox);
    retryBrowser_->setObjectName(QStringLiteral("gdriveRetryBrowser"));
    signOutButton_ = new QPushButton(putgd::strings::settings::gdrive_panel::sign_out(), accountBox);
    signOutButton_->setObjectName(QStringLiteral("gdriveSignOut"));
    for (auto* button : {signInButton_, cancelSignIn_, retryBrowser_, signOutButton_}) {
        button->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        buttons->addWidget(button);
    }
    buttons->addStretch(1);
    accountColumn->addLayout(buttons);

    customClientToggle_ = new QPushButton(putgd::strings::settings::gdrive_panel::use_your_own_oauth_client(), accountBox);
    customClientToggle_->setObjectName(QStringLiteral("gdriveUseCustomClient"));
    customClientToggle_->setFlat(true);
    customClientToggle_->setCheckable(true);
    customClientToggle_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    accountColumn->addWidget(customClientToggle_, 0, Qt::AlignLeft);

    auto* scopeNote = new QLabel(
        putgd::strings::settings::gdrive_panel::sign_in_opens_google_in(),
        accountBox);
    scopeNote->setObjectName(QStringLiteral("gdriveScopeNote"));
    scopeNote->setWordWrap(true);
    scopeNote->setTextFormat(Qt::PlainText);
    scopeNote->setProperty("preferenceNote", true);
    Ui::role(scopeNote, "muted");
    accountColumn->addWidget(scopeNote);

    row(accountForm_, putgd::strings::settings::gdrive_panel::google_account(), accountBox, {});

    connect(signInButton_, &QPushButton::clicked, this, &GDrivePanel::signInRequested);
    connect(cancelSignIn_, &QPushButton::clicked, this, &GDrivePanel::cancelSignInRequested);
    connect(retryBrowser_, &QPushButton::clicked, this, &GDrivePanel::browserRequested);
    connect(signOutButton_, &QPushButton::clicked, this, &GDrivePanel::signOutRequested);
    connect(customClientToggle_, &QPushButton::toggled, this, [this](bool shown) {
        customClientShown_ = shown;
        sync();
        emit customClientToggled(shown);
    });

    // Where files go card: folder picker + Refresh + New folder…
    folderForm_ = PreferenceRows::card(page, putgd::strings::settings::gdrive_panel::where_files_go());
    folderForm_->parentWidget()->setObjectName(QStringLiteral("gdriveFolderSection"));

    auto* folderBox = new QWidget(this);
    folderBox->setObjectName(QStringLiteral("gdriveFolderPickerBox"));
    auto* folderLine = new QHBoxLayout(folderBox);
    folderLine->setContentsMargins(0, 0, 0, 0);
    folderLine->setSpacing(space(Space::s));

    folderCombo_ = Ui::choiceBox(folderBox);
    folderCombo_->setObjectName(QStringLiteral("gdriveFolder"));
    folderCombo_->setAccessibleName(putgd::strings::settings::gdrive_panel::upload_folder());
    folderCombo_->setAccessibleDescription(putgd::strings::settings::gdrive_panel::upload_folder());
    folderLine->addWidget(folderCombo_, 1);

    refreshFolders_ = new QPushButton(folderBox);
    refreshFolders_->setObjectName(QStringLiteral("gdriveRefreshFolders"));
    refreshFolders_->setAccessibleName(putgd::strings::settings::gdrive_panel::refresh_folders());
    refreshFolders_->setIcon(Ui::icon("refresh"));
    refreshFolders_->setFixedSize(Ui::scaled(36), Ui::scaled(36));
    refreshFolders_->setProperty("uiIconBase", QSize(20, 20));
    refreshFolders_->setIconSize(QSize(Ui::scaled(20), Ui::scaled(20)));
    refreshFolders_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    refreshFolders_->setToolTip(putgd::strings::settings::gdrive_panel::reload_google_drive_folders_accessible());
    folderLine->addWidget(refreshFolders_);

    createFolder_ = new QPushButton(putgd::strings::settings::gdrive_panel::folder(), folderBox);
    createFolder_->setObjectName(QStringLiteral("gdriveCreateFolder"));
    createFolder_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    createFolder_->setToolTip(putgd::strings::settings::gdrive_panel::create_a_folder_in_google());
    folderLine->addWidget(createFolder_);

    auto* folderRow = row(folderForm_, putgd::strings::settings::gdrive_panel::upload_folder(), folderBox,
                          putgd::strings::settings::gdrive_panel::shows_my_drive_root_folders());
    folderRow->setProperty("preferenceStacked", true);

    connect(folderCombo_, &QComboBox::activated, this, [this](int idx) {
        if (loading_ || idx < 0) return;
        folderId_ = folderCombo_->itemData(idx).toString();
        folderName_ = folderCombo_->itemData(idx, gdriveFolderNameRole).toString();
        sync();
        emit edited(QStringLiteral("folderId"));
    });
    connect(refreshFolders_, &QPushButton::clicked, this, &GDrivePanel::refreshFoldersRequested);
    connect(createFolder_, &QPushButton::clicked, this, &GDrivePanel::createFolderRequested);

    // Links card: Share link vs Keep private (upload only), matching Proton Drive.
    linksForm_ = PreferenceRows::card(page, putgd::strings::settings::gdrive_panel::links());
    linksForm_->parentWidget()->setObjectName(QStringLiteral("gdriveLinksSection"));

    shareRadio_ = new QRadioButton(putgd::strings::settings::gdrive_panel::create_a_share_link(), this);
    shareRadio_->setObjectName(QStringLiteral("gdriveCreateShareLink"));
    privateRadio_ = new QRadioButton(putgd::strings::settings::gdrive_panel::keep_upload_only(), this);
    privateRadio_->setObjectName(QStringLiteral("gdriveKeepPrivate"));

    linksForm_->addRow(PreferenceRows::radio(
        shareRadio_,
        putgd::strings::settings::gdrive_panel::anyone_with_the_link_can(),
        {}));
    linksForm_->addRow(PreferenceRows::radio(
        privateRadio_,
        putgd::strings::settings::gdrive_panel::no_share_link_is_created(),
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
    notice_->setObjectName(QStringLiteral("gdriveNotice"));
    notice_->setWordWrap(true);
    notice_->setTextFormat(Qt::PlainText);
    notice_->setProperty("uiStatus", true);
    Ui::role(notice_, "secondary");
    page->addWidget(notice_);
    notice_->hide();

    // Credentials card row: Google OAuth Desktop client JSON (masked input + Import JSON file… + Clear).
    auto* clientBox = new QWidget(this);
    clientBox->setObjectName(QStringLiteral("gdriveClientBox"));
    auto* clientLayout = new QHBoxLayout(clientBox);
    clientLayout->setContentsMargins(0, 0, 0, 0);
    clientLayout->setSpacing(space(Space::s));

    clientJsonInput_ = new QLineEdit(clientBox);
    clientJsonInput_->setObjectName(QStringLiteral("gdriveClientJson"));
    clientJsonInput_->setEchoMode(QLineEdit::Password);
    clientJsonInput_->setPlaceholderText(putgd::strings::settings::gdrive_panel::paste_desktop_oauth_client_json());
    clientJsonInput_->setAccessibleName(putgd::strings::settings::gdrive_panel::google_oauth_client_json());
    clientLayout->addWidget(clientJsonInput_, 1);

    importClientButton_ = new QPushButton(putgd::strings::settings::gdrive_panel::import_json_file(), clientBox);
    importClientButton_->setObjectName(QStringLiteral("gdriveImportClient"));
    importClientButton_->setAccessibleName(putgd::strings::settings::gdrive_panel::import_google_oauth_desktop_client());
    importClientButton_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    clientLayout->addWidget(importClientButton_);

    clearClientButton_ = new QPushButton(putgd::strings::settings::gdrive_panel::clear(), clientBox);
    clearClientButton_->setObjectName(QStringLiteral("gdriveClearClient"));
    clearClientButton_->setAccessibleName(putgd::strings::settings::gdrive_panel::clear_custom_oauth_client());
    clearClientButton_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    clientLayout->addWidget(clearClientButton_);

    auto* credRow = credentialRow(
        nullptr, putgd::strings::settings::gdrive_panel::oauth_client_json(), clientBox,
        putgd::strings::settings::gdrive_panel::desktop_app_oauth_client_json());
    credentialRows_.append(credRow);

    clientFeedback_ = new QLabel(credRow);
    clientFeedback_->setObjectName(QStringLiteral("gdriveClientFeedback"));
    clientFeedback_->setWordWrap(true);
    clientFeedback_->setTextFormat(Qt::PlainText);
    Ui::role(clientFeedback_, "muted");
    clientFeedback_->hide();
    if (auto* rowLayout = credRow->layout()) rowLayout->addWidget(clientFeedback_);

    clientChooser_ = new FileDialog(this);

    connect(importClientButton_, &QPushButton::clicked, this, [this] { chooseClientFile(); });
    connect(clearClientButton_, &QPushButton::clicked, this, &GDrivePanel::clearClientRequested);
    connect(clientJsonInput_, &QLineEdit::textChanged, this, [this] {
        if (loading_) return;
        if (!importedClientJson_.isEmpty()) {
            importedClientJson_.fill(QChar('\0'));
            importedClientJson_.clear();
            clientFromFile_ = false;
        }
        validateClientInput();
        emit secretsEdited();
    });

    setSettings(gdrive::defaults());
}

void GDrivePanel::setSettings(const QJsonObject& s) {
    if (!built_) return;
    loading_ = true;
    apiUrl_ = s["apiUrl"].toString(gdrive::defaultApiUrl);
    accountId_ = s["accountId"].toString();
    accountName_ = s["accountName"].toString();
    folderId_ = s["folderId"].toString();
    folderName_ = s["folderName"].toString();
    shareByDefault_ = s["shareByDefault"].toBool(true);
    connectTimeoutMs_ = s["connectTimeoutMs"].toInt(10000);
    requestTimeoutMs_ = s["requestTimeoutMs"].toInt(600000);
    allowLoopback_ = gdrive::isLoopbackUrl(apiUrl_);
    rebuildFolderItems();
    loading_ = false;
    validateClientInput();
    sync();
}

QJsonObject GDrivePanel::settings() const {
    auto s = gdrive::defaults();
    if (!built_) return s;
    s["apiUrl"] = apiUrl_.isEmpty() ? gdrive::defaultApiUrl : apiUrl_;
    s["accountId"] = accountId_;
    s["accountName"] = accountName_;
    s["folderId"] = folderId_;
    s["folderName"] = folderName_;
    s["shareByDefault"] = shareByDefault_;
    s["connectTimeoutMs"] = connectTimeoutMs_;
    s["requestTimeoutMs"] = requestTimeoutMs_;
    return s;
}

void GDrivePanel::setSignIn(SignIn state, const QUrl& url) {
    signIn_ = state;
    if (state == SignIn::Idle) signInUrl_.clear();
    else if (url.isValid()) signInUrl_ = url;
    sync();
}

void GDrivePanel::setFolders(const QJsonArray& folders, const QString& selectFolderId, const QString& selectFolderName) {
    folders_ = folders;
    if (!selectFolderId.isEmpty()) {
        folderId_ = selectFolderId;
        folderName_ = selectFolderName;
    } else if (!folderId_.isEmpty() && folderId_ != gdrive::rootFolderId) {
        // Refresh cached display name if the folder was renamed in Google Drive.
        for (const auto& val : folders_) {
            const auto obj = val.toObject();
            if (obj["id"].toString() == folderId_ && !obj["name"].toString().isEmpty()) {
                folderName_ = obj["name"].toString();
                break;
            }
        }
    }
    rebuildFolderItems();
    sync();
}

void GDrivePanel::selectFolder(const QString& id, const QString& name) {
    folderId_ = id;
    folderName_ = name;
    if (!id.isEmpty() && id != gdrive::rootFolderId) {
        bool exists = false;
        for (int i = 0; i < folders_.size(); ++i) {
            if (folders_[i].toObject()["id"].toString() == id) {
                auto obj = folders_[i].toObject();
                if (!name.isEmpty()) obj["name"] = name;
                folders_[i] = obj;
                exists = true;
                break;
            }
        }
        if (!exists && !name.isEmpty()) folders_.append(QJsonObject{{"id", id}, {"name", name}});
    }
    rebuildFolderItems();
    sync();
}

bool GDrivePanel::setFolderById(const QString& id) {
    if (!folderCombo_) return false;
    const int idx = folderCombo_->findData(id);
    if (idx < 0) return false;
    folderCombo_->setCurrentIndex(idx);
    folderId_ = folderCombo_->itemData(idx).toString();
    folderName_ = folderCombo_->itemData(idx, gdriveFolderNameRole).toString();
    sync();
    return true;
}

void GDrivePanel::setShareByDefault(bool share) {
    shareByDefault_ = share;
    sync();
}

void GDrivePanel::setAllowLoopbackEndpoints(bool allow) {
    if (allowLoopback_ == allow) return;
    allowLoopback_ = allow;
    validateClientInput();
}

void GDrivePanel::setStored(bool clientStored, bool sessionStored, bool known) {
    clientStored_ = clientStored;
    sessionStored_ = sessionStored;
    storedKnown_ = known;
    if (clientJsonInput_) {
        clientJsonInput_->setPlaceholderText(clientStored
            ? putgd::strings::settings::gdrive_panel::paste_import_a_desktop_oauth()
            : putgd::strings::settings::gdrive_panel::paste_desktop_oauth_client_json());
    }
    sync();
}

void GDrivePanel::setCustomClientShown(bool shown) {
    if (!built_) return;
    customClientShown_ = shown;
    if (customClientToggle_ && customClientToggle_->isChecked() != shown) {
        const QSignalBlocker block(customClientToggle_);
        customClientToggle_->setChecked(shown);
    }
    sync();
}

bool GDrivePanel::needsCustomClientRow() const {
    return !gdrive::hasBuiltInOAuthClient() || customClientShown_ || clientStored_ || hasTypedSecrets();
}

bool GDrivePanel::chooseClientFile() {
    if (!clientChooser_ || clientChooser_->isOpen()) return false;
    auto folder = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (folder.isEmpty() || !QFileInfo(folder).isDir()) folder = QDir::homePath();
    return clientChooser_->open(
        {FileDialog::Mode::Open, putgd::strings::core::window::title(putgd::strings::settings::gdrive_panel::import_google_oauth_client_json()), folder, {},
         {{putgd::strings::settings::gdrive_panel::json_files(), {QStringLiteral("*.json")}}}},
        [this](const FileDialog::Result& result) {
            if (result.failed()) {
                clientProblem_ = result.error;
                clientValid_ = false;
                if (clientFeedback_) {
                    Ui::role(clientFeedback_, "error");
                    clientFeedback_->setText(clientProblem_);
                    clientFeedback_->show();
                }
                emit secretsEdited();
                return;
            }
            if (!result.chosen()) return;
            importClientFile(result.path);
        });
}

bool GDrivePanel::importClientFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        clientProblem_ = putgd::strings::settings::gdrive_panel::couldnt_read_the_selected_oauth();
        clientValid_ = false;
        if (clientFeedback_) {
            Ui::role(clientFeedback_, "error");
            clientFeedback_->setText(clientProblem_);
            clientFeedback_->show();
        }
        emit secretsEdited();
        return false;
    }
    const QByteArray raw = file.read(gdrive::maximumClientJsonBytes + 1);
    file.close();
    if (raw.size() > gdrive::maximumClientJsonBytes) {
        clientProblem_ = putgd::strings::settings::gdrive_panel::the_selected_oauth_client_file();
        clientValid_ = false;
        if (clientFeedback_) {
            Ui::role(clientFeedback_, "error");
            clientFeedback_->setText(clientProblem_);
            clientFeedback_->show();
        }
        emit secretsEdited();
        return false;
    }
    QString text = QString::fromUtf8(raw);
    Error err;
    if (!gdrive::parseOAuthClientJson(text, allowLoopback_, &err)) {
        text.fill(QChar('\0'));
        importedClientJson_.fill(QChar('\0'));
        importedClientJson_.clear();
        clientFromFile_ = false;
        clientValid_ = false;
        clientProblem_ = err.message;
        if (clientFeedback_) {
            Ui::role(clientFeedback_, "error");
            clientFeedback_->setText(clientProblem_);
            clientFeedback_->show();
        }
        emit secretsEdited();
        return false;
    }
    const QSignalBlocker block(clientJsonInput_);
    clientJsonInput_->clear();
    importedClientJson_.fill(QChar('\0'));
    importedClientJson_ = std::move(text);
    clientFromFile_ = true;
    clientValid_ = true;
    clientProblem_.clear();
    if (clientFeedback_) {
        Ui::role(clientFeedback_, "success");
        clientFeedback_->setText(putgd::strings::settings::gdrive_panel::oauth_desktop_client_json_loaded());
        clientFeedback_->show();
    }
    emit secretsEdited();
    return true;
}

QString GDrivePanel::currentClientJson() const {
    if (!importedClientJson_.isEmpty()) return importedClientJson_;
    return clientJsonInput_ ? clientJsonInput_->text() : QString();
}

void GDrivePanel::validateClientInput() {
    const QString text = currentClientJson();
    if (text.isEmpty()) {
        clientValid_ = false;
        clientProblem_.clear();
        if (clientFeedback_) clientFeedback_->hide();
        return;
    }
    Error err;
    if (gdrive::parseOAuthClientJson(text, allowLoopback_, &err)) {
        clientValid_ = true;
        clientProblem_.clear();
        if (clientFeedback_) {
            Ui::role(clientFeedback_, "success");
            clientFeedback_->setText(clientFromFile_
                ? putgd::strings::settings::gdrive_panel::oauth_desktop_client_json_loaded()
                : putgd::strings::settings::gdrive_panel::oauth_desktop_client_json_ready());
            clientFeedback_->show();
        }
    } else {
        clientValid_ = false;
        clientProblem_ = err.message;
        if (clientFeedback_) {
            Ui::role(clientFeedback_, "error");
            clientFeedback_->setText(clientProblem_);
            clientFeedback_->show();
        }
    }
}

QMap<QString, QString> GDrivePanel::typedSecrets() const {
    const QString text = currentClientJson();
    if (text.isEmpty()) return {};
    return {{gdrive::oauthClientKey(), text}};
}

bool GDrivePanel::hasTypedSecrets() const {
    return !currentClientJson().isEmpty();
}

void GDrivePanel::setTypedSecrets(const QMap<QString, QString>& values) {
    const bool prev = loading_;
    loading_ = true;
    importedClientJson_.fill(QChar('\0'));
    importedClientJson_.clear();
    clientFromFile_ = false;
    const QString text = values.value(gdrive::oauthClientKey());
    if (clientJsonInput_) {
        const QSignalBlocker block(clientJsonInput_);
        clientJsonInput_->setText(text);
    }
    loading_ = prev;
    validateClientInput();
    sync();
}

void GDrivePanel::clearTypedSecrets() {
    const bool prev = loading_;
    loading_ = true;
    importedClientJson_.fill(QChar('\0'));
    importedClientJson_.clear();
    clientFromFile_ = false;
    clientValid_ = false;
    clientProblem_.clear();
    if (clientJsonInput_) {
        const QSignalBlocker block(clientJsonInput_);
        clientJsonInput_->clear();
    }
    if (clientFeedback_) {
        clientFeedback_->clear();
        clientFeedback_->hide();
    }
    loading_ = prev;
    sync();
}

void GDrivePanel::setBusy(bool busy) {
    busy_ = busy;
    sync();
}

void GDrivePanel::setNotice(const QString& text, bool warning) {
    if (!built_) return;
    notice_->setText(text);
    notice_->setVisible(!text.isEmpty());
    Ui::role(notice_, warning ? "warning" : "secondary");
}

QString GDrivePanel::testLabel() const {
    return shareByDefault_ ? putgd::strings::settings::gdrive_panel::test_upload_link() : putgd::strings::settings::gdrive_panel::test_upload();
}

void GDrivePanel::rebuildFolderItems() {
    if (!folderCombo_) return;
    const QSignalBlocker block(folderCombo_);
    folderCombo_->clear();

    if (folderId_.isEmpty()) {
        folderCombo_->addItem(putgd::strings::settings::gdrive_panel::choose_a_folder(), QString());
        folderCombo_->setItemData(0, QString(), gdriveFolderNameRole);
    }

    const int rootIdx = folderCombo_->count();
    folderCombo_->addItem(putgd::strings::settings::gdrive_panel::my_drive_root(), gdrive::rootFolderId);
    folderCombo_->setItemData(rootIdx, putgd::strings::settings::gdrive_panel::my_drive_root(), gdriveFolderNameRole);

    bool foundSelected = folderId_.isEmpty() || folderId_ == gdrive::rootFolderId;
    for (const auto& val : folders_) {
        const auto obj = val.toObject();
        const QString id = obj["id"].toString();
        const QString name = obj["name"].toString();
        if (id.isEmpty() || name.isEmpty() || id == gdrive::rootFolderId) continue;
        const int idx = folderCombo_->count();
        folderCombo_->addItem(name, id);
        folderCombo_->setItemData(idx, name, gdriveFolderNameRole);
        if (id == folderId_) foundSelected = true;
    }

    if (!foundSelected && !folderId_.isEmpty()) {
        const QString display = folderName_.isEmpty() ? folderId_ : folderName_;
        const int idx = folderCombo_->count();
        folderCombo_->addItem(display, folderId_);
        folderCombo_->setItemData(idx, display, gdriveFolderNameRole);
    }

    const int selectedIdx = folderCombo_->findData(folderId_);
    folderCombo_->setCurrentIndex(selectedIdx >= 0 ? selectedIdx : 0);
}

void GDrivePanel::sync() {
    if (!built_) return;
    const bool signingIn = signIn_ != SignIn::Idle;
    const bool signedIn = !accountId_.isEmpty() || !accountName_.isEmpty();
    const bool hasClient = gdrive::hasBuiltInOAuthClient() || clientStored_;

    QString statusText;
    switch (signIn_) {
    case SignIn::Starting:
        statusText = putgd::strings::settings::gdrive_panel::opening_google_sign_in();
        break;
    case SignIn::Waiting:
        statusText = putgd::strings::settings::gdrive_panel::finish_signing_in_to_google();
        break;
    case SignIn::BrowserFailed:
        statusText = putgd::strings::settings::gdrive_panel::couldnt_open_the_browser_google();
        break;
    case SignIn::Idle:
        statusText = signedIn
                         ? putgd::strings::settings::gdrive_panel::signed_in_as(accountName_.isEmpty() ? accountId_ : accountName_)
                         : putgd::strings::settings::gdrive_panel::signed_out();
        break;
    }
    accountStatus_->setText(statusText);

    clientRequirementHint_->setVisible(!signingIn && !hasClient && !signedIn);
    signInButton_->setText(signedIn ? putgd::strings::settings::gdrive_panel::sign_in_again() : putgd::strings::settings::gdrive_panel::sign_in_with_google());
    signInButton_->setVisible(!signingIn);
    signInButton_->setEnabled(!busy_ && hasClient);

    cancelSignIn_->setVisible(signingIn);
    cancelSignIn_->setEnabled(true);

    retryBrowser_->setVisible(signIn_ == SignIn::BrowserFailed || (signIn_ == SignIn::Waiting && signInUrl_.isValid()));
    retryBrowser_->setEnabled(signInUrl_.isValid());
    retryBrowser_->setText(signIn_ == SignIn::Waiting ? putgd::strings::settings::gdrive_panel::open_browser_again()
                                                      : putgd::strings::settings::gdrive_panel::opening_browser_again());

    signOutButton_->setVisible(signedIn && !signingIn);
    signOutButton_->setEnabled(!busy_);

    customClientToggle_->setVisible(gdrive::hasBuiltInOAuthClient() && !signingIn);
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

QJsonObject GDrivePanel::state() const {
    auto out = settings();
    out["provider"] = provider();
    out["builtInOAuthClient"] = gdrive::hasBuiltInOAuthClient();
    out["signIn"] = signIn_ == SignIn::Starting      ? QStringLiteral("starting")
                  : signIn_ == SignIn::Waiting       ? QStringLiteral("waiting")
                  : signIn_ == SignIn::BrowserFailed ? QStringLiteral("browserFailed")
                                                     : QStringLiteral("idle");
    out["signInUrl"] = signInUrl_.isValid() ? QJsonValue(signInUrl_.toString(QUrl::FullyEncoded)) : QJsonValue();
    out["hasClientInput"] = hasTypedSecrets();
    out["clientInputValid"] = clientValid_;
    out["clientFromFile"] = clientFromFile_;
    out["clientStored"] = clientStored_;
    out["sessionStored"] = sessionStored_;
    out["storedKnown"] = storedKnown_;
    out["clientProblem"] = clientProblem_;
    out["customClientShown"] = customClientShown_;
    out["clientChooser"] = clientChooser_ ? clientChooser_->state() : QJsonObject{};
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
