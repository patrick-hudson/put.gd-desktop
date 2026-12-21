#include "ImgurPanel.h"
#include "FileDialog.h"
#include "core/ImageTypes.h"
#include "PreferenceRows.h"
#include "Ui.h"
#include "storage/imgur/ImgurCommon.h"
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QStyle>
#include <QStyleOptionButton>
#include <QVBoxLayout>
#include "putgd/strings/core.h"
#include "putgd/strings/settings.h"

namespace putgd {
using Ui::Space;
using Ui::space;
namespace {
// A choice row's radio, drawn as Settings' own: just the circle, one control tall. The row's
// title and explanation are labels beside it.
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
QLabel* line(const QString& name, const char* role, QWidget* parent) {
    auto* label = new QLabel(parent);
    label->setObjectName(name);
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    Ui::role(label, role);
    return label;
}
}

// A field with a button in it reads as a value row, whose labels Settings right-aligns as
// readouts; the labels under these are notes, left-aligned like every other note here.
static void leftNotes(QWidget* row) {
    for (auto* note : row->findChildren<QLabel*>()) {
        note->setProperty("preferenceNote", true);
        note->setProperty("preferenceReadoutText", false);
        note->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    }
}
bool ImgurPanel::handles(const QString& provider) { return provider == imgur::providerId; }
QJsonObject ImgurPanel::defaultSettings() { return imgur::defaults(); }

QString ImgurPanel::browserLabel(const QJsonObject& browser) {
    const auto name = browser.value("name").toString();
    QString label;
    if (name.startsWith(QLatin1String("google-chrome"))) label = QStringLiteral("Google Chrome");
    else if (name.startsWith(QLatin1String("chromium"))) label = QStringLiteral("Chromium");
    else if (name.startsWith(QLatin1String("brave"))) label = QStringLiteral("Brave");
    else if (name.startsWith(QLatin1String("microsoft-edge"))) label = putgd::strings::settings::imgur_panel::microsoft_edge();
    else if (name.startsWith(QLatin1String("vivaldi"))) label = QStringLiteral("Vivaldi");
    else if (name == QLatin1String("firefox-esr")) label = putgd::strings::settings::imgur_panel::firefox_esr();
    else if (name.startsWith(QLatin1String("firefox"))) label = QStringLiteral("Firefox");
    else label = name.isEmpty() ? QFileInfo(browser.value("path").toString()).fileName() : name;
    if (!browser.value("snap").toString().isEmpty()) label = putgd::strings::settings::imgur_panel::snap_browser(label);
    return label;
}

ImgurPanel::ImgurPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("imgurDestinationEditor"));
    // Its cards keep their natural height: a short form never stretches its rows to fill the page.
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    hide();
}
ImgurPanel::~ImgurPanel() = default;

