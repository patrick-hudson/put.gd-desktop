#include "OtherUploadsCard.h"
#include "putgd/strings/history.h"
#include "PreferenceRows.h"
#include "Ui.h"
#include "core/ImageTypes.h"
#include <QComboBox>
#include <QFormLayout>
#include <QJsonArray>
#include <QLabel>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <algorithm>

namespace putgd {
namespace {

const QString addChoice = QStringLiteral("\x01add");
}
OtherUploadsCard::OtherUploadsCard(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("otherUploadsCard"));
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    hide();
}

bool OtherUploadsCard::takesOnlySomeTypes(const QJsonObject& profile) {
    const auto provider = profile.value("provider").toString();
    if (provider == QLatin1String("imgur")) return true;
    if (provider != QLatin1String("custom-http")) return false;
    const auto accepts = profile.value("settings").toObject().value("accepts").toArray();
    return accepts.size() == 1 && accepts.first().toString() == QLatin1String("image");
}
bool OtherUploadsCard::eligible(const QJsonObject& host, const QJsonObject& other) {
    const auto id = other.value("id").toString();
    return !id.isEmpty() && id != host.value("id").toString() && !takesOnlySomeTypes(other) && !other.contains("otherUploads");
}

void OtherUploadsCard::build(const RowBuilder& row) {
    if (form_) return;
    auto* page = new QVBoxLayout(this);
    page->setContentsMargins(0, 0, 0, 0);
    page->setSpacing(0);
    form_ = PreferenceRows::card(page, putgd::strings::history::other_uploads::title());
    form_->parentWidget()->setObjectName(QStringLiteral("otherUploadsSection"));
    picker_ = Ui::choiceBox(this);
    picker_->setObjectName(QStringLiteral("otherUploads"));
    picker_->setAccessibleName(putgd::strings::history::other_uploads::picker_name());
    auto* field = row(form_, putgd::strings::history::other_uploads::go_to(), picker_, {});
    // After the row: Settings names a field by its row label, and this one is read out of context.
    picker_->setAccessibleName(putgd::strings::history::other_uploads::picker_name());
    line_ = new QLabel(field);
    line_->setObjectName(QStringLiteral("otherUploadsLine"));
    line_->setWordWrap(true);
    line_->setTextFormat(Qt::PlainText);
    Ui::role(line_, "muted");
    if (auto* rowLayout = field->layout()) rowLayout->addWidget(line_);
    connect(picker_, &QComboBox::activated, this, [this] {
        const auto id = picker_->currentData().toString();
        if (id == addChoice) {
            // The picker keeps showing the saved choice; the new destination is linked once it is saved.
            sync();
            emit addRequested();
            return;
        }
        choose(id);
    });
    sync();
}

void OtherUploadsCard::setChoices(const QString& hostLabel, const QStringList& acceptedTypes, const QList<Choice>& choices, const QString& current) {
    hostLabel_ = hostLabel;
    accepted_ = acceptedTypes;
    choices_ = choices;
    current_ = std::any_of(choices.cbegin(), choices.cend(), [&](const Choice& c) { return c.id == current; }) ? current : QString();
    sync();
}

bool OtherUploadsCard::choose(const QString& id) {
    if (!id.isEmpty() && !std::any_of(choices_.cbegin(), choices_.cend(), [&](const Choice& c) { return c.id == id; })) { sync(); return false; }
    if (id == current_) { sync(); return true; }
    current_ = id;
    sync();
    emit chosen(id);
    return true;
}

// "Imgur takes PNG, JPEG and GIF files only." or, when every image type put.gd knows is taken,
// "<Name> takes images only."
// Decided from the types themselves, never from the phrase's words.
QString OtherUploadsCard::takes() const {
    const auto known = destinationrules::imageTypes();
    const bool everyImage = std::all_of(known.cbegin(), known.cend(), [&](const QString& type) { return accepted_.contains(type, Qt::CaseInsensitive); });
    return everyImage ? strings::history::other_uploads::takes_images(hostLabel_) : strings::history::other_uploads::takes_types(hostLabel_, destinationrules::typePhrase(accepted_));
}

QString OtherUploadsCard::line() const {
    const Choice* linked = nullptr;
    for (const auto& c : choices_) if (!current_.isEmpty() && c.id == current_) linked = &c;
    if (!linked)
        return takes() + ' ' + strings::history::other_uploads::unlinked();
    // The recording formats the host refuses, named in the "such as" clause.
    QStringList examples;
    if (!accepted_.contains(QStringLiteral("webp"), Qt::CaseInsensitive)) examples.append(strings::history::other_uploads::example_webp());
    if (!accepted_.contains(QStringLiteral("mp4"), Qt::CaseInsensitive) && !accepted_.contains(QStringLiteral("webm"), Qt::CaseInsensitive)) examples.append(strings::history::other_uploads::example_video());
    const auto goesTo = examples.isEmpty() ? strings::history::other_uploads::goes_to(hostLabel_, linked->label)
                      : strings::history::other_uploads::goes_to_such_as(hostLabel_, examples.size() > 1 ? strings::history::list::or_pair(examples[0], examples[1]) : examples[0], linked->label);
    const auto also = linked->encryptedLinks && linked->albums ? strings::history::other_uploads::also_both()
                    : !linked->encryptedLinks && !linked->albums ? strings::history::other_uploads::also_neither()
                    : linked->encryptedLinks ? strings::history::other_uploads::also_encrypted()
                    : strings::history::other_uploads::also_albums();
    return QStringList{goesTo, also, strings::history::other_uploads::limits(linked->label, hostLabel_)}.join(' ');
}

void OtherUploadsCard::sync() {
    if (!picker_) return;
    {
        const QSignalBlocker block(picker_);
        picker_->clear();
        picker_->addItem(noneLabel(), QString());
        for (const auto& c : std::as_const(choices_)) picker_->addItem(c.label, c.id);
        picker_->insertSeparator(picker_->count());
        picker_->addItem(addChoiceLabel(), addChoice);
        picker_->setCurrentIndex(qMax(0, picker_->findData(current_)));
    }
    line_->setText(line());
}

QJsonObject OtherUploadsCard::state() const {
    QJsonArray choices;
    for (const auto& c : choices_) choices.append(QJsonObject{{"profileId", c.id}, {"label", c.label}, {"encryptedLinks", c.encryptedLinks}, {"albums", c.albums}});
    QJsonObject out{{"shown", !isHidden()}, {"choices", choices}, {"line", line()}, {"noneChoice", noneLabel()}, {"addChoice", addChoiceLabel()}};
    out["otherUploads"] = current_.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(current_);
    return out;
}
}
