#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QWidget>
#include <functional>
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QRadioButton;
class QVBoxLayout;
namespace putgd {
namespace Ui { class Banner; }
class FileDialog;
// Destinations → Imgur: a public image host the user doesn't control, reached through
// imgur.com's own upload page in the user's browser (storage/imgur/ImgurCommon.h). Top to bottom:
// a warning that Imgur can break without notice, what Imgur takes, the Account card (Anonymous or
// Signed in, with Sign in and Sign out), the Upload with card (the browser, and optionally its
// program), a slot Settings fills with the "Other uploads go to" card, then Check and test: Check
// browser, and the destination's Test upload and link. Imgur takes no credentials: the
// sign-in lives in a browser profile put.gd keeps for the destination, never in settings.
class ImgurPanel final : public QWidget {
    Q_OBJECT
public:
    using RowBuilder = std::function<QWidget*(QFormLayout*, const QString&, QWidget*, const QString&)>;
    // What the panel knows of the destination's browser sign-in: nothing yet, or what the last
    // Check browser, Sign in or Sign out found. It is never kept in settings.
    enum class SignIn { Unknown, SignedIn, SignedOut };
    // A setup step running for the shown destination; the panel's buttons wait for it.
    enum class Busy { None, Checking, SigningIn, SigningOut };
    explicit ImgurPanel(QWidget* parent = nullptr);
    ~ImgurPanel() override;
    static bool handles(const QString& provider);
    static QJsonObject defaultSettings();
    void build(const RowBuilder& row);
    void setSettings(const QJsonObject& settings);
    QJsonObject settings() const;
    // Where Settings puts the "Other uploads go to" card: under Upload with.
    QVBoxLayout* otherUploadsSlot() const { return slot_; }
    // The card the destination's test sits in.
    QFormLayout* testHost() const { return pageForm_; }
    // As a user sets them (ui.imgurDestination too); each saves as an edit does.
    void setAccount(bool signedIn);
    // "auto", or a browser kind with the program to use (empty for the one found on PATH).
    bool setBrowser(const QString& kind, const QString& path = {});
    // The program typed or chosen; empty clears it. False with problem() set when it can't be used.
    bool setBrowserPath(const QString& path);
    // inspectAccount's browsers: [{name, path, kind, snap}], found on PATH, preferred first.
    void setBrowsers(const QJsonArray& browsers);
    void setSignIn(SignIn state);
    SignIn signIn() const { return signIn_; }
    void setBusy(Busy busy);
    // What the last Check browser found, in a sentence; empty clears it.
    void setCheckResult(const QString& text, bool problem = false);
    void forget();
    QString problem() const { return problem_; }
    QString scope() const;
    QString removalNote() const;
    // The warning at the top: its title, and what this way of uploading can't promise.
    QString apiNoteTitle() const;
    QString apiNote() const;
    QString humanCheckNote() const;
    QString signInNote() const;
    QString signInText() const;
    QString testLabel() const;
    QString testScope() const;
    QString testToolTip() const;
    // Non-secret form state for ui.imgurDestination and tests.
    QJsonObject state() const;
    // A browser's name as people know it ("Google Chrome"), from its program name.
    static QString browserLabel(const QJsonObject& browser);
    // Check browser's first sentence, from its reply: "Uses Firefox, your default browser.", "Uses
    // Chromium. Your default browser, Web, isn't one put.gd can drive." or "Uses Chromium, the first
    // supported browser found."
    static QString browserChoiceText(const QJsonObject& checkResult);
signals:
    void edited(const QString& field);
    void signInRequested();
    void signOutRequested();
    void checkRequested();
private:
    void chooseProgram();
    void forgetBrowserState();
    void takeProgram();
    void fillBrowsers();
    void sync();
    bool built_ = false;
    bool loading_ = false;
    SignIn signIn_ = SignIn::Unknown;
    Busy busy_ = Busy::None;
    QString problem_;
    QString checkText_;
    bool checkProblem_ = false;
    QJsonObject settings_;
    QJsonArray browsers_;
    Ui::Banner* warning_ = nullptr;
    QLabel* scope_ = nullptr;
    QFormLayout* accountForm_ = nullptr;
    QRadioButton* anonymous_ = nullptr;
    QRadioButton* signedIn_ = nullptr;
    QLabel* removal_ = nullptr;
    QWidget* signInRow_ = nullptr;
    QLabel* signInState_ = nullptr;
    QPushButton* signInButton_ = nullptr;
    QPushButton* signOutButton_ = nullptr;
    QLabel* signInNote_ = nullptr;
    QFormLayout* browserForm_ = nullptr;
    QComboBox* browser_ = nullptr;
    QLineEdit* program_ = nullptr;
    QPushButton* chooseProgram_ = nullptr;
    QLabel* programProblem_ = nullptr;
    FileDialog* programChooser_ = nullptr;
    QVBoxLayout* slot_ = nullptr;
    QFormLayout* pageForm_ = nullptr;
    QPushButton* check_ = nullptr;
    QLabel* checkResult_ = nullptr;
};
}
