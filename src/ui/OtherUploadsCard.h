#pragma once
#include <QJsonObject>
#include <QList>
#include "putgd/strings/history.h"
#include <QStringList>
#include <QWidget>
#include <functional>
class QComboBox;
class QFormLayout;
class QLabel;
namespace putgd {
// "Other uploads" (profiles[].otherUploads): for a destination that takes only some types of file
// (an image host: Imgur, or a custom uploader set to take Images only), where everything else goes.
// One card, on whichever destination page needs it: Settings moves it into Imgur's panel or under
// the custom uploader's form. Its Go to row offers Don't upload (the default), each other saved
// destination that takes every type and sends nothing elsewhere itself, and Add destination…,
// which starts the add flow. Nothing is ever linked without the user choosing it here.
// Words: the council spec of 2026-12-08, "Setting (Destinations → Imgur)".
class OtherUploadsCard final : public QWidget {
    Q_OBJECT
public:
    using RowBuilder = std::function<QWidget*(QFormLayout*, const QString&, QWidget*, const QString&)>;
    // A destination Go to can name, and what it can make of the uploads it would take.
    struct Choice { QString id, label; bool encryptedLinks = true, albums = true; };
    explicit OtherUploadsCard(QWidget* parent = nullptr);
    void build(const RowBuilder& row);
    // Whether a destination takes only some types, as its provider reports acceptedTypes: Imgur
    // always, a custom uploader when it takes Images only (HttpProvider::capabilities).
    static bool takesOnlySomeTypes(const QJsonObject& profile);
    // Whether `other` may take `host`'s other uploads: another destination that takes every type
    // and doesn't send its own uploads elsewhere (Settings::validate).
    static bool eligible(const QJsonObject& host, const QJsonObject& other);
    // The host's label and acceptedTypes (named with destinationrules::typePhrase, so the card and the
    // resident's notices say the same), the eligible destinations in order, and the current link
    // (empty for Don't upload). A link that is no longer eligible shows as Don't upload.
    void setChoices(const QString& hostLabel, const QStringList& acceptedTypes, const QList<Choice>& choices, const QString& current);
    QString current() const { return current_; }
    // As a user picks it (ui.imgurDestination setOtherUploads too): false for an id not offered.
    bool choose(const QString& id);
    QString line() const;
    QJsonObject state() const;
    QComboBox* picker() const { return picker_; }
    static QString noneLabel() { return strings::history::other_uploads::none(); }
    static QString addChoiceLabel() { return strings::history::other_uploads::add_choice(); }
signals:
    void chosen(const QString& id);
    void addRequested();
private:
    void sync();
    QString takes() const;
    QString hostLabel_, current_;
    QStringList accepted_;
    QList<Choice> choices_;
    QComboBox* picker_ = nullptr;
    QLabel* line_ = nullptr;
    QFormLayout* form_ = nullptr;
};
}