void ImgurPanel::build(const RowBuilder& row) {
    if (built_) return;
    built_ = true;
    auto* page = new QVBoxLayout(this);
    page->setContentsMargins(0, 0, 0, 0);
    page->setSpacing(space(Space::xxl));

    // That Imgur can break without notice, first: put.gd reaches it through imgur.com's own upload
    // page, not an API, so this destination is less reliable than the others. Always shown.
    warning_ = new Ui::Banner(Ui::Banner::Tone::Warning, {}, this);
    warning_->setObjectName(QStringLiteral("imgurReliabilityWarning"));
    warning_->setTinted(true);
    auto* warningText = new QWidget(warning_);
    auto* warningColumn = new QVBoxLayout(warningText);
    warningColumn->setContentsMargins(0, 0, 0, 0);
    warningColumn->setSpacing(space(Space::xs));
    auto* warningTitle = line(QStringLiteral("imgurReliabilityTitle"), "strong", warningText);
    warningTitle->setText(apiNoteTitle());
    warningColumn->addWidget(warningTitle);
    auto* warningBody = line(QStringLiteral("imgurReliabilityText"), "body", warningText);
    warningBody->setText(apiNote());
    warningColumn->addWidget(warningBody);
    warning_->setContentWidget(warningText);
    warning_->setAccessibleName(apiNoteTitle());
    warning_->setAccessibleDescription(apiNote());
    page->addWidget(warning_);

    // What Imgur takes: it is an image host, and its limits depend on the account.
    scope_ = line(QStringLiteral("imgurScope"), "secondary", this);
    scope_->setText(scope());
    page->addWidget(scope_);

    accountForm_ = PreferenceRows::card(page, putgd::strings::settings::imgur_panel::account());
    accountForm_->parentWidget()->setObjectName(QStringLiteral("imgurAccountSection"));
    anonymous_ = new ChoiceRadio(putgd::strings::settings::imgur_panel::anonymous(), this);
    anonymous_->setObjectName(QStringLiteral("imgurAnonymous"));
    signedIn_ = new ChoiceRadio(putgd::strings::settings::imgur_panel::signed_in(), this);
    signedIn_->setObjectName(QStringLiteral("imgurSignedIn"));
    accountForm_->addRow(PreferenceRows::radio(anonymous_, putgd::strings::settings::imgur_panel::no_imgur_account_put_gd(), {}));
    accountForm_->addRow(PreferenceRows::radio(signedIn_, putgd::strings::settings::imgur_panel::uploads_go_to_your_imgur(), {}));
    connect(anonymous_, &QRadioButton::clicked, this, [this] { if (!loading_) setAccount(false); });
    connect(signedIn_, &QRadioButton::clicked, this, [this] { if (!loading_) setAccount(true); });
    // Under the card, the line for the choice made: anonymous images may go, or where the sign-in
    // stands with the two steps that change it. The card itself holds only the two choices.
    auto* accountBlock = new QWidget(this);
    accountBlock->setObjectName(QStringLiteral("imgurAccountBlock"));
    auto* blockColumn = new QVBoxLayout(accountBlock);
    blockColumn->setContentsMargins(0, 0, 0, 0);
    blockColumn->setSpacing(0);
    if (auto* section = qobject_cast<QVBoxLayout*>(PreferenceRows::sectionFor(accountForm_)->layout())) section->addWidget(accountBlock);
    removal_ = line(QStringLiteral("imgurAnonymousNote"), "muted", accountBlock);
    removal_->setText(removalNote());
    blockColumn->addWidget(removal_);
    // When Imgur asks whether a person is uploading, or a sign-in lapsed, an upload continues in a
    // window put.gd opens for it: said once here, so the window is no surprise.
    auto* checkNote = line(QStringLiteral("imgurHumanCheckNote"), "muted", accountBlock);
    checkNote->setText(humanCheckNote());
    auto* signInField = new QWidget(accountBlock);
    signInField->setObjectName(QStringLiteral("imgurSignInRow"));
    blockColumn->addWidget(signInField);
    blockColumn->addWidget(checkNote);
    auto* signInColumn = new QVBoxLayout(signInField);
    signInColumn->setContentsMargins(0, 0, 0, 0);
    signInColumn->setSpacing(space(Space::s));
    auto* buttons = new QHBoxLayout;
    buttons->setContentsMargins(0, 0, 0, 0);
    buttons->setSpacing(space(Space::s));
    signInState_ = line(QStringLiteral("imgurSignInState"), "secondary", signInField);
    signInState_->setProperty("uiStatus", true);
    signInState_->setAccessibleName(putgd::strings::settings::imgur_panel::imgur_sign_in());
    signInColumn->addWidget(signInState_);
    signInButton_ = new QPushButton(putgd::strings::settings::imgur_panel::sign_in(), signInField);
    signInButton_->setObjectName(QStringLiteral("imgurSignInButton"));
    signInButton_->setAccessibleName(putgd::strings::settings::imgur_panel::sign_in_to_imgur());
    signInButton_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    buttons->addWidget(signInButton_);
    signOutButton_ = new QPushButton(putgd::strings::settings::imgur_panel::sign_out(), signInField);
    signOutButton_->setObjectName(QStringLiteral("imgurSignOutButton"));
    signOutButton_->setAccessibleName(putgd::strings::settings::imgur_panel::sign_out_of_imgur());
    signOutButton_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    buttons->addWidget(signOutButton_);
    buttons->addStretch(1);
    signInColumn->addLayout(buttons);
    signInNote_ = line(QStringLiteral("imgurSignInNote"), "muted", signInField);
    signInNote_->setText(signInNote());
    signInColumn->addWidget(signInNote_);
    signInRow_ = signInField;
    connect(signInButton_, &QPushButton::clicked, this, [this] { if (busy_ == Busy::None) emit signInRequested(); });
    connect(signOutButton_, &QPushButton::clicked, this, [this] { if (busy_ == Busy::None) emit signOutRequested(); });

    // Which browser put.gd drives. Automatic takes the first one found; Check browser fills the list.
    browserForm_ = PreferenceRows::card(page, putgd::strings::settings::imgur_panel::upload_with());
    browserForm_->parentWidget()->setObjectName(QStringLiteral("imgurBrowserSection"));
    browser_ = Ui::choiceBox(this);
    browser_->setObjectName(QStringLiteral("imgurBrowser"));
    browser_->setAccessibleName(putgd::strings::settings::imgur_panel::browser());
    row(browserForm_, putgd::strings::settings::imgur_panel::browser_label(), browser_,
        putgd::strings::settings::imgur_panel::automatic_uses_your_browser_when());
    connect(browser_, &QComboBox::activated, this, [this] {
        if (loading_) return;
        const auto choice = browser_->currentData().toJsonObject();
        setBrowser(choice.value("kind").toString(QStringLiteral("auto")), choice.value("path").toString());
    });
    auto* programBox = new QWidget(this);
    programBox->setObjectName(QStringLiteral("imgurProgramBox"));
    auto* programLine = new QHBoxLayout(programBox);
    programLine->setContentsMargins(0, 0, 0, 0);
    programLine->setSpacing(space(Space::s));
    program_ = new QLineEdit(programBox);
    program_->setObjectName(QStringLiteral("imgurBrowserPath"));
    program_->setPlaceholderText(putgd::strings::settings::imgur_panel::optional());
    program_->setAccessibleName(putgd::strings::settings::imgur_panel::browser_program());
    Ui::setMono(program_);
    programLine->addWidget(program_, 1);
    chooseProgram_ = new QPushButton(putgd::strings::settings::imgur_panel::browse(), programBox);
    chooseProgram_->setObjectName(QStringLiteral("imgurChooseBrowserPath"));
    chooseProgram_->setAccessibleName(putgd::strings::settings::imgur_panel::choose_the_browser_program());
    programLine->addWidget(chooseProgram_);
    auto* programRow = row(browserForm_, putgd::strings::settings::imgur_panel::browser_program(), programBox,
        putgd::strings::settings::imgur_panel::a_browser_that_isnt_on());
    leftNotes(programRow);
    programProblem_ = line(QStringLiteral("imgurBrowserPathProblem"), "error", programRow);
    programProblem_->hide();
    programProblem_->setProperty("preferenceNote", true);
    if (auto* rowLayout = programRow->layout()) rowLayout->addWidget(programProblem_);
    programChooser_ = new FileDialog(this);
    connect(program_, &QLineEdit::editingFinished, this, [this] { if (!loading_) takeProgram(); });
    connect(chooseProgram_, &QPushButton::clicked, this, [this] { chooseProgram(); });

    // Settings puts "Other uploads go to" here.
    slot_ = new QVBoxLayout;
    slot_->setContentsMargins(0, 0, 0, 0);
    slot_->setSpacing(0);
    page->addLayout(slot_);

    // The two checks: Check browser, and the destination's Test upload and link.
    pageForm_ = PreferenceRows::card(page, putgd::strings::settings::imgur_panel::check_and_test());
    pageForm_->parentWidget()->setObjectName(QStringLiteral("imgurPageSection"));
    auto* checkBox = new QWidget(this);
    auto* checkColumn = new QVBoxLayout(checkBox);
    checkColumn->setContentsMargins(0, 0, 0, 0);
    checkColumn->setSpacing(space(Space::s));
    check_ = new QPushButton(putgd::strings::settings::imgur_panel::check_browser(), checkBox);
    check_->setObjectName(QStringLiteral("imgurCheckBrowser"));
    check_->setAccessibleName(putgd::strings::settings::imgur_panel::check_browser());
    check_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    checkColumn->addWidget(check_, 0, Qt::AlignLeft);
    checkResult_ = line(QStringLiteral("imgurCheckResult"), "secondary", checkBox);
    checkResult_->hide();
    checkColumn->addWidget(checkResult_);
    leftNotes(row(pageForm_, putgd::strings::settings::imgur_panel::browser_check(), checkBox,
        putgd::strings::settings::imgur_panel::opens_imgurs_upload_page_in()));
    connect(check_, &QPushButton::clicked, this, [this] { if (busy_ == Busy::None) emit checkRequested(); });
    page->addStretch(1);
    setSettings(imgur::defaults());
}

