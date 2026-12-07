#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QUrl>
#include <QWidget>
#include <functional>

class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QRadioButton;

namespace putgd {
// Settings → Destinations → Dropbox (#2359).
// Owns the Account, Where files go, and Links cards plus the optional Credentials App key
// override row. Never echoes or persists OAuth tokens or App keys in settings.
class DropboxPanel final : public QWidget {
    Q_OBJECT
public:
    using RowBuilder = std::function<QWidget*(QFormLayout*, const QString&, QWidget*, const QString&)>;

    explicit DropboxPanel(QWidget* parent = nullptr);
    ~DropboxPanel() override;

    static QString provider();
    static QJsonObject defaultSettings();

    void build(const RowBuilder& row, const RowBuilder& credentialRow);
    QList<QWidget*> credentialRows() const { return credentialRows_; }

    void setSettings(const QJsonObject& settings);
    QJsonObject settings() const;

    // Sign-in display: Waiting carries the Dropbox OAuth URL for browser reopening or agent completion.
    enum class SignIn { Idle, Starting, Waiting, BrowserFailed };
    void setSignIn(SignIn state, const QUrl& url = {});
    SignIn signIn() const { return signIn_; }
    QUrl signInUrl() const { return signInUrl_; }

    // Subfolder catalog returned by inspectAccount / connectAccount / createFolder.
    void setFolders(const QJsonArray& folders, const QString& selectFolderPath = {}, const QString& selectFolderName = {});
    void selectFolder(const QString& folderPath, const QString& folderName);
    bool setFolderByPath(const QString& folderPath);
    void setShareByDefault(bool share);
    bool shareByDefault() const { return shareByDefault_; }

    // Custom App key override controls (Credentials card).
    void setStored(bool clientStored, bool sessionStored, bool known);
    bool customClientShown() const { return customClientShown_; }
    void setCustomClientShown(bool shown);
    bool needsCustomClientRow() const;

    QMap<QString, QString> typedSecrets() const;
    bool hasTypedSecrets() const;
    bool inputValid() const { return clientValid_; }
    QString inputProblem() const { return clientProblem_; }
    void setTypedSecrets(const QMap<QString, QString>& values);
    void clearTypedSecrets();

    void setBusy(bool busy);
    void setNotice(const QString& text, bool warning = false);
    QString testLabel() const;

    // Non-secret form state for ui.dropboxDestination and tests.
    QJsonObject state() const;

signals:
    void edited(const QString& field);
    void secretsEdited();
    void signInRequested();
    void cancelSignInRequested();
    void browserRequested();
    void signOutRequested();
    void refreshFoldersRequested();
    void createFolderRequested();
    void clearClientRequested();
    void customClientToggled(bool shown);

private:
    QString currentAppKey() const;
    void validateClientInput();
    void rebuildFolderItems();
    void sync();

    bool built_ = false;
    bool loading_ = false;
    bool busy_ = false;
    bool clientStored_ = false;
    bool sessionStored_ = false;
    bool storedKnown_ = false;
    bool customClientShown_ = false;
    bool clientValid_ = false;
    bool shareByDefault_ = true;

    QString apiUrl_;
    QString accountId_;
    QString accountName_;
    QString folderPath_;
    QString folderName_;
    int connectTimeoutMs_ = 10000;
    int requestTimeoutMs_ = 600000;

    QJsonArray folders_;
    SignIn signIn_ = SignIn::Idle;
    QUrl signInUrl_;

    QString clientProblem_;

    QList<QWidget*> credentialRows_;
    QFormLayout* accountForm_ = nullptr;
    QFormLayout* folderForm_ = nullptr;
    QFormLayout* linksForm_ = nullptr;

    QLabel* accountStatus_ = nullptr;
    QLabel* clientRequirementHint_ = nullptr;
    QLabel* notice_ = nullptr;
    QLabel* clientFeedback_ = nullptr;

    QPushButton* signInButton_ = nullptr;
    QPushButton* cancelSignIn_ = nullptr;
    QPushButton* retryBrowser_ = nullptr;
    QPushButton* signOutButton_ = nullptr;
    QPushButton* customClientToggle_ = nullptr;

    QComboBox* folderCombo_ = nullptr;
    QPushButton* refreshFolders_ = nullptr;
    QPushButton* createFolder_ = nullptr;

    QRadioButton* shareRadio_ = nullptr;
    QRadioButton* privateRadio_ = nullptr;

    QLineEdit* appKeyInput_ = nullptr;
    QPushButton* clearClientButton_ = nullptr;
};
}
