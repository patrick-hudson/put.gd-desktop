#pragma once
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QWidget>
#include <functional>
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QRadioButton;
namespace putgd {
namespace Ui { class Banner; }
// Settings → Destinations → Catbox and Litterbox: public third-party hosts the user doesn't
// control. One panel serves both: a disclosure of what the host does with files, then Catbox's
// Uploads card (anonymous, or with the user's userhash, whose masked row sits in Credentials)
// or Litterbox's Expiry card. It never shows or keeps a userhash in settings or view state.
class CatboxPanel final : public QWidget {
    Q_OBJECT
public:
    using RowBuilder = std::function<QWidget*(QFormLayout*, const QString&, QWidget*, const QString&)>;
    explicit CatboxPanel(QWidget* parent = nullptr);
    ~CatboxPanel() override;
    static bool handles(const QString& provider);
    static QJsonObject defaultSettings(const QString& provider);
    void build(const RowBuilder& row, const RowBuilder& credentialRow);
    // Which of the two this panel shows; settings of the other type are never mixed in.
    void setProvider(const QString& provider);
    QString provider() const { return provider_; }
    void setSettings(const QJsonObject& settings);
    QJsonObject settings() const;
    // Catbox with "With your userhash": only then do Credentials and its userhash row show.
    bool usesUserhash() const;
    const QList<QWidget*>& credentialRows() const { return credentialRows_; }
    // The card the connection test sits in while Credentials is hidden.
    QFormLayout* testHost() const;
    // Every card the test may sit in, so Settings can take it from whichever holds it.
    QList<QFormLayout*> testHosts() const { return {uploadsForm_, expiryForm_}; }
    // Set from the setup hint: whether a userhash is loaded, and whether that's known.
    void setStored(bool stored, bool known);
    QMap<QString, QString> typedSecrets() const;
    bool hasTypedSecrets() const;
    bool inputValid() const { return problem_.isEmpty(); }
    void setTypedSecrets(const QMap<QString, QString>& values);
    void clearTypedSecrets();
    void setUploadMode(bool userhash);
    bool setExpiry(const QString& expiry);
    QString disclosure() const;
    QString testLabel() const;
    QString testScope() const;
    QString testToolTip() const;
    // Non-secret form state for ui.catboxDestination and tests.
    QJsonObject state() const;
signals:
    void edited(const QString& field);
    void secretsEdited();
    void clearUserhashRequested();
private:
    void sync();
    void validateInput();
    bool built_ = false;
    bool loading_ = false;
    bool stored_ = false;
    bool storedKnown_ = false;
    QString provider_;
    QString problem_;
    QJsonObject settings_;
    Ui::Banner* disclosure_ = nullptr;
    QFormLayout* uploadsForm_ = nullptr;
    QFormLayout* expiryForm_ = nullptr;
    QRadioButton* anonymous_ = nullptr;
    QRadioButton* userhash_ = nullptr;
    QComboBox* expiry_ = nullptr;
    QLineEdit* userhashInput_ = nullptr;
    QPushButton* clearUserhash_ = nullptr;
    QLabel* feedback_ = nullptr;
    QList<QWidget*> credentialRows_;
};
}
