#include "CustomUploaderPanel.h"
#include "core/StringsList.h"
#include "FileDialog.h"
#include "PreferenceRows.h"
#include "Ui.h"
#include "storage/http/HttpCommon.h"
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include "putgd/strings/core.h"
#include "putgd/strings/settings.h"
namespace putgd {
using Ui::space;
using Ui::Space;
namespace {
QString titled(const QString& word) { return word.left(1).toUpper() + word.mid(1); }
// The text of a row list's controls, by its list key; never built from a noun.
enum class RowText { Add, NameLabel, ValueLabel, ValueOf, KeepSecret, Remove, RemoveNamed };
QString rowText(const QString& list, RowText what, const QString& name = {}) {
    if (list == u"headers") switch (what) {
        case RowText::Add: return putgd::strings::settings::custom_uploader_panel::header::add();
        case RowText::NameLabel: return putgd::strings::settings::custom_uploader_panel::header::name_label();
        case RowText::ValueLabel: return putgd::strings::settings::custom_uploader_panel::header::value_label();
        case RowText::ValueOf: return putgd::strings::settings::custom_uploader_panel::header::value_of(name);
        case RowText::KeepSecret: return putgd::strings::settings::custom_uploader_panel::header::keep_secret(name);
        case RowText::Remove: return putgd::strings::settings::custom_uploader_panel::header::remove();
        case RowText::RemoveNamed: return putgd::strings::settings::custom_uploader_panel::header::remove_named(name);
    }
    if (list == u"parameters") switch (what) {
        case RowText::Add: return putgd::strings::settings::custom_uploader_panel::parameter::add();
        case RowText::NameLabel: return putgd::strings::settings::custom_uploader_panel::parameter::name_label();
        case RowText::ValueLabel: return putgd::strings::settings::custom_uploader_panel::parameter::value_label();
        case RowText::ValueOf: return putgd::strings::settings::custom_uploader_panel::parameter::value_of(name);
        case RowText::KeepSecret: return putgd::strings::settings::custom_uploader_panel::parameter::keep_secret(name);
        case RowText::Remove: return putgd::strings::settings::custom_uploader_panel::parameter::remove();
        case RowText::RemoveNamed: return putgd::strings::settings::custom_uploader_panel::parameter::remove_named(name);
    }
    if (list == u"arguments") switch (what) {
        case RowText::Add: return putgd::strings::settings::custom_uploader_panel::field::add();
        case RowText::NameLabel: return putgd::strings::settings::custom_uploader_panel::field::name_label();
        case RowText::ValueLabel: return putgd::strings::settings::custom_uploader_panel::field::value_label();
        case RowText::ValueOf: return putgd::strings::settings::custom_uploader_panel::field::value_of(name);
        case RowText::KeepSecret: return putgd::strings::settings::custom_uploader_panel::field::keep_secret(name);
        case RowText::Remove: return putgd::strings::settings::custom_uploader_panel::field::remove();
        case RowText::RemoveNamed: return putgd::strings::settings::custom_uploader_panel::field::remove_named(name);
    }
    switch (what) {
        case RowText::Add: return putgd::strings::settings::custom_uploader_panel::secret_row::add();
        case RowText::NameLabel: return putgd::strings::settings::custom_uploader_panel::secret_row::name_label();
        case RowText::ValueLabel: return putgd::strings::settings::custom_uploader_panel::secret_row::value_label();
        case RowText::ValueOf: return putgd::strings::settings::custom_uploader_panel::secret_row::value_of(name);
        case RowText::KeepSecret: return putgd::strings::settings::custom_uploader_panel::secret_row::keep_secret(name);
        case RowText::Remove: return putgd::strings::settings::custom_uploader_panel::secret_row::remove();
        case RowText::RemoveNamed: return putgd::strings::settings::custom_uploader_panel::secret_row::remove_named(name);
    }
    return {};
}
// The row list's word in object names (uploaderHeaderName0, uploaderAddSecret): an identity, never shown.
QString objectNoun(const QString& list) {
    if (list == u"headers") return QStringLiteral("Header");
    if (list == u"parameters") return QStringLiteral("Parameter");
    if (list == u"arguments") return QStringLiteral("Field");
    return QStringLiteral("Secret");
}
const QString storedPlaceholder = putgd::strings::settings::custom_uploader_panel::stored();
// Leaving a multi-line field is its finished edit.
class FocusOut final : public QObject {
public:
    FocusOut(QWidget* watched, std::function<void()> done) : QObject(watched), done_(std::move(done)) { watched->installEventFilter(this); }
protected:
    bool eventFilter(QObject*, QEvent* event) override {
        if (event->type() == QEvent::FocusOut) done_();
        return false;
    }
private:
    std::function<void()> done_;
};
}

UploaderRows::UploaderRows(const QString& list, QWidget* parent, bool alwaysSecret) : QWidget(parent), list_(list), alwaysSecret_(alwaysSecret) {
    setObjectName("uploader" + titled(list));
    column_ = new QVBoxLayout(this);
    column_->setContentsMargins(0, 0, 0, 0);
    column_->setSpacing(space(Space::s));
    add_ = new QPushButton(rowText(list, RowText::Add), this);
    add_->setObjectName("uploaderAdd" + objectNoun(list));
    Ui::role(add_, "textAction");
    add_->setProperty("uiFlush", true);
    column_->addWidget(add_, 0, Qt::AlignLeft);
    connect(add_, &QPushButton::clicked, this, [this] { addRow({}, {}, true, true); });
}
void UploaderRows::addRow(const QString& name, const QString& value, bool secret, bool focus) {
    if (rows_.size() >= http::maximumRows) return;
    Row row;
    row.box = new QWidget(this);
    auto* line = new QHBoxLayout(row.box);
    line->setContentsMargins(0, 0, 0, 0);
    line->setSpacing(space(Space::s));
    row.name = new QLineEdit(name, row.box);
    row.name->setPlaceholderText(putgd::strings::settings::custom_uploader_panel::name());
    row.name->setMaxLength(http::maximumNameChars);
    row.value = new QLineEdit(value, row.box);
    row.value->setMaxLength(http::maximumValueChars);
    for (auto* field : {row.name, row.value}) field->setMinimumHeight(Ui::scaled(Ui::Metric::control));
    Ui::setMono(row.name);
    row.secret = new QCheckBox(putgd::strings::settings::custom_uploader_panel::secret_checkbox(), row.box);
    row.secret->setChecked(secret || alwaysSecret_);
    row.secret->setVisible(!alwaysSecret_);
    row.secret->setToolTip(putgd::strings::settings::custom_uploader_panel::keep_value_in_the_credential());
    auto* reveal = row.value->addAction(Ui::icon("eye"), QLineEdit::TrailingPosition);
    reveal->setCheckable(true);
    reveal->setObjectName("reveal");
    auto* remove = new QToolButton(row.box);
    remove->setIcon(Ui::icon("remove"));
    remove->setProperty("uiFlush", true);
    remove->setFixedSize(Ui::scaled(Ui::Metric::control), Ui::scaled(Ui::Metric::control));
    line->addWidget(row.name, 2);
    line->addWidget(row.value, 3);
    line->addWidget(row.secret);
    line->addWidget(remove);
    column_->insertWidget(int(rows_.size()), row.box);
    rows_.append(row);
    renumber();
    refreshRow(row);
    auto* box = row.box;
    const auto find = [this, box]() -> const Row* { for (const auto& r : std::as_const(rows_)) if (r.box == box) return &r; return nullptr; };
    connect(reveal, &QAction::toggled, this, [this, find] { if (const auto* r = find()) refreshRow(*r); });
    connect(row.name, &QLineEdit::editingFinished, this, [this, find] {
        if (const auto* r = find()) { refreshRow(*r); renumber(); }
        if (!loading_) { emit changed(); emit typedChanged(); }
    });
    connect(row.value, &QLineEdit::textEdited, this, [this, find] { if (const auto* r = find(); r && r->secret->isChecked() && !loading_) emit typedChanged(); });
    connect(row.value, &QLineEdit::editingFinished, this, [this, find] { if (const auto* r = find(); r && !r->secret->isChecked() && !loading_) emit changed(); });
    connect(row.secret, &QCheckBox::toggled, this, [this, find] {
        if (const auto* r = find()) refreshRow(*r);
        if (!loading_) { emit changed(); emit typedChanged(); }
    });
    connect(remove, &QToolButton::clicked, this, [this, box] {
        for (qsizetype i = 0; i < rows_.size(); ++i)
            if (rows_[i].box == box) {
                rows_[i].value->clear();
                rows_.removeAt(i);
                break;
            }
        box->deleteLater();
        renumber();
        emit changed();
        emit typedChanged();
    });
    if (focus) row.name->setFocus(Qt::OtherFocusReason);
}
void UploaderRows::refreshRow(const Row& row) {
    const bool secret = row.secret->isChecked();
    auto* reveal = row.value->findChild<QAction*>("reveal");
    if (reveal) reveal->setVisible(secret);
    row.value->setEchoMode(secret && !(reveal && reveal->isChecked()) ? QLineEdit::Password : QLineEdit::Normal);
    const auto key = http::secretKey(list_, row.name->text().trimmed());
    row.value->setPlaceholderText(!secret ? putgd::strings::settings::custom_uploader_panel::value() : stored_.contains(key) ? storedPlaceholder : storedKnown_ ? putgd::strings::settings::custom_uploader_panel::not_stored_yet() : putgd::strings::settings::custom_uploader_panel::secret_value());
}
void UploaderRows::renumber() {
    const auto noun = objectNoun(list_);
    for (qsizetype i = 0; i < rows_.size(); ++i) {
        const auto& row = rows_[i];
        const auto index = QString::number(i);
        const auto name = row.name->text().trimmed();
        row.name->setObjectName("uploader" + noun + "Name" + index);
        row.value->setObjectName("uploader" + noun + "Value" + index);
        row.secret->setObjectName("uploader" + noun + "Secret" + index);
        row.name->setAccessibleName(rowText(list_, RowText::NameLabel));
        row.value->setAccessibleName(name.isEmpty() ? rowText(list_, RowText::ValueLabel) : rowText(list_, RowText::ValueOf, name));
        row.secret->setAccessibleName(name.isEmpty() ? putgd::strings::settings::custom_uploader_panel::secret_checkbox() : rowText(list_, RowText::KeepSecret, name));
        if (auto* remove = row.box->findChild<QToolButton*>()) {
            remove->setObjectName("uploader" + noun + "Remove" + index);
            remove->setAccessibleName(name.isEmpty() ? rowText(list_, RowText::Remove) : rowText(list_, RowText::RemoveNamed, name));
            remove->setToolTip(remove->accessibleName());
        }
    }
    add_->setVisible(rows_.size() < http::maximumRows);
}
void UploaderRows::setRows(const QJsonArray& rows) {
    loading_ = true;
    for (const auto& row : rows_) { row.value->clear(); row.box->deleteLater(); }
    rows_.clear();
    for (const auto& value : rows) {
        const auto row = value.toObject();
        addRow(row["name"].toString(), row["secret"].toBool() ? QString() : row["value"].toString(), row["secret"].toBool());
    }
    renumber();
    loading_ = false;
}
QJsonArray UploaderRows::rows() const {
    QJsonArray out;
    for (const auto& row : rows_) {
        const auto name = row.name->text().trimmed();
        if (name.isEmpty()) continue;
        if (row.secret->isChecked()) out.append(QJsonObject{{"name", name}, {"secret", true}});
        else out.append(QJsonObject{{"name", name}, {"secret", false}, {"value", row.value->text()}});
    }
    return out;
}
QMap<QString, QString> UploaderRows::typed() const {
    QMap<QString, QString> out;
    for (const auto& row : rows_) {
        const auto name = row.name->text().trimmed();
        if (!name.isEmpty() && row.secret->isChecked() && !row.value->text().isEmpty()) out.insert(http::secretKey(list_, name), row.value->text());
    }
    return out;
}
void UploaderRows::setTyped(const QMap<QString, QString>& values) {
    for (const auto& row : rows_)
        if (row.secret->isChecked()) row.value->setText(values.value(http::secretKey(list_, row.name->text().trimmed())));
}
void UploaderRows::clearTyped() {
    for (const auto& row : rows_) if (row.secret->isChecked()) row.value->clear();
}
void UploaderRows::setStored(const QSet<QString>& keys, bool known) {
    stored_ = keys;
    storedKnown_ = known;
    for (const auto& row : rows_) refreshRow(row);
}
QJsonArray UploaderRows::state() const {
    QJsonArray out;
    for (const auto& row : rows_) {
        const auto name = row.name->text().trimmed();
        const bool secret = row.secret->isChecked();
        QJsonObject entry{{"name", name}, {"secret", secret}};
        if (secret) { entry["typed"] = !row.value->text().isEmpty(); entry["stored"] = stored_.contains(http::secretKey(list_, name)); }
        else entry["value"] = row.value->text();
        out.append(entry);
    }
    return out;
}
QLineEdit* UploaderRows::missingValue() const {
    for (const auto& row : rows_)
        if (row.secret->isChecked() && row.value->text().isEmpty() && !stored_.contains(http::secretKey(list_, row.name->text().trimmed()))) return row.value;
    return nullptr;
}

QString CustomUploaderPanel::provider() { return QString::fromLatin1(http::providerId); }
QJsonObject CustomUploaderPanel::defaultSettings() { return http::defaults(); }
CustomUploaderPanel::CustomUploaderPanel(QWidget* parent) : QWidget(parent) { setObjectName("customUploaderEditor"); }
QList<UploaderRows*> CustomUploaderPanel::lists() const { return {headers_, parameters_, arguments_, secrets_}; }
void CustomUploaderPanel::finished() {
    syncVisibility();
    if (!loading_) emit edited();
}
void CustomUploaderPanel::build(const RowBuilder& row) {
    if (built_) return;
    built_ = true;
    auto* page = new QVBoxLayout(this);
    page->setContentsMargins(0, 0, 0, 0);
    page->setSpacing(space(Space::xxl));
    requestForm_ = PreferenceRows::card(page, putgd::strings::settings::custom_uploader_panel::request(), putgd::strings::settings::custom_uploader_panel::the_request_put_gd_sends());
    requestForm_->parentWidget()->setObjectName("uploaderRequestSection");
    import_ = new QPushButton(putgd::strings::settings::custom_uploader_panel::import_sxcu(), this);
    import_->setObjectName("importSxcu");
    import_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    PreferenceRows::action(requestForm_, putgd::strings::settings::custom_uploader_panel::sharex_custom_uploader(), putgd::strings::settings::custom_uploader_panel::fills_form_from_a_sxcu(), import_);
    notice_ = new QLabel(this);
    notice_->setObjectName("uploaderNotice");
    notice_->setWordWrap(true);
    notice_->setTextFormat(Qt::PlainText);
    notice_->setProperty("uiStatus", true);
    Ui::role(notice_, "secondary");
    requestForm_->addRow(notice_);
    notice_->hide();
    connect(import_, &QPushButton::clicked, this, [this] { openImport(); });

    const auto line = [this](const char* name, const QString& placeholder = {}) {
        auto* field = new QLineEdit(this);
        field->setObjectName(name);
        field->setPlaceholderText(placeholder);
        connect(field, &QLineEdit::editingFinished, this, [this] { finished(); });
        return field;
    };
    method_ = Ui::choiceBox(this);
    method_->setObjectName("uploaderMethod");
    for (const auto* verb : {"POST", "PUT", "PATCH", "GET"}) method_->addItem(verb, verb);
    row(requestForm_, putgd::strings::settings::custom_uploader_panel::method(), method_, {});
    url_ = line("uploaderUrl", "https://example.com/api/upload");
    Ui::setMono(url_);
    row(requestForm_, putgd::strings::settings::custom_uploader_panel::request_url(), url_, putgd::strings::settings::custom_uploader_panel::request_url_hint(QStringLiteral("{filename}")));
    insecure_ = new QCheckBox(putgd::strings::settings::custom_uploader_panel::allow_plain_http_destination(), this);
    insecure_->setObjectName("uploaderAllowHttp");
    insecureRow_ = row(requestForm_, putgd::strings::settings::custom_uploader_panel::plain_http(), insecure_, putgd::strings::settings::custom_uploader_panel::plain_http_sends_files_their());
    body_ = Ui::choiceBox(this);
    body_->setObjectName("uploaderBody");
    for (const auto& [label, value] : QList<QPair<QString, QString>>{{putgd::strings::settings::custom_uploader_panel::form_data_multipart(), "multipart"}, {putgd::strings::settings::custom_uploader_panel::binary_the_file_itself(), "binary"}, {putgd::strings::settings::custom_uploader_panel::form_url_encoded(), "form"}, {"JSON", "json"}, {"XML", "xml"}, {putgd::strings::settings::custom_uploader_panel::no_body(), "none"}})
        body_->addItem(label, value);
    row(requestForm_, putgd::strings::settings::custom_uploader_panel::body(), body_, {});
    fileForm_ = line("uploaderFileFormName", "file");
    Ui::setMono(fileForm_);
    fileFormRow_ = row(requestForm_, putgd::strings::settings::custom_uploader_panel::file_form_name(), fileForm_, putgd::strings::settings::custom_uploader_panel::the_form_field_that_carries());
    headers_ = new UploaderRows("headers", this);
    row(requestForm_, putgd::strings::settings::custom_uploader_panel::headers(), headers_, putgd::strings::settings::custom_uploader_panel::values_are_kept_in_the());
    parameters_ = new UploaderRows("parameters", this);
    row(requestForm_, putgd::strings::settings::custom_uploader_panel::url_parameters(), parameters_, {});
    arguments_ = new UploaderRows("arguments", this);
    argumentsRow_ = row(requestForm_, putgd::strings::settings::custom_uploader_panel::form_fields(), arguments_, putgd::strings::settings::custom_uploader_panel::form_fields_hint(QStringLiteral("{filename}"), QStringLiteral("{input}")));
    secrets_ = new UploaderRows("secrets", this, true);
    row(requestForm_, putgd::strings::settings::custom_uploader_panel::other_secret_values(), secrets_, putgd::strings::settings::custom_uploader_panel::secrets_hint(QStringLiteral("{secret:secrets/name}")));
    auto* dataBox = new QWidget(this);
    dataBox->setObjectName("uploaderDataBox");
    auto* dataColumn = new QVBoxLayout(dataBox);
    dataColumn->setContentsMargins(0, 0, 0, 0);
    dataColumn->setSpacing(space(Space::s));
    data_ = new QPlainTextEdit(dataBox);
    data_->setObjectName("uploaderData");
    data_->setAccessibleName(putgd::strings::settings::custom_uploader_panel::body_text());
    data_->setTabChangesFocus(true);
    data_->setFixedHeight(Ui::scaled(96));
    Ui::setMono(data_);
    dataSecret_ = new QCheckBox(putgd::strings::settings::custom_uploader_panel::secret_checkbox(), dataBox);
    dataSecret_->setObjectName("uploaderDataSecret");
    dataSecret_->setAccessibleName(putgd::strings::settings::custom_uploader_panel::keep_the_body_text_secret());
    dataColumn->addWidget(data_);
    dataColumn->addWidget(dataSecret_);
    dataRow_ = row(requestForm_, putgd::strings::settings::custom_uploader_panel::body_text(), dataBox, putgd::strings::settings::custom_uploader_panel::body_text_hint(QStringLiteral("{input}"), QStringLiteral("{filename}")));
    new FocusOut(data_, [this] { if (!loading_ && !dataSecret_->isChecked()) finished(); });
    connect(data_, &QPlainTextEdit::textChanged, this, [this] { if (!loading_ && dataSecret_->isChecked()) emit secretsEdited(); });

    auto* accepts = new QWidget(this);
    accepts->setObjectName("uploaderAccepts");
    auto* acceptsLine = new QHBoxLayout(accepts);
    acceptsLine->setContentsMargins(0, 0, 0, 0);
    acceptsLine->setSpacing(space(Space::l));
    images_ = new QCheckBox(putgd::strings::settings::custom_uploader_panel::images(), accepts);
    text_ = new QCheckBox(putgd::strings::settings::custom_uploader_panel::text_label(), accepts);
    files_ = new QCheckBox(putgd::strings::settings::custom_uploader_panel::files(), accepts);
    images_->setObjectName("uploaderAcceptsImages");
    text_->setObjectName("uploaderAcceptsText");
    files_->setObjectName("uploaderAcceptsFiles");
    for (auto* check : {images_, text_, files_}) { acceptsLine->addWidget(check); connect(check, &QCheckBox::clicked, this, [this] { finished(); }); }
    acceptsLine->addStretch(1);
    row(requestForm_, putgd::strings::settings::custom_uploader_panel::uploads(), accepts, putgd::strings::settings::custom_uploader_panel::what_destination_takes_files_covers());
    const auto seconds = [this](const char* name, int maximum) {
        auto* spin = Ui::wheelSafe<QSpinBox>(this);
        spin->setObjectName(name);
        spin->setRange(1, maximum);
        spin->setSuffix(QLatin1Char(' ') + putgd::strings::settings::custom_uploader_panel::seconds_suffix());
        connect(spin, &QSpinBox::editingFinished, this, [this] { finished(); });
        return spin;
    };
    connectTimeout_ = seconds("uploaderConnectTimeout", 120);
    requestTimeout_ = seconds("uploaderRequestTimeout", 3600);
    row(requestForm_, putgd::strings::settings::custom_uploader_panel::connect_timeout(), connectTimeout_, {});
    row(requestForm_, putgd::strings::settings::custom_uploader_panel::request_timeout(), requestTimeout_, putgd::strings::settings::custom_uploader_panel::how_one_upload_can_take());

    responseForm_ = PreferenceRows::card(page, putgd::strings::settings::custom_uploader_panel::response(),
        putgd::strings::settings::custom_uploader_panel::response_hint(QStringLiteral("{json:path}"), QStringLiteral("{xml:xpath}"),
            QStringLiteral("{regex:pattern|group}"), QStringLiteral("{header:name}"), QStringLiteral("{response}"), QStringLiteral("{responseurl}")));
    responseForm_->parentWidget()->setObjectName("uploaderResponseSection");
    responseUrl_ = line("uploaderResponseUrl", "{json:files[0].url}");
    row(responseForm_, putgd::strings::settings::custom_uploader_panel::url(), responseUrl_, putgd::strings::settings::custom_uploader_panel::the_link_to_the_upload());
    thumbnailUrl_ = line("uploaderThumbnailUrl");
    row(responseForm_, putgd::strings::settings::custom_uploader_panel::thumbnail_url(), thumbnailUrl_, putgd::strings::settings::custom_uploader_panel::optional());
    deletionUrl_ = line("uploaderDeletionUrl");
    row(responseForm_, putgd::strings::settings::custom_uploader_panel::deletion_url(), deletionUrl_, putgd::strings::settings::custom_uploader_panel::optional_without_one_an_upload());
    errorMessage_ = line("uploaderErrorMessage");
    row(responseForm_, putgd::strings::settings::custom_uploader_panel::error_message(), errorMessage_, putgd::strings::settings::custom_uploader_panel::optional_shown_when_the_server());
    for (auto* field : {responseUrl_, thumbnailUrl_, deletionUrl_, errorMessage_}) Ui::setMono(field);

    connect(method_, &QComboBox::activated, this, [this] {
        // A GET carries no body.
        if (method_->currentData() == "GET") body_->setCurrentIndex(body_->findData("none"));
        finished();
    });
    connect(body_, &QComboBox::activated, this, [this] {
        if (body_->currentData() != "none" && method_->currentData() == "GET") method_->setCurrentIndex(method_->findData("POST"));
        finished();
    });
    connect(insecure_, &QCheckBox::clicked, this, [this] { finished(); });
    connect(url_, &QLineEdit::textChanged, this, [this] { syncVisibility(); });
    connect(dataSecret_, &QCheckBox::toggled, this, [this](bool secret) {
        if (loading_) return;
        // The text moves with the switch: into the credential store's typed value, or back into settings.
        if (secret) dataTyped_.clear();
        else if (data_->toPlainText().isEmpty() && !dataTyped_.isEmpty()) { const QSignalBlocker block(data_); data_->setPlainText(dataTyped_); dataTyped_.clear(); }
        syncVisibility();
        emit edited();
        emit secretsEdited();
    });
    for (auto* list : lists()) {
        connect(list, &UploaderRows::changed, this, [this] { finished(); });
        connect(list, &UploaderRows::typedChanged, this, [this] { if (!loading_) emit secretsEdited(); });
    }
    setSettings(http::defaults());
}
void CustomUploaderPanel::syncVisibility() {
    if (!built_) return;
    const auto body = body_->currentData().toString();
    requestForm_->setRowVisible(fileFormRow_, body == "multipart");
    requestForm_->setRowVisible(argumentsRow_, body == "multipart" || body == "form");
    requestForm_->setRowVisible(dataRow_, body == "json" || body == "xml");
    const QUrl url(url_->text().trimmed());
    requestForm_->setRowVisible(insecureRow_, insecure_->isChecked() || (url.scheme() == "http" && !http::loopbackHost(url.host())));
    // A body kept secret cannot be masked like a one-line field; say so to whatever reads this form.
    data_->setProperty("putgdSensitive", dataSecret_->isChecked());
    data_->setPlaceholderText(!dataSecret_->isChecked() ? QString() : !dataTyped_.isEmpty() ? putgd::strings::settings::custom_uploader_panel::imported_not_stored_yet()
                                                        : dataStored_ ? storedPlaceholder : putgd::strings::settings::custom_uploader_panel::type_the_body_text_then());
}
void CustomUploaderPanel::setSettings(const QJsonObject& s) {
    if (!built_) return;
    loading_ = true;
    method_->setCurrentIndex(qMax(0, method_->findData(s["requestMethod"].toString("POST"))));
    url_->setText(s["requestUrl"].toString());
    insecure_->setChecked(s["allowInsecureHttp"].toBool());
    body_->setCurrentIndex(qMax(0, body_->findData(s["body"].toString("multipart"))));
    fileForm_->setText(s["fileFormName"].toString());
    headers_->setRows(s["headers"].toArray());
    parameters_->setRows(s["parameters"].toArray());
    arguments_->setRows(s["arguments"].toArray());
    secrets_->setRows(s["secrets"].toArray());
    dataSecret_->setChecked(s["dataSecret"].toBool());
    data_->setPlainText(s["dataSecret"].toBool() ? QString() : s["data"].toString());
    dataTyped_.clear();
    const auto accepts = s["accepts"].toArray();
    images_->setChecked(accepts.contains("image"));
    text_->setChecked(accepts.contains("text"));
    files_->setChecked(accepts.contains("file"));
    // The form shows whole seconds. A finer saved value is kept until its field is changed.
    loadedConnectMs_ = s["connectTimeoutMs"].toInt(10000);
    loadedRequestMs_ = s["requestTimeoutMs"].toInt(600000);
    connectTimeout_->setValue(qMax(1, loadedConnectMs_ / 1000));
    requestTimeout_->setValue(qMax(1, loadedRequestMs_ / 1000));
    responseUrl_->setText(s["responseUrl"].toString());
    thumbnailUrl_->setText(s["thumbnailUrl"].toString());
    deletionUrl_->setText(s["deletionUrl"].toString());
    errorMessage_->setText(s["errorMessage"].toString());
    loading_ = false;
    showProblem({}, {});
    syncVisibility();
}
QJsonObject CustomUploaderPanel::settings() const {
    auto s = http::defaults();
    if (!built_) return s;
    s["requestMethod"] = method_->currentData().toString();
    s["requestUrl"] = url_->text().trimmed();
    s["allowInsecureHttp"] = insecure_->isChecked();
    s["body"] = body_->currentData().toString();
    s["fileFormName"] = fileForm_->text();
    s["headers"] = headers_->rows();
    s["parameters"] = parameters_->rows();
    s["arguments"] = arguments_->rows();
    s["secrets"] = secrets_->rows();
    s["dataSecret"] = dataSecret_->isChecked();
    s["data"] = dataSecret_->isChecked() ? QString() : data_->toPlainText();
    QJsonArray accepts;
    if (images_->isChecked()) accepts.append("image");
    if (text_->isChecked()) accepts.append("text");
    if (files_->isChecked()) accepts.append("file");
    s["accepts"] = accepts;
    s["connectTimeoutMs"] = connectTimeout_->value() == qMax(1, loadedConnectMs_ / 1000) ? loadedConnectMs_ : connectTimeout_->value() * 1000;
    s["requestTimeoutMs"] = requestTimeout_->value() == qMax(1, loadedRequestMs_ / 1000) ? loadedRequestMs_ : requestTimeout_->value() * 1000;
    s["responseUrl"] = responseUrl_->text().trimmed();
    s["thumbnailUrl"] = thumbnailUrl_->text().trimmed();
    s["deletionUrl"] = deletionUrl_->text().trimmed();
    s["errorMessage"] = errorMessage_->text().trimmed();
    return s;
}
QMap<QString, QString> CustomUploaderPanel::typedSecrets() const {
    QMap<QString, QString> out;
    if (!built_) return out;
    for (auto* list : lists()) out.insert(list->typed());
    if (dataSecret_->isChecked()) {
        const auto text = data_->toPlainText().isEmpty() ? dataTyped_ : data_->toPlainText();
        if (!text.isEmpty()) out.insert(http::dataSecretKey(), text);
    }
    return out;
}
void CustomUploaderPanel::setTypedSecrets(const QMap<QString, QString>& values) {
    if (!built_) return;
    loading_ = true;
    for (auto* list : lists()) list->setTyped(values);
    if (dataSecret_->isChecked()) { data_->clear(); dataTyped_ = values.value(http::dataSecretKey()); }
    loading_ = false;
    syncVisibility();
}
void CustomUploaderPanel::clearTypedSecrets() {
    if (!built_) return;
    loading_ = true;
    for (auto* list : lists()) list->clearTyped();
    if (dataSecret_->isChecked()) data_->clear();
    dataTyped_.fill(QChar('\0'));
    dataTyped_.clear();
    loading_ = false;
    syncVisibility();
}
void CustomUploaderPanel::setStored(const QStringList& keys, bool known) {
    if (!built_) return;
    const QSet<QString> set(keys.cbegin(), keys.cend());
    storedKnown_ = known;
    dataStored_ = set.contains(http::dataSecretKey());
    for (auto* list : lists()) list->setStored(set, known);
    syncVisibility();
}
QWidget* CustomUploaderPanel::credentialField() const {
    if (!built_) return nullptr;
    for (auto* list : lists()) if (auto* field = list->missingValue(); field && field->isVisibleTo(this)) return field;
    if (dataSecret_->isChecked() && !dataStored_ && data_->isVisibleTo(this) && data_->toPlainText().isEmpty()) return data_;
    return nullptr;
}
QStringList CustomUploaderPanel::missingSecrets() const {
    QStringList out;
    const auto typed = typedSecrets();
    QSet<QString> stored;
    for (auto* list : lists())
        for (const auto& value : list->state()) if (value.toObject()["stored"].toBool()) stored.insert(http::secretKey(list->objectName().mid(8).toLower(), value.toObject()["name"].toString()));
    if (dataStored_) stored.insert(http::dataSecretKey());
    for (const auto& key : http::secretKeys(settings())) if (!typed.contains(key) && !stored.contains(key)) out.append(http::secretLabel(key));
    return out;
}
Error CustomUploaderPanel::importBytes(const QByteArray& bytes) {
    auto result = http::importSxcu(bytes);
    if (result.error) { setNotice({}); return result.error; }
    // This destination's own switch stays on: a person who allowed plain HTTP for it has
    // already made that choice, and the imported address is shown beside it.
    const bool plainHttpAllowed = insecure_->isChecked();
    setSettings(result.settings);
    if (plainHttpAllowed) { insecure_->setChecked(true); syncVisibility(); }
    setTypedSecrets(result.secrets);
    QStringList held;
    for (auto it = result.secrets.cbegin(); it != result.secrets.cend(); ++it) held.append(http::secretLabel(it.key()));
    // The notice never repeats the file's Name: it says what happened, not what was read.
    QString text = putgd::strings::settings::custom_uploader_panel::imported_uploader();
    if (!held.isEmpty())
        text += QLatin1Char(' ') + putgd::strings::settings::custom_uploader_panel::secrets_held(held.size(), putgd::strings::list(held, putgd::strings::Conjunction::None));
    for (qsizetype i = 0; i < result.notes.size(); ++i)
        text += QLatin1Char(' ') + (plainHttpAllowed && i == result.plainHttpNote
            ? putgd::strings::settings::custom_uploader_panel::destination_sends_files_credentials_over() : result.notes[i]);
    setNotice(text, true);
    emit edited();
    emit secretsEdited();
    emit imported(result.name);
    return {};
}
Error CustomUploaderPanel::importFile(const QString& path) {
    const QFileInfo info(path);
    QFile file(path);
    if (!info.isFile() || info.size() > http::maximumSxcuBytes || !file.open(QIODevice::ReadOnly))
        return {"sxcu_unreadable", putgd::strings::settings::custom_uploader_panel::couldnt_read_the_sxcu_file(), {}};
    auto bytes = file.read(http::maximumSxcuBytes + 1);
    const auto error = importBytes(bytes);
    bytes.fill('\0');
    return error;
}
void CustomUploaderPanel::openImport() {
    if (findChild<QDialog*>("importSxcuDialog")) return;
    auto* dialog = new QDialog(this);
    dialog->setObjectName("importSxcuDialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(putgd::strings::core::window::title(putgd::strings::settings::custom_uploader_panel::import_a_sharex_custom_uploader()));
    dialog->setModal(true);
    Ui::frameDialog(dialog);
    dialog->setMinimumWidth(Ui::scaled(520));
    auto* root = new QVBoxLayout(dialog);
    root->setContentsMargins(space(Space::xl), space(Space::xl), space(Space::xl), space(Space::l));
    root->setSpacing(space(Space::m));
    auto* heading = Ui::label(putgd::strings::settings::custom_uploader_panel::import_sxcu_title(), "sectionTitle", dialog);
    root->addWidget(heading);
    auto* intro = Ui::label(putgd::strings::settings::custom_uploader_panel::choose_the_sxcu_file_your(), "muted", dialog);
    intro->setWordWrap(true);
    root->addWidget(intro);
    auto* text = new QPlainTextEdit(dialog);
    text->setObjectName("sxcuText");
    text->setAccessibleName(putgd::strings::settings::custom_uploader_panel::contents_of_the_sxcu_file());
    text->setPlaceholderText(putgd::strings::settings::custom_uploader_panel::paste_the_contents_of_a());
    text->setTabChangesFocus(true);
    text->setMinimumHeight(Ui::scaled(160));
    Ui::setMono(text);
    root->addWidget(text, 1);
    auto* problem = new QLabel(dialog);
    problem->setObjectName("sxcuProblem");
    problem->setWordWrap(true);
    problem->setTextFormat(Qt::PlainText);
    Ui::role(problem, "error");
    problem->hide();
    root->addWidget(problem);
    auto* buttons = new QHBoxLayout;
    buttons->setSpacing(space(Space::s));
    auto* choose = new QPushButton(putgd::strings::settings::custom_uploader_panel::choose_file(), dialog);
    choose->setObjectName("chooseSxcuFile");
    auto* cancel = new QPushButton(putgd::strings::settings::custom_uploader_panel::cancel(), dialog);
    cancel->setObjectName("cancelSxcuImport");
    auto* accept = new QPushButton(putgd::strings::settings::custom_uploader_panel::import(), dialog);
    accept->setObjectName("acceptSxcuImport");
    Ui::role(accept, "primary");
    accept->setDefault(true);
    accept->setEnabled(false);
    buttons->addWidget(choose);
    buttons->addStretch(1);
    buttons->addWidget(cancel);
    buttons->addWidget(accept);
    root->addLayout(buttons);
    const auto fail = [problem](const Error& error) { Ui::feedback(problem, error.message, true); problem->show(); };
    connect(text, &QPlainTextEdit::textChanged, dialog, [text, accept] { accept->setEnabled(!text->toPlainText().trimmed().isEmpty()); });
    connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
    connect(accept, &QPushButton::clicked, dialog, [this, dialog, text, fail] {
        if (const auto error = importBytes(text->toPlainText().toUtf8())) { fail(error); return; }
        text->clear();
        dialog->accept();
    });
    auto* chooser = new FileDialog(dialog);
    connect(choose, &QPushButton::clicked, dialog, [this, dialog, chooser, fail] {
        chooser->open({FileDialog::Mode::Open, putgd::strings::core::window::title(putgd::strings::settings::custom_uploader_panel::choose_a_sharex_custom_uploader()), {}, {}, {{putgd::strings::settings::custom_uploader_panel::sharex_custom_uploader(), {"*.sxcu", "*.json"}}, {putgd::strings::settings::custom_uploader_panel::all_files(), {"*"}}}},
                      [this, dialog, fail](const FileDialog::Result& result) {
                          if (result.failed()) { fail({"file_dialog_failed", result.error, {}}); return; }
                          if (!result.chosen()) return;
                          // The file is read here and never shown: its token goes straight to the masked fields.
                          if (const auto error = importFile(result.path)) { fail(error); return; }
                          dialog->accept();
                      });
    });
    dialog->open();
    text->setFocus(Qt::OtherFocusReason);
}
void CustomUploaderPanel::showProblem(const QString& field, const QString& message) {
    if (!built_) return;
    const QHash<QString, QWidget*> fields{{"requestUrl", url_}, {"requestMethod", method_}, {"body", body_}, {"fileFormName", fileForm_}, {"headers", headers_}, {"parameters", parameters_},
                                          {"arguments", arguments_}, {"secrets", secrets_}, {"data", findChild<QWidget*>("uploaderDataBox")}, {"accepts", findChild<QWidget*>("uploaderAccepts")},
                                          {"responseUrl", responseUrl_}, {"thumbnailUrl", thumbnailUrl_}, {"deletionUrl", deletionUrl_}, {"errorMessage", errorMessage_},
                                          {"requestTimeoutMs", requestTimeout_}};
    auto* target = fields.value(field, url_);
    for (auto* control : fields) {
        auto* label = control ? findChild<QLabel*>(control->objectName() + "Error") : nullptr;
        if (!label) continue;
        const bool here = control == target && !message.isEmpty();
        label->setText(here ? message : QString());
        label->setVisible(here);
        control->setProperty("invalid", here);
    }
    // An http:// address can only be fixed with the switch beside it.
    if (field == "requestUrl" && !message.isEmpty()) syncVisibility();
}
void CustomUploaderPanel::setNotice(const QString& text, bool success) {
    if (!notice_) return;
    if (success) Ui::success(notice_, text);
    else Ui::feedback(notice_, text);
    notice_->setVisible(!text.isEmpty());
}
QJsonObject CustomUploaderPanel::state() const {
    if (!built_) return {};
    auto s = settings();
    QJsonObject out{{"requestMethod", s["requestMethod"]}, {"requestUrl", s["requestUrl"]}, {"allowInsecureHttp", s["allowInsecureHttp"]}, {"body", s["body"]},
                    {"fileFormName", s["fileFormName"]}, {"accepts", s["accepts"]}, {"responseUrl", s["responseUrl"]}, {"thumbnailUrl", s["thumbnailUrl"]},
                    {"deletionUrl", s["deletionUrl"]}, {"errorMessage", s["errorMessage"]}, {"headers", headers_->state()}, {"parameters", parameters_->state()},
                    {"arguments", arguments_->state()}, {"secrets", secrets_->state()}, {"dataSecret", s["dataSecret"]}, {"notice", notice_->isVisible() ? notice_->text() : QString()},
                    {"importOpen", findChild<QDialog*>("importSxcuDialog") != nullptr}};
    QJsonArray typed, missing;
    const auto values = typedSecrets();
    for (auto it = values.cbegin(); it != values.cend(); ++it) typed.append(http::secretLabel(it.key()));
    for (const auto& label : missingSecrets()) missing.append(label);
    out["typedSecrets"] = typed;
    out["missingSecrets"] = missing;
    return out;
}
}
