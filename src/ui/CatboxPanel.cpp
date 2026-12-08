#include "CatboxPanel.h"
#include "PreferenceRows.h"
#include "Ui.h"
#include "storage/catbox/CatboxCommon.h"
#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QPainter>
#include <QSignalBlocker>
#include <QStyle>
#include <QStyleOptionButton>
#include <QVBoxLayout>

namespace putgd {
using Ui::Space;
using Ui::space;
namespace {
// A choice row's radio, drawn as Settings' own (SettingsWindow's PreferenceRadio): just the
// circle, one control tall. The row's title and explanation are labels beside it, so a plain
// radio's text would only push the row taller.
class ChoiceRadio final : public QRadioButton {
public:
    using QRadioButton::QRadioButton;
    QSize sizeHint() const override { return QSize(Ui::scaled(24), Ui::scaled(Ui::Metric::control)); }
    QSize minimumSizeHint() const override { return sizeHint(); }
protected:
    void paintEvent(QPaintEvent*) override {
        QStyleOptionButton option;
        initStyleOption(&option);
        option.text.clear();
        option.rect = QRect(contentsRect().topLeft(), QSize(width(), Ui::scaled(18)));
        QPainter painter(this);
        style()->drawControl(QStyle::CE_RadioButton, &option, &painter, this);
    }
    bool hitButton(const QPoint& point) const override { return rect().contains(point); }
};
}

bool CatboxPanel::handles(const QString& provider) { return catbox::isCatboxFamily(provider); }
QJsonObject CatboxPanel::defaultSettings(const QString& provider) { return catbox::defaults(provider); }

CatboxPanel::CatboxPanel(QWidget* parent) : QWidget(parent), provider_(catbox::catboxId) {
    setObjectName(QStringLiteral("catboxDestinationEditor"));
    // Its cards keep their natural height: a short form never stretches its rows to fill the page.
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    hide();
}
CatboxPanel::~CatboxPanel() = default;

void CatboxPanel::build(const RowBuilder& row, const RowBuilder& credentialRow) {
    if (built_) return;
    built_ = true;
    auto* page = new QVBoxLayout(this);
    page->setContentsMargins(0, 0, 0, 0);
    page->setSpacing(space(Space::xxl));

    // What the host does with files comes first, before any choice: these are public hosts
    // the user doesn't control, offered beside their own storage, never instead of it.
    disclosure_ = new Ui::Banner(Ui::Banner::Tone::Info, {}, this);
    disclosure_->setObjectName(QStringLiteral("catboxDisclosure"));
    disclosure_->textLabel()->setObjectName(QStringLiteral("catboxDisclosureText"));
    page->addWidget(disclosure_);

    // Catbox: anonymous, or tied to the user's account by its userhash.
    uploadsForm_ = PreferenceRows::card(page, QStringLiteral("Uploads"));
    uploadsForm_->parentWidget()->setObjectName(QStringLiteral("catboxUploadsSection"));
    anonymous_ = new ChoiceRadio(QStringLiteral("Anonymous"), this);
    anonymous_->setObjectName(QStringLiteral("catboxAnonymous"));
    userhash_ = new ChoiceRadio(QStringLiteral("With your Catbox userhash"), this);
    userhash_->setObjectName(QStringLiteral("catboxUseUserhash"));
    uploadsForm_->addRow(PreferenceRows::radio(anonymous_,
        QStringLiteral("No account. Catbox keeps files until 2 years without views, and put.gd can't delete them."), {}));
    uploadsForm_->addRow(PreferenceRows::radio(userhash_,
        QStringLiteral("Files are tied to your Catbox account and kept permanently. Delete them from History. Enter your userhash under Credentials."), {}));
    connect(anonymous_, &QRadioButton::clicked, this, [this] { if (!loading_) setUploadMode(false); });
    connect(userhash_, &QRadioButton::clicked, this, [this] { if (!loading_) setUploadMode(true); });

    // Litterbox: how long each file stays.
    expiryForm_ = PreferenceRows::card(page, QStringLiteral("Expiry"));
    expiryForm_->parentWidget()->setObjectName(QStringLiteral("litterboxExpirySection"));
    expiry_ = Ui::choiceBox(this);
    expiry_->setObjectName(QStringLiteral("litterboxExpiry"));
    for (const auto& value : catbox::expiries()) expiry_->addItem(catbox::expiryLabel(value), value);
    expiry_->setAccessibleName(QStringLiteral("Delete after"));
    row(expiryForm_, QStringLiteral("Delete after"), expiry_,
        QStringLiteral("Litterbox deletes each upload this long after it arrives. Files can't be deleted sooner, and links stop working then."));
    connect(expiry_, &QComboBox::activated, this, [this] {
        if (loading_) return;
        settings_["expiry"] = expiry_->currentData().toString();
        sync();
        emit edited(QStringLiteral("expiry"));
    });

    // Credentials row: the userhash, masked, with Clear for a stored one.
    auto* box = new QWidget(this);
    box->setObjectName(QStringLiteral("catboxUserhashBox"));
    auto* line = new QHBoxLayout(box);
    line->setContentsMargins(0, 0, 0, 0);
    line->setSpacing(space(Space::s));
    userhashInput_ = new QLineEdit(box);
    userhashInput_->setObjectName(QStringLiteral("catboxUserhash"));
    userhashInput_->setEchoMode(QLineEdit::Password);
    userhashInput_->setPlaceholderText(QStringLiteral("Paste your userhash"));
    userhashInput_->setAccessibleName(QStringLiteral("Catbox userhash"));
    line->addWidget(userhashInput_, 1);
    clearUserhash_ = new QPushButton(QStringLiteral("Clear"), box);
    clearUserhash_->setObjectName(QStringLiteral("catboxClearUserhash"));
    clearUserhash_->setAccessibleName(QStringLiteral("Clear stored userhash"));
    clearUserhash_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    line->addWidget(clearUserhash_);
    auto* credential = credentialRow(nullptr, QStringLiteral("Userhash"), box,
        QStringLiteral("From your Catbox account page. Kept in your keychain or for this session only, never in settings."));
    credentialRows_.append(credential);
    feedback_ = new QLabel(credential);
    feedback_->setObjectName(QStringLiteral("catboxUserhashFeedback"));
    feedback_->setWordWrap(true);
    feedback_->setTextFormat(Qt::PlainText);
    Ui::role(feedback_, "muted");
    feedback_->hide();
    if (auto* rowLayout = credential->layout()) rowLayout->addWidget(feedback_);
    connect(userhashInput_, &QLineEdit::textChanged, this, [this] {
        if (loading_) return;
        validateInput();
        emit secretsEdited();
    });
    connect(clearUserhash_, &QPushButton::clicked, this, &CatboxPanel::clearUserhashRequested);
    // Spare page height goes below the cards: a short form never stretches its rows apart.
    page->addStretch(1);
    setSettings(catbox::defaults(provider_));
}

void CatboxPanel::setProvider(const QString& provider) {
    if (!handles(provider) || provider == provider_) return;
    provider_ = provider;
    clearTypedSecrets();
    setSettings(catbox::defaults(provider_));
}

void CatboxPanel::setSettings(const QJsonObject& settings) {
    if (!built_) return;
    loading_ = true;
    // Only this type's keys, its defaults filling any gap.
    settings_ = catbox::defaults(provider_);
    for (const auto& key : catbox::settingKeys(provider_)) if (settings.contains(key)) settings_[key] = settings.value(key);
    loading_ = false;
    sync();
}
QJsonObject CatboxPanel::settings() const { return settings_; }
bool CatboxPanel::usesUserhash() const { return catbox::usesUserhash(provider_, settings_); }
QFormLayout* CatboxPanel::testHost() const { return provider_ == catbox::litterboxId ? expiryForm_ : uploadsForm_; }

void CatboxPanel::setUploadMode(bool userhash) {
    if (provider_ != catbox::catboxId || settings_.value("useUserhash").toBool() == userhash) { sync(); return; }
    settings_["useUserhash"] = userhash;
    sync();
    emit edited(QStringLiteral("useUserhash"));
}
bool CatboxPanel::setExpiry(const QString& expiry) {
    if (provider_ != catbox::litterboxId || !catbox::expiries().contains(expiry)) return false;
    if (settings_.value("expiry").toString() != expiry) {
        settings_["expiry"] = expiry;
        sync();
        emit edited(QStringLiteral("expiry"));
    }
    return true;
}

void CatboxPanel::setStored(bool stored, bool known) {
    stored_ = stored;
    storedKnown_ = known;
    sync();
}
QMap<QString, QString> CatboxPanel::typedSecrets() const {
    if (!userhashInput_ || provider_ != catbox::catboxId) return {};
    const auto text = userhashInput_->text().trimmed();
    return text.isEmpty() ? QMap<QString, QString>{} : QMap<QString, QString>{{catbox::userhashKey(), text}};
}
bool CatboxPanel::hasTypedSecrets() const { return !typedSecrets().isEmpty(); }
void CatboxPanel::setTypedSecrets(const QMap<QString, QString>& values) {
    if (!userhashInput_) return;
    const QSignalBlocker block(userhashInput_);
    userhashInput_->setText(values.value(catbox::userhashKey()));
    validateInput();
}
void CatboxPanel::clearTypedSecrets() {
    if (!userhashInput_) return;
    const QSignalBlocker block(userhashInput_);
    userhashInput_->clear();
    validateInput();
}
void CatboxPanel::validateInput() {
    const auto text = userhashInput_ ? userhashInput_->text().trimmed() : QString();
    problem_ = text.isEmpty() || catbox::validUserhash(text) ? QString()
             : QStringLiteral("That doesn't look like a userhash: it has only letters and digits. Copy it again from your Catbox account page.");
    if (feedback_) {
        feedback_->setText(problem_);
        feedback_->setVisible(!problem_.isEmpty());
    }
}

QString CatboxPanel::disclosure() const {
    if (provider_ == catbox::litterboxId)
        return QStringLiteral("Temporary anonymous public host you don't control — anyone with the link can view uploads until they automatically expire (1h–72h). Files can't be deleted early.");
    return QStringLiteral("Public third-party host you don't control — anyone with the link can view uploads. Anonymous uploads expire after 2 years of inactivity and can't be deleted; add your Catbox userhash for permanent uploads with History deletion.");
}
QString CatboxPanel::testLabel() const { return QStringLiteral("Test connection"); }
QString CatboxPanel::testScope() const {
    if (provider_ == catbox::litterboxId) return QStringLiteral("Checks that Litterbox answers. Nothing is uploaded.");
    return usesUserhash() ? QStringLiteral("Checks that Catbox answers and that a userhash is stored. Nothing is uploaded, so Catbox can't confirm the userhash itself.")
                          : QStringLiteral("Checks that Catbox answers. Nothing is uploaded.");
}
QString CatboxPanel::testToolTip() const {
    return provider_ == catbox::litterboxId ? QStringLiteral("Check that Litterbox answers, without uploading a file")
                                            : QStringLiteral("Check that Catbox answers and your userhash is stored, without uploading a file");
}

void CatboxPanel::sync() {
    if (!built_) return;
    const bool litter = provider_ == catbox::litterboxId;
    disclosure_->setText(disclosure());
    // The whole card, heading included.
    PreferenceRows::sectionFor(uploadsForm_)->setVisible(!litter);
    PreferenceRows::sectionFor(expiryForm_)->setVisible(litter);
    {
        const QSignalBlocker a(anonymous_), b(userhash_);
        anonymous_->setChecked(!usesUserhash());
        userhash_->setChecked(usesUserhash());
    }
    {
        const QSignalBlocker block(expiry_);
        expiry_->setCurrentIndex(qMax(0, expiry_->findData(settings_.value("expiry").toString(QStringLiteral("24h")))));
    }
    clearUserhash_->setVisible(stored_);
    userhashInput_->setPlaceholderText(stored_ ? QStringLiteral("Paste a new userhash to replace the stored one") : QStringLiteral("Paste your userhash"));
}

QJsonObject CatboxPanel::state() const {
    QJsonObject out{{"provider", provider_}, {"disclosure", disclosure()}, {"testLabel", testLabel()}, {"testScope", testScope()}};
    if (provider_ == catbox::catboxId) {
        out["uploads"] = usesUserhash() ? QStringLiteral("userhash") : QStringLiteral("anonymous");
        out["userhashStored"] = stored_;
        out["storedKnown"] = storedKnown_;
        out["hasUserhashInput"] = hasTypedSecrets();
        out["userhashInputValid"] = inputValid();
        if (!problem_.isEmpty()) out["userhashProblem"] = problem_;
    } else {
        const auto expiry = settings_.value("expiry").toString(QStringLiteral("24h"));
        out["expiry"] = expiry;
        out["expiryLabel"] = catbox::expiryLabel(expiry);
        QJsonArray choices;
        for (const auto& value : catbox::expiries()) choices.append(value);
        out["expiries"] = choices;
    }
    return out;
}
}