void ImgurPanel::setSettings(const QJsonObject& settings) {
    if (!built_) return;
    loading_ = true;
    // Only Imgur's keys, its defaults filling any gap.
    const auto before = settings_;
    settings_ = imgur::defaults();
    for (const auto& key : imgur::settingKeys()) if (settings.contains(key)) settings_[key] = settings.value(key);
    for (const auto* key : {"account", "browser", "browserPath"})
        if (!before.isEmpty() && before.value(QLatin1String(key)) != settings_.value(QLatin1String(key))) forgetBrowserState();
    problem_.clear();
    {
        const QSignalBlocker block(program_);
        program_->setText(settings_.value("browserPath").toString());
    }
    loading_ = false;
    fillBrowsers();
    sync();
}
QJsonObject ImgurPanel::settings() const { return settings_; }

// What a sign-in or a check found belongs to the account, browser and program it ran with: each
// browser keeps its own profile, so another one starts as not checked.
void ImgurPanel::forgetBrowserState() {
    signIn_ = SignIn::Unknown;
    checkText_.clear();
    checkProblem_ = false;
}
void ImgurPanel::forget() {
    browsers_ = {};
    signIn_ = SignIn::Unknown;
    busy_ = Busy::None;
    checkText_.clear();
    checkProblem_ = false;
    fillBrowsers();
    sync();
}

