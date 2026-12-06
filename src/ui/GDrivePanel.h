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
class FileDialog;

// Settings → Destinations → Google Drive (#2346).
// Owns the Account, Where files go, and Links cards plus the Credentials OAuth client
// JSON row and FileDialog. Never echoes or persists OAuth client secrets or tokens.
class GDrivePanel final : public QWidget {
    Q_OBJECT
public:
    using RowBuilder = std::function<QWidget*(QFormLayout*, const QString&, QWidget*, const QString&)>;

    explicit GDrivePanel(QWidget* parent = nullptr);
    ~GDrivePanel() override;

    static QString provider();
    static QJsonObject defaultSettings();

    void build(const RowBuilder& row, const RowBuilder& credentialRow);
    QList<QWidget*> credentialRows() const { return credentialRows_; }

    void setSettings(const QJsonObject& settings);
    QJsonObject settings() const;

    // Sign-in display: Waiting carries the Google OAuth URL for browser reopening or agent completion.
    enum class SignIn { Idle, Starting, Waiting, BrowserFailed };
    void setSignIn(SignIn state, const QUrl& url = {});
    SignIn signIn() const { return signIn_; }
    QUrl signInUrl() const { return signInUrl_; }

    // Folder catalog returned by inspectAccount / connectAccount / createFolder.
    void setFolders(const QJsonArray& folders, const QString& selectFolderId = {}, const QString& selectFolderName = {});
    void selectFolder(const QString& folderId, const QString& folderName);
    bool setFolderById(const QString& folderId);
    void setShareByDefault(bool share);
    bool shareByDefault() const { return shareByDefault_; }

    // Custom OAuth Desktop client JSON controls (Credentials card).
    void setAllowLoopbackEndpoints(bool allow);
    void setStored(bool clientStored, bool sessionStored, bool known);
    bool customClientShown() const { return customClientShown_; }
    void setCustomClientShown(bool shown);
    bool needsCustomClientRow() const;

    bool chooseClientFile();
    bool importClientFile(const QString& path);
    FileDialog& clientChooser() { return *clientChooser_; }

    QMap<QString, QString> typedSecrets() const;
    bool hasTypedSecrets() const;
    bool inputValid() const { return clientValid_; }
    QString inputProblem() const { return clientProblem_; }
    void setTypedSecrets(const QMap<QString, QString>& values);
    void clearTypedSecrets();

    void setBusy(bool busy);
    void setNotice(const QString& text, bool warning = false);
    QString testLabel() const;

    // Non-secret form state for ui.gdriveDestination and tests.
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
    QString currentClientJson() const;
    void validateClientInput();
    void rebuildFolderItems();
    void sync();

    bool built_ = false;
    bool loading_ = false;
    bool busy_ = false;
    bool allowLoopback_ = false;
    bool clientStored_ = false;
    bool sessionStored_ = false;
    bool storedKnown_ = false;
    bool customClientShown_ = false;
    bool clientFromFile_ = false;
    bool clientValid_ = false;
    bool shareByDefault_ = true;

    QString apiUrl_;
    QString accountId_;
    QString accountName_;
    QString folderId_;
    QString folderName_;
    int connectTimeoutMs_ = 10000;
    int requestTimeoutMs_ = 600000;

    QJsonArray folders_;
    SignIn signIn_ = SignIn::Idle;
    QUrl signInUrl_;

    QString importedClientJson_;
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

    QLineEdit* clientJsonInput_ = nullptr;
    QPushButton* importClientButton_ = nullptr;
    QPushButton* clearClientButton_ = nullptr;
    FileDialog* clientChooser_ = nullptr;
};
}
