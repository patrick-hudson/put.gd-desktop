#include "UguuPanel.h"
#include "PreferenceRows.h"
#include "Ui.h"
#include "storage/uguu/UguuCommon.h"
#include <QCheckBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace putgd {
using Ui::Space;
using Ui::space;

bool UguuPanel::handles(const QString& provider) { return provider == uguu::providerId; }
QJsonObject UguuPanel::defaultSettings() { return uguu::defaults(); }

UguuPanel::UguuPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("uguuDestinationEditor"));
    hide();
}
UguuPanel::~UguuPanel() = default;

void UguuPanel::build(const RowBuilder& row) {
    if (built_) return;
    built_ = true;
    auto* page = new QVBoxLayout(this);
    page->setContentsMargins(0, 0, 0, 0);
    page->setSpacing(space(Space::xxl));

    // What happens to files comes first: links are public, and put.gd can't take a file back.
    disclosure_ = new Ui::Banner(Ui::Banner::Tone::Info, disclosure(), this);
    disclosure_->setObjectName(QStringLiteral("uguuDisclosure"));
    disclosure_->textLabel()->setObjectName(QStringLiteral("uguuDisclosureText"));
    page->addWidget(disclosure_);

    serverForm_ = PreferenceRows::card(page, QStringLiteral("Server"),
        QStringLiteral("Your Uguu install sets the largest file it takes, how long it keeps files and which types it refuses."));
    serverForm_->parentWidget()->setObjectName(QStringLiteral("uguuServerSection"));
    server_ = new QLineEdit(this);
    server_->setObjectName(QStringLiteral("uguuServer"));
    server_->setPlaceholderText(QStringLiteral("https://files.example.com"));
    server_->setAccessibleName(QStringLiteral("Uguu server address"));
    Ui::setMono(server_);
    auto* serverRow = row(serverForm_, QStringLiteral("Server address"), server_,
        QStringLiteral("The address you open your Uguu site at. Uploads go to its upload.php address."));
    feedback_ = new QLabel(serverRow);
    feedback_->setObjectName(QStringLiteral("uguuServerProblem"));
    feedback_->setWordWrap(true);
    feedback_->setTextFormat(Qt::PlainText);
    feedback_->hide();
    if (auto* rowLayout = serverRow->layout()) rowLayout->addWidget(feedback_);
    connect(server_, &QLineEdit::editingFinished, this, [this] { if (!loading_) commitServer(); });
    connect(server_, &QLineEdit::textChanged, this, [this] { if (!loading_) sync(); });

    insecure_ = new QCheckBox(QStringLiteral("Allow plain HTTP for this destination"), this);
    insecure_->setObjectName(QStringLiteral("uguuAllowHttp"));
    insecureRow_ = row(serverForm_, QStringLiteral("Plain HTTP"), insecure_,
        QStringLiteral("Plain HTTP sends files unencrypted. Use it only on a network you trust."));
    connect(insecure_, &QCheckBox::clicked, this, [this](bool checked) { if (!loading_) setAllowInsecureHttp(checked); });
    setSettings(uguu::defaults());
}

void UguuPanel::setSettings(const QJsonObject& settings) {
    if (!built_) return;
    loading_ = true;
    settings_ = uguu::defaults();
    for (const auto& key : uguu::settingKeys()) if (settings.contains(key)) settings_[key] = settings.value(key);
    problem_.clear();
    {
        const QSignalBlocker a(server_), b(insecure_);
        server_->setText(settings_.value("server").toString());
        insecure_->setChecked(settings_.value("allowInsecureHttp").toBool());
    }
    loading_ = false;
    sync();
}
QJsonObject UguuPanel::settings() const { return settings_; }

bool UguuPanel::setServer(const QString& typed) {
    if (!built_) return false;
    {
        const QSignalBlocker block(server_);
        server_->setText(typed);
    }
    commitServer();
    return problem_.isEmpty();
}

void UguuPanel::setAllowInsecureHttp(bool allow) {
    if (!built_) return;
    {
        const QSignalBlocker block(insecure_);
        insecure_->setChecked(allow);
    }
    if (settings_.value("allowInsecureHttp").toBool() == allow) { sync(); return; }
    settings_["allowInsecureHttp"] = allow;
    // Turning plain HTTP off leaves an http:// address that no longer works: say so, keep it typed.
    if (!allow && server_->text().trimmed().startsWith(QLatin1String("http://"))) commitServer();
    else if (allow && !problem_.isEmpty()) commitServer();
    sync();
    emit edited(QStringLiteral("allowInsecureHttp"));
}

// The typed address becomes the install's base address. Only one that would save is kept in
// the settings; anything else stays typed with the reason beside it, and the last good
// address stays saved.
void UguuPanel::commitServer() {
    const auto typed = server_->text().trimmed();
    const auto clean = typed.isEmpty() ? QString() : uguu::serverAddress(typed);
    QString problem;
    if (!typed.isEmpty() && clean.isEmpty()) problem = QStringLiteral("Enter an address such as https://files.example.com.");
    if (problem.isEmpty()) {
        auto candidate = settings_;
        candidate["server"] = clean;
        if (const auto e = uguu::validateSettings(candidate)) problem = e.message;
    }
    problem_ = problem;
    // Turning Allow plain HTTP off can leave the saved http:// address unusable: it isn't
    // kept, so no setting is ever saved that the destination refuses. The field keeps it typed.
    if (!problem.isEmpty() && uguu::validateSettings(settings_)) {
        settings_["server"] = QString();
        sync();
        emit edited(QStringLiteral("server"));
        return;
    }
    if (problem.isEmpty()) {
        if (clean != server_->text()) { const QSignalBlocker block(server_); server_->setText(clean); }
        if (settings_.value("server").toString() != clean) {
            settings_["server"] = clean;
            sync();
            emit edited(QStringLiteral("server"));
            return;
        }
    }
    sync();
}

QString UguuPanel::disclosure() const {
    return QStringLiteral("Uploads go to your own Uguu server, and anyone with a link can open the file. Uguu has no way for put.gd to delete a file: "
                          "your server removes files when they expire, if it's set to, or you delete them on the server.");
}
QString UguuPanel::testLabel() const { return QStringLiteral("Test connection"); }
QString UguuPanel::testScope() const { return QStringLiteral("Checks that the address answers as an Uguu server. Nothing is uploaded."); }
QString UguuPanel::testToolTip() const { return QStringLiteral("Check that the address is an Uguu server, without uploading a file"); }

void UguuPanel::sync() {
    if (!built_) return;
    disclosure_->setText(disclosure());
    if (feedback_) {
        Ui::feedback(feedback_, problem_, true);
        feedback_->setVisible(!problem_.isEmpty());
    }
    // Shown for an http:// address on another computer, or while the switch is on.
    serverForm_->setRowVisible(insecureRow_, insecure_->isChecked() || uguu::plainHttpAddress(server_->text()));
}

QJsonObject UguuPanel::state() const {
    QJsonObject out{{"provider", uguu::providerId}, {"disclosure", disclosure()}, {"testLabel", testLabel()}, {"testScope", testScope()}};
    out["server"] = settings_.value("server").toString();
    out["allowInsecureHttp"] = settings_.value("allowInsecureHttp").toBool();
    if (built_) {
        out["typedServer"] = server_->text();
        out["plainHttpShown"] = insecureRow_->isVisibleTo(this);
    }
    out["problem"] = problem_.isEmpty() ? QJsonValue() : QJsonValue(problem_);
    return out;
}
}