void ImgurPanel::setAccount(bool signedIn) {
    const auto account = signedIn ? QStringLiteral("signedIn") : QStringLiteral("anonymous");
    if (settings_.value("account").toString() == account) { sync(); return; }
    settings_["account"] = account;
    forgetBrowserState();
    sync();
    emit edited(QStringLiteral("account"));
}

bool ImgurPanel::setBrowser(const QString& kind, const QString& path) {
    if (!QStringList{"auto", "chromium", "firefox"}.contains(kind)) return false;
    auto candidate = settings_;
    candidate["browser"] = kind;
    candidate["browserPath"] = kind == QLatin1String("auto") ? QString() : path;
    if (imgur::validateSettings(candidate)) return false;
    problem_.clear();
    const bool changed = candidate.value("browser") != settings_.value("browser") || candidate.value("browserPath") != settings_.value("browserPath");
    settings_ = candidate;
    if (changed) forgetBrowserState();
    {
        const QSignalBlocker block(program_);
        program_->setText(settings_.value("browserPath").toString());
    }
    fillBrowsers();
    sync();
    if (changed) emit edited(QStringLiteral("browser"));
    return true;
}

bool ImgurPanel::setBrowserPath(const QString& path) {
    {
        const QSignalBlocker block(program_);
        program_->setText(path);
    }
    takeProgram();
    return problem_.isEmpty();
}

// The typed program: an absolute path to an executable file, whose kind of browser put.gd can
// tell, or empty. Anything else stays typed with the reason beside it; the saved one is kept.
void ImgurPanel::takeProgram() {
    auto typed = program_->text().trimmed();
    if (typed == QLatin1String("~") || typed.startsWith(QLatin1String("~/"))) typed = QDir::homePath() + typed.mid(1);
    QString problem;
    auto candidate = settings_;
    candidate["browserPath"] = typed;
    if (!typed.isEmpty()) {
        const QFileInfo info(typed);
        const auto kind = imgur::kindOf(typed);
        if (!QDir::isAbsolutePath(typed)) problem = putgd::strings::settings::imgur_panel::enter_the_full_path_to();
        else if (!info.isFile() || !info.isExecutable()) problem = putgd::strings::settings::imgur_panel::theres_no_program_at_that();
        else if (kind == imgur::Kind::None && settings_.value("browser").toString() == QLatin1String("auto"))
            problem = putgd::strings::settings::imgur_panel::put_gd_cant_tell_which();
        if (kind != imgur::Kind::None) candidate["browser"] = imgur::kindName(kind);
    } else if (settings_.value("browserPath").toString().isEmpty()) {
        problem_.clear();
        sync();
        return;
    }
    if (problem.isEmpty()) if (const auto e = imgur::validateSettings(candidate)) problem = e.message;
    problem_ = problem;
    if (problem_.isEmpty()) {
        const bool changed = candidate != settings_;
        settings_ = candidate;
        if (changed) forgetBrowserState();
        if (program_->text() != typed) {
            const QSignalBlocker block(program_);
            program_->setText(typed);
        }
        fillBrowsers();
        sync();
        if (changed) emit edited(QStringLiteral("browserPath"));
        return;
    }
    sync();
}

