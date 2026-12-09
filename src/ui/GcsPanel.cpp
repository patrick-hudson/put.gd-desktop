#include "GcsPanel.h"
#include "FileDialog.h"
#include "Ui.h"
#include "storage/gcs/GcsCommon.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStandardPaths>
#include "putgd/strings/core.h"
#include "putgd/strings/settings.h"

namespace putgd {
using Ui::Space;
using Ui::space;

QString GcsPanel::provider() { return gcs::providerId; }
QJsonObject GcsPanel::defaultSettings() { return gcs::defaults(); }

GcsPanel::GcsPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("gcsPanel"));
    hide();
}

GcsPanel::~GcsPanel() {
    importedJson_.fill(QChar('\0'));
}

void GcsPanel::build(const RowBuilder& credentialRow) {
    auto* box = new QWidget(this);
    box->setObjectName(QStringLiteral("gcsServiceAccountBox"));
    auto* layout = new QHBoxLayout(box);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(space(Space::s));

    jsonInput_ = new QLineEdit(box);
    jsonInput_->setObjectName(QStringLiteral("gcsServiceAccountJson"));
    jsonInput_->setEchoMode(QLineEdit::Password);
    jsonInput_->setPlaceholderText(putgd::strings::settings::gcs_panel::paste_service_account_json_import());
    jsonInput_->setAccessibleName(putgd::strings::settings::gcs_panel::service_account_json());
    layout->addWidget(jsonInput_, 1);

    importButton_ = new QPushButton(putgd::strings::settings::gcs_panel::import_key_file(), box);
    importButton_->setObjectName(QStringLiteral("gcsImportKey"));
    importButton_->setAccessibleName(putgd::strings::settings::gcs_panel::import_google_cloud_service_account());
    importButton_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    layout->addWidget(importButton_);

    auto* row = credentialRow(nullptr, putgd::strings::settings::gcs_panel::service_account_key(), box,
                              putgd::strings::settings::gcs_panel::google_cloud_service_account_json());
    credentialRows_.append(row);

    feedback_ = new QLabel(row);
    feedback_->setObjectName(QStringLiteral("gcsKeyFeedback"));
    feedback_->setWordWrap(true);
    feedback_->setTextFormat(Qt::PlainText);
    Ui::role(feedback_, "muted");
    feedback_->hide();
    if (auto* rowLayout = row->layout()) rowLayout->addWidget(feedback_);

    keyChooser_ = new FileDialog(this);

    connect(importButton_, &QPushButton::clicked, this, [this] { chooseKeyFile(); });
    connect(jsonInput_, &QLineEdit::textChanged, this, [this] {
        if (loading_) return;
        if (!importedJson_.isEmpty()) {
            importedJson_.fill(QChar('\0'));
            importedJson_.clear();
            fromFile_ = false;
        }
        validateInput();
        emit secretsEdited();
    });
}

bool GcsPanel::chooseKeyFile() {
    if (!keyChooser_ || keyChooser_->isOpen()) return false;
    auto folder = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (folder.isEmpty() || !QFileInfo(folder).isDir()) folder = QDir::homePath();
    return keyChooser_->open(
        {FileDialog::Mode::Open, putgd::strings::core::window::title(putgd::strings::settings::gcs_panel::import_service_account_json_topic()), folder, {},
         {{putgd::strings::settings::gcs_panel::json_files(), {QStringLiteral("*.json")}}}},
        [this](const FileDialog::Result& result) {
            if (result.failed()) {
                problem_ = result.error;
                valid_ = false;
                if (feedback_) {
                    Ui::role(feedback_, "error");
                    feedback_->setText(problem_);
                    feedback_->show();
                }
                emit secretsEdited();
                return;
            }
            if (!result.chosen()) return;
            importKeyFile(result.path);
        });
}

