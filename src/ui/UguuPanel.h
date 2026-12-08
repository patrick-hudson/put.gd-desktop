#pragma once
#include <QJsonObject>
#include <QWidget>
#include <functional>
class QCheckBox;
class QFormLayout;
class QLabel;
class QLineEdit;
namespace putgd {
namespace Ui { class Banner; }
// Settings → Destinations → Uguu: the user's own nokonoko/Uguu server. A disclosure of what
// the server does with files (public links put.gd can't delete), then the Server card: its
// address and Allow plain HTTP. Uguu takes no credentials, so there is no Credentials card;
// the connection test sits in the Server card.
class UguuPanel final : public QWidget {
    Q_OBJECT
public:
    using RowBuilder = std::function<QWidget*(QFormLayout*, const QString&, QWidget*, const QString&)>;
    explicit UguuPanel(QWidget* parent = nullptr);
    ~UguuPanel() override;
    static bool handles(const QString& provider);
    static QJsonObject defaultSettings();
    void build(const RowBuilder& row);
    void setSettings(const QJsonObject& settings);
    QJsonObject settings() const;
    // The card the connection test sits in.
    QFormLayout* testHost() const { return serverForm_; }
    // Typed into the form (ui.uguuDestination), then saved as a user's edit is.
    bool setServer(const QString& typed);
    void setAllowInsecureHttp(bool allow);
    // What is wrong with the typed server address, or empty. The settings keep the last good one.
    QString problem() const { return problem_; }
    // Takes the typed address as editing it finished would (a test pressed with the field focused).
    void commitTyped() { if (built_) commitServer(); }
    QString disclosure() const;
    QString testLabel() const;
    QString testScope() const;
    QString testToolTip() const;
    // Non-secret form state for ui.uguuDestination and tests.
    QJsonObject state() const;
signals:
    void edited(const QString& field);
private:
    void commitServer();
    void sync();
    bool built_ = false;
    bool loading_ = false;
    QString problem_;
    QJsonObject settings_;
    Ui::Banner* disclosure_ = nullptr;
    QFormLayout* serverForm_ = nullptr;
    QLineEdit* server_ = nullptr;
    QCheckBox* insecure_ = nullptr;
    QWidget* insecureRow_ = nullptr;
    QLabel* feedback_ = nullptr;
};
}