void ImgurPanel::chooseProgram() {
    if (!programChooser_ || programChooser_->isOpen()) return;
    const auto current = program_->text().trimmed();
    const auto folder = !current.isEmpty() && QFileInfo(QFileInfo(current).absolutePath()).isDir() ? QFileInfo(current).absolutePath() : QStringLiteral("/usr/bin");
    programChooser_->open({FileDialog::Mode::Open, putgd::strings::core::window::title(putgd::strings::settings::imgur_panel::choose_the_browser_program_topic()), folder, {}, {}}, [this](const FileDialog::Result& result) {
        if (result.failed()) { problem_ = result.error; sync(); }
        if (!result.chosen()) return;
        setBrowserPath(result.path);
    });
}

void ImgurPanel::setBrowsers(const QJsonArray& browsers) {
    browsers_ = browsers;
    fillBrowsers();
    sync();
}

// Automatic, then each browser found, then the saved choice when the list doesn't hold it.
void ImgurPanel::fillBrowsers() {
    if (!browser_) return;
    const QSignalBlocker block(browser_);
    browser_->clear();
    browser_->addItem(putgd::strings::settings::imgur_panel::automatic(), QJsonObject{{"kind", "auto"}, {"path", ""}});
    const auto kind = settings_.value("browser").toString(QStringLiteral("auto"));
    const auto path = settings_.value("browserPath").toString();
    int current = kind == QLatin1String("auto") ? 0 : -1;
    for (const auto& value : std::as_const(browsers_)) {
        const auto found = value.toObject();
        if (found.value("kind").toString().isEmpty()) continue;
        browser_->addItem(browserLabel(found), QJsonObject{{"kind", found.value("kind")}, {"path", found.value("path")}});
        if (current < 0 && found.value("kind").toString() == kind && (path.isEmpty() || found.value("path").toString() == path)) current = browser_->count() - 1;
    }
    if (current < 0) {
        const auto label = !path.isEmpty() ? browserLabel({{"name", QFileInfo(path).fileName()}, {"path", path}})
                         : kind == QLatin1String("firefox") ? QStringLiteral("Firefox") : putgd::strings::settings::imgur_panel::a_chromium_family_browser();
        browser_->addItem(label, QJsonObject{{"kind", kind}, {"path", path}});
        current = browser_->count() - 1;
    }
    browser_->setCurrentIndex(current);
}

void ImgurPanel::setSignIn(SignIn state) {
    signIn_ = state;
    sync();
}
void ImgurPanel::setBusy(Busy busy) {
    busy_ = busy;
    sync();
}
void ImgurPanel::setCheckResult(const QString& text, bool problem) {
    checkText_ = text;
    checkProblem_ = problem;
    sync();
}