bool GcsPanel::importKeyFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        problem_ = putgd::strings::settings::gcs_panel::couldnt_read_the_selected_key();
        valid_ = false;
        if (feedback_) {
            Ui::role(feedback_, "error");
            feedback_->setText(problem_);
            feedback_->show();
        }
        emit secretsEdited();
        return false;
    }
    const QByteArray raw = file.read(gcs::maximumServiceAccountJsonBytes + 1);
    file.close();
    if (raw.size() > gcs::maximumServiceAccountJsonBytes) {
        problem_ = putgd::strings::settings::gcs_panel::the_selected_key_file_is();
        valid_ = false;
        if (feedback_) {
            Ui::role(feedback_, "error");
            feedback_->setText(problem_);
            feedback_->show();
        }
        emit secretsEdited();
        return false;
    }
    QString text = QString::fromUtf8(raw);
    Error err;
    const auto parsed = gcs::parseServiceAccountJson(text, allowLoopback_, &err);
    if (!parsed) {
        text.fill(QChar('\0'));
        importedJson_.fill(QChar('\0'));
        importedJson_.clear();
        fromFile_ = false;
        valid_ = false;
        problem_ = err.message;
        if (feedback_) {
            Ui::role(feedback_, "error");
            feedback_->setText(problem_);
            feedback_->show();
        }
        emit secretsEdited();
        return false;
    }
    const QSignalBlocker block(jsonInput_);
    jsonInput_->clear();
    importedJson_.fill(QChar('\0'));
    importedJson_ = std::move(text);
    fromFile_ = true;
    valid_ = true;
    problem_.clear();
    if (feedback_) {
        Ui::role(feedback_, "success");
        feedback_->setText(putgd::strings::settings::gcs_panel::service_account_key_file_loaded());
        feedback_->show();
    }
    emit secretsEdited();
    return true;
}

void GcsPanel::setAllowLoopbackTokenUri(bool allow) {
    if (allowLoopback_ == allow) return;
    allowLoopback_ = allow;
    validateInput();
}

void GcsPanel::setStored(bool stored, bool known) {
    stored_ = stored;
    storedKnown_ = known;
    if (jsonInput_) {
        jsonInput_->setPlaceholderText(stored
            ? putgd::strings::settings::gcs_panel::paste_import_a_json_key()
            : putgd::strings::settings::gcs_panel::paste_service_account_json_import());
    }
}

QString GcsPanel::currentJson() const {
    if (!importedJson_.isEmpty()) return importedJson_;
    return jsonInput_ ? jsonInput_->text() : QString();
}

void GcsPanel::validateInput() {
    const QString text = currentJson();
    if (text.isEmpty()) {
        valid_ = false;
        problem_.clear();
        if (feedback_) feedback_->hide();
        return;
    }
    Error err;
    if (gcs::parseServiceAccountJson(text, allowLoopback_, &err)) {
        valid_ = true;
        problem_.clear();
        if (feedback_) {
            Ui::role(feedback_, "success");
            feedback_->setText(fromFile_
                ? putgd::strings::settings::gcs_panel::service_account_key_file_loaded()
                : putgd::strings::settings::gcs_panel::service_account_json_ready_select());
            feedback_->show();
        }
    } else {
        valid_ = false;
        problem_ = err.message;
        if (feedback_) {
            Ui::role(feedback_, "error");
            feedback_->setText(problem_);
            feedback_->show();
        }
    }
}

QMap<QString, QString> GcsPanel::typedSecrets() const {
    const QString text = currentJson();
    if (text.isEmpty()) return {};
    return {{gcs::serviceAccountKey(), text}};
}

bool GcsPanel::hasTypedSecrets() const {
    return !currentJson().isEmpty();
}

void GcsPanel::setTypedSecrets(const QMap<QString, QString>& values) {
    const bool prev = loading_;
    loading_ = true;
    importedJson_.fill(QChar('\0'));
    importedJson_.clear();
    fromFile_ = false;
    const QString text = values.value(gcs::serviceAccountKey());
    if (jsonInput_) {
        const QSignalBlocker block(jsonInput_);
        jsonInput_->setText(text);
    }
    loading_ = prev;
    validateInput();
}

void GcsPanel::clearTypedSecrets() {
    const bool prev = loading_;
    loading_ = true;
    importedJson_.fill(QChar('\0'));
    importedJson_.clear();
    fromFile_ = false;
    valid_ = false;
    problem_.clear();
    if (jsonInput_) {
        const QSignalBlocker block(jsonInput_);
        jsonInput_->clear();
    }
    if (feedback_) {
        feedback_->clear();
        feedback_->hide();
    }
    loading_ = prev;
}

QJsonObject GcsPanel::state() const {
    return {{"hasKeyInput", hasTypedSecrets()},
            {"keyInputValid", valid_},
            {"keyFromFile", fromFile_},
            {"keyStored", stored_},
            {"keyStoredKnown", storedKnown_},
            {"keyProblem", problem_},
            {"keyChooser", keyChooser_ ? keyChooser_->state() : QJsonObject{}}};
}
}
