#pragma once
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QWidget>
#include <functional>

class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;

namespace putgd {
class FileDialog;

// Settings → Destinations → Google Cloud Storage credentials controls (#2339).
// Provides a masked Service Account JSON paste field and an "Import key file…" chooser
// inside SettingsWindow's Credentials card. Never displays private_key, client_email,
// project_id, or raw key material in labels, tooltips, or view state.
class GcsPanel final : public QWidget {
    Q_OBJECT
public:
    using RowBuilder = std::function<QWidget*(QFormLayout*, const QString&, QWidget*, const QString&)>;
    static QString provider();
    static QJsonObject defaultSettings();

    explicit GcsPanel(QWidget* parent = nullptr);
    ~GcsPanel() override;

    void build(const RowBuilder& credentialRow);
    const QList<QWidget*>& credentialRows() const { return credentialRows_; }
    FileDialog& keyChooser() const { return *keyChooser_; }
    bool chooseKeyFile();
    bool importKeyFile(const QString& path);

    void setAllowLoopbackTokenUri(bool allow);
    void setStored(bool stored, bool known);

    QMap<QString, QString> typedSecrets() const;
    bool hasTypedSecrets() const;
    void setTypedSecrets(const QMap<QString, QString>& values);
    void clearTypedSecrets();

    QJsonObject state() const;

signals:
    void secretsEdited();

private:
    void validateInput();
    QString currentJson() const;

    bool loading_ = false;
    bool allowLoopback_ = false;
    bool stored_ = false;
    bool storedKnown_ = false;
    bool valid_ = false;
    bool fromFile_ = false;
    QString importedJson_;
    QString problem_;

    QLineEdit* jsonInput_ = nullptr;
    QPushButton* importButton_ = nullptr;
    QLabel* feedback_ = nullptr;
    FileDialog* keyChooser_ = nullptr;
    QList<QWidget*> credentialRows_;
};
}