// Check browser's first sentence: which browser it used, and why (the worker's browser, marked
// "default" when it is the desktop's default, and defaultBrowser {name, usable}).
QString ImgurPanel::browserChoiceText(const QJsonObject& result) {
    const auto chosen = result.value("browser").toObject();
    const auto label = browserLabel(chosen);
    const auto fallback = result.value("defaultBrowser").toObject();
    if (chosen.value("default").toBool()) return putgd::strings::settings::imgur_panel::uses_label_your_browser(label);
    const auto name = fallback.value("name").toString().trimmed();
    if (!name.isEmpty() && !fallback.value("usable").toBool())
        return putgd::strings::settings::imgur_panel::uses_label_your_browser_name(label, name);
    if (name.isEmpty()) return putgd::strings::settings::imgur_panel::uses_label_the_first_supported(label);
    // A default put.gd can drive, but this destination is set to another browser.
    return putgd::strings::settings::imgur_panel::uses_label(label);
}
QString ImgurPanel::scope() const {
    // The types in the words "Other uploads" uses (png and apng read "PNG"), so the two never drift.
    return putgd::strings::settings::imgur_panel::takes_accepted_types_images_up(destinationrules::typePhrase(imgur::acceptedTypes()));
}
QString ImgurPanel::removalNote() const { return putgd::strings::settings::imgur_panel::imgur_may_remove_anonymous_images(); }
QString ImgurPanel::humanCheckNote() const {
    return putgd::strings::settings::imgur_panel::imgur_asks_to_check_that();
}
QString ImgurPanel::apiNoteTitle() const { return putgd::strings::settings::imgur_panel::imgur_may_stop_working_without(); }
QString ImgurPanel::apiNote() const {
    return putgd::strings::settings::imgur_panel::browser_upload_note();
}
QString ImgurPanel::signInNote() const {
    return putgd::strings::settings::imgur_panel::sign_in_opens_a_browser();
}
QString ImgurPanel::signInText() const {
    switch (busy_) {
    case Busy::SigningIn: return putgd::strings::settings::imgur_panel::waiting_you_to_sign_in();
    case Busy::SigningOut: return putgd::strings::settings::imgur_panel::signing_out();
    case Busy::Checking: return putgd::strings::settings::imgur_panel::checking();
    case Busy::None: break;
    }
    return signIn_ == SignIn::SignedIn ? putgd::strings::settings::imgur_panel::signed_in()
         : signIn_ == SignIn::SignedOut ? putgd::strings::settings::imgur_panel::not_in()
         : putgd::strings::settings::imgur_panel::not_checked_yet_select_check();
}
QString ImgurPanel::testLabel() const { return putgd::strings::settings::imgur_panel::test_upload_link(); }
QString ImgurPanel::testScope() const {
    return putgd::strings::settings::imgur_panel::uploads_a_small_test_image();
}
QString ImgurPanel::testToolTip() const {
    return putgd::strings::settings::imgur_panel::upload_a_small_test_image();
}

void ImgurPanel::sync() {
    if (!built_) return;
    const bool account = imgur::signedIn(settings_);
    {
        const QSignalBlocker a(anonymous_), b(signedIn_);
        anonymous_->setChecked(!account);
        signedIn_->setChecked(account);
    }
    removal_->setVisible(!account);
    signInRow_->setVisible(account);
    signInState_->setText(signInText());
    const bool idle = busy_ == Busy::None;
    signInButton_->setEnabled(idle);
    signOutButton_->setEnabled(idle);
    signOutButton_->setVisible(signIn_ != SignIn::SignedOut);
    check_->setEnabled(idle);
    checkResult_->setText(checkText_);
    checkResult_->setVisible(!checkText_.isEmpty());
    Ui::role(checkResult_, checkProblem_ ? "error" : "secondary");
    programProblem_->setText(problem_);
    programProblem_->setVisible(!problem_.isEmpty());
    program_->setProperty("invalid", !problem_.isEmpty());
    program_->update();
}

QJsonObject ImgurPanel::state() const {
    QJsonArray browsers;
    for (const auto& value : browsers_) {
        const auto found = value.toObject();
        browsers.append(QJsonObject{{"label", browserLabel(found)}, {"name", found.value("name")}, {"path", found.value("path")}, {"kind", found.value("kind")}, {"snap", found.value("snap")}});
    }
    QJsonObject out{{"provider", imgur::providerId},
                    {"scope", scope()},
                    {"account", settings_.value("account").toString()},
                    {"browser", settings_.value("browser").toString()},
                    {"browserPath", settings_.value("browserPath").toString()},
                    {"browserChoice", browser_ ? browser_->currentText() : QString()},
                    {"browsers", browsers},
                    {"signIn", signIn_ == SignIn::SignedIn ? "signedIn" : signIn_ == SignIn::SignedOut ? "signedOut" : "unknown"},
                    {"signInText", signInText()},
                    {"busy", busy_ == Busy::Checking ? "checking" : busy_ == Busy::SigningIn ? "signingIn" : busy_ == Busy::SigningOut ? "signingOut" : "none"},
                    {"apiNoteTitle", apiNoteTitle()},
                    {"apiNote", apiNote()},
                    {"humanCheckNote", humanCheckNote()},
                    {"testLabel", testLabel()},
                    {"testScope", testScope()}};
    if (!imgur::signedIn(settings_)) out["removalNote"] = removalNote();
    else out["signInNote"] = signInNote();
    if (!checkText_.isEmpty()) out["checkResult"] = checkText_;
    if (program_ && program_->text().trimmed() != settings_.value("browserPath").toString()) out["typedBrowserPath"] = program_->text();
    if (!problem_.isEmpty()) out["browserPathProblem"] = problem_;
    return out;
}
}
