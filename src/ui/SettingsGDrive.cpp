// Destinations for Google Drive (#2346): browser OAuth2 sign-in flow, folder refresh/create,
// account-change guard, sign-out before removal, and ui.gdriveDestination.
// Kept out of SettingsWindow.cpp; the form widgets live in GDrivePanel.
#include "SettingsWindow.h"
#include "GDrivePanel.h"
#include "Ui.h"
#include "platform/HostOpen.h"
#include "storage/gdrive/GDriveCommon.h"
#include <QApplication>
#include <QComboBox>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QTimer>

namespace putgd {
void SettingsWindow::gdriveSignInEvent(const QString& setupId, const QUrl& url) {
    if (!gdrivePanel_ || providerType_->currentData().toString() != gdrive::providerId) return;
    QJsonObject job;
    for (const auto& value : std::as_const(setupJobs_))
        if (value.toObject()["setupId"] == setupId) job = value.toObject();
    if (job["kind"] != QLatin1String("connectAccount") || job["profileId"] != profileId_->text()) return;
    if (gdriveSignInSetup_.isEmpty()) {
        gdriveSignInSetup_ = setupId;
        gdriveAdoptedSetup_ = setupId;
        if (gdrivePanel_->signIn() == GDrivePanel::SignIn::Idle)
            gdrivePanel_->setSignIn(GDrivePanel::SignIn::Starting);
    }
    if (setupId != gdriveSignInSetup_ || url.isEmpty() ||
        gdrivePanel_->signIn() == GDrivePanel::SignIn::Waiting ||
        gdrivePanel_->signIn() == GDrivePanel::SignIn::BrowserFailed)
        return;
    const auto settings = gdrivePanel_->settings();
    if (!gdrive::authUrlAllowed(url, settings)) return;
    gdrivePanel_->setSignIn(GDrivePanel::SignIn::Waiting, url);
    if (gdriveAdoptedSetup_ != setupId) openGDriveBrowser();
    emit viewStateChanged();
}

void SettingsWindow::openGDriveBrowser() {
    if (!gdrivePanel_ || !gdrivePanel_->signInUrl().isValid()) return;
    const auto settings = gdrivePanel_->settings();
    if (!gdrive::authUrlAllowed(gdrivePanel_->signInUrl(), settings)) return;
    const auto id = gdriveSignInSetup_;
    host::openLink(gdrivePanel_->signInUrl(), [guard = QPointer<SettingsWindow>(this), id](const QJsonObject& result) {
        if (!guard || guard->gdriveSignInSetup_ != id ||
            guard->gdrivePanel_->signIn() == GDrivePanel::SignIn::Idle)
            return;
        guard->gdrivePanel_->setSignIn(result["opened"].toBool()
                                           ? GDrivePanel::SignIn::Waiting
                                           : GDrivePanel::SignIn::BrowserFailed);
        emit guard->viewStateChanged();
    });
}

void SettingsWindow::cancelGDriveSignIn() {
    if (gdriveSignInSetup_.isEmpty()) {
        if (gdrivePanel_->signIn() != GDrivePanel::SignIn::Idle) gdriveCancelPending_ = true;
        gdrivePanel_->setSignIn(GDrivePanel::SignIn::Idle);
        emit viewStateChanged();
        return;
    }
    settings_.request("setup.cancel", {{"id", gdriveSignInSetup_}}, this, [this](Error e, QJsonObject) {
        if (e) status(e);
    });
}

void SettingsWindow::revokeGDriveBeforeRemoving(const QString& profileId) {
    const auto proceed = [guard = QPointer<SettingsWindow>(this), profileId](bool confirmed, bool sharedPreserved) {
        if (!guard) return;
        const int index = guard->profile_->findData(profileId);
        if (index < 0) return;
        if (guard->profile_->currentIndex() != index) guard->profile_->setCurrentIndex(index);
        if (guard->profileId_->text() != profileId) return;
        guard->gdriveRemoving_ = profileId;
        if (auto* remove = guard->findControl<QPushButton*>("removeDestination")) remove->click();
        if (!confirmed && !sharedPreserved) {
            guard->setupFeedback(QStringLiteral(
                "Removed locally, but couldn't confirm that Google revoked access. "
                "You can remove put.gd in your Google Account under Security → Third-party apps & services."));
        }
    };
    setupFeedback(QString::fromUtf8("Signing out of Google Drive…"));
    settings_.request("setup.signOut",
                      {{"profileId", profileId}, {"expectedRevision", settings_.revision()}, {"input", QJsonObject{{"eraseAll", true}}}},
                      this, [this, proceed](Error e, QJsonObject data) {
        if (e) { proceed(false, false); return; }
        const auto id = data["setupId"].toString();
        QPointer<QTimer> timer = new QTimer(this);
        auto polls = std::make_shared<int>(0);
        auto inFlight = std::make_shared<bool>(false);
        connect(timer, &QTimer::timeout, this, [this, timer, id, polls, inFlight, proceed] {
            if (*inFlight || !timer) return;
            if (++*polls > 400) { timer->stop(); timer->deleteLater(); proceed(false, false); return; }
            *inFlight = true;
            settings_.request("setup.inspect", {{"id", id}}, this, [this, timer, inFlight, proceed](Error e, QJsonObject job) {
                *inFlight = false;
                if (!timer || !timer->isActive()) return;
                if (!e && job["state"] == QLatin1String("running")) return;
                timer->stop();
                timer->deleteLater();
                const auto res = job["result"].toObject();
                const bool confirmed = !e && job["state"] == QLatin1String("completed") && res["revoked"].toBool();
                const bool sharedPreserved = res["sharedGrantPreserved"].toBool();
                if (!e && res["credentialReferenceDetached"].toBool()) {
                    settings_.refreshSnapshot([proceed, confirmed, sharedPreserved](Error) {
                        proceed(confirmed, sharedPreserved);
                    });
                    return;
                }
                proceed(confirmed, sharedPreserved);
            });
        });
        timer->start(300);
    });
}

bool SettingsWindow::gdriveSetupFinished(const QJsonObject& job, const QJsonObject& data, const Error& error, bool currentTest) {
    const auto profileId = job["profileId"].toString();
    const auto kind = job["kind"].toString();
    auto profiles = draft_["profiles"].toArray();
    int index = -1;
    for (int i = 0; i < profiles.size(); ++i)
        if (profiles[i].toObject()["id"] == profileId) index = i;
    const auto provider = index >= 0 ? profiles[index].toObject()["provider"].toString() : QString();
    if (provider != gdrive::providerId) return false;

    const bool shown = profileId == profileId_->text() && providerType_->currentData().toString() == gdrive::providerId;
    const auto result = data["result"].toObject();

    const auto applySettings = [&](const QJsonObject& updated) -> bool {
        if (!shown || conflict_) return false;
        gdrivePanel_->setSettings(updated);
        dirty();
        queueEdit(gdrivePanel_, "/profiles/{profile}/settings");
        refreshDestinationList();
        return true;
    };

    if (kind == QLatin1String("connectAccount")) {
        if (data["setupId"] == gdriveSignInSetup_ || job["setupId"] == gdriveSignInSetup_)
            gdriveSignInSetup_.clear();
        if (shown) gdrivePanel_->setSignIn(GDrivePanel::SignIn::Idle);
        if (error.code == QLatin1String("gdrive_signin_cancelled")) {
            setupFeedback(error.details.value("grantRevoked").toBool(true)
                              ? QStringLiteral("Sign-in cancelled.")
                              : error.message);
            return true;
        }
        if (error) { status(error); return true; }

        const QString newAccountId = result["accountId"].toString();
        const QString newAccountName = result["accountName"].toString(result["accountEmail"].toString(newAccountId));
        if (!shown || conflict_) {
            setupFeedback(QStringLiteral("Signed in for the original destination. Select it again to see its account."));
            return true;
        }
        auto s = gdrivePanel_->settings();
        const QString oldAccountId = s["accountId"].toString();
        const bool accountChanged = !oldAccountId.isEmpty() && !newAccountId.isEmpty() && oldAccountId != newAccountId;
        s["accountId"] = newAccountId;
        s["accountName"] = newAccountName;
        if (accountChanged) {
            // Account-change guard: clear previous folderId so uploads never target another account's folder.
            s["folderId"] = QString();
            s["folderName"] = QString();
        }
        applySettings(s);
        gdrivePanel_->setFolders(result["folders"].toArray());
        gdrivePanel_->setNotice({});
        refreshCredentialHint();

        const auto warning = result["revokeWarning"].toString();
        if (accountChanged) {
            setupFeedback(QStringLiteral("Signed in as ") + newAccountName +
                          QStringLiteral(". Switched Google account, so the upload folder was cleared — choose or create a folder."));
        } else if (!warning.isEmpty()) {
            setupFeedback(QStringLiteral("Signed in as ") + newAccountName + QStringLiteral(". ") + warning);
        } else {
            setupFeedback(QStringLiteral("Signed in as ") + newAccountName + QStringLiteral("."), true);
        }
        return true;
    }

    if (kind == QLatin1String("inspectAccount")) {
        if (error) { status(error); return true; }
        if (!shown || conflict_) return true;
        auto s = gdrivePanel_->settings();
        const QString liveAccountId = result["accountId"].toString();
        const QString liveAccountName = result["accountName"].toString(result["accountEmail"].toString(liveAccountId));
        bool changed = false;
        if (!liveAccountId.isEmpty() && s["accountId"].toString() != liveAccountId) {
            if (!s["accountId"].toString().isEmpty()) {
                s["folderId"] = QString();
                s["folderName"] = QString();
            }
            s["accountId"] = liveAccountId;
            changed = true;
        }
        if (!liveAccountName.isEmpty() && s["accountName"].toString() != liveAccountName) {
            s["accountName"] = liveAccountName;
            changed = true;
        }
        const QString liveFolderName = result["folderName"].toString();
        if (!s["folderId"].toString().isEmpty() && result["folderValid"].toBool() &&
            !liveFolderName.isEmpty() && s["folderName"].toString() != liveFolderName) {
            s["folderName"] = liveFolderName;
            changed = true;
        }
        if (changed) applySettings(s);
        gdrivePanel_->setFolders(result["folders"].toArray());
        if (!s["folderId"].toString().isEmpty() && !result["folderValid"].toBool()) {
            gdrivePanel_->setNotice(
                QStringLiteral("The selected upload folder is no longer available in Google Drive. Choose another folder or select New folder…"),
                true);
        } else {
            gdrivePanel_->setNotice({});
        }
        setupFeedback(QStringLiteral("Google Drive folders refreshed."), true);
        return true;
    }

    if (kind == QLatin1String("createFolder")) {
        if (error) { status(error); return true; }
        if (!shown || conflict_) {
            setupFeedback(QStringLiteral("Folder created for the original destination. Select it again to apply."));
            return true;
        }
        const QString newId = result["folderId"].toString();
        const QString newName = result["folderName"].toString();
        if (!newId.isEmpty()) {
            gdrivePanel_->selectFolder(newId, newName);
            auto s = gdrivePanel_->settings();
            s["folderId"] = newId;
            s["folderName"] = newName;
            applySettings(s);
            gdrivePanel_->setNotice({});
        }
        setupFeedback(QStringLiteral("Folder \"") + newName + QStringLiteral("\" created and selected."), true);
        return true;
    }

    if (kind == QLatin1String("signOut")) {
        if (error) { status(error); return true; }
        if (result["credentialReferenceDetached"].toBool()) {
            settings_.refreshSnapshot();
            if (shown) {
                gdrivePanel_->setFolders({});
                gdrivePanel_->setNotice({});
            }
        } else if (shown && !conflict_) {
            auto s = gdrivePanel_->settings();
            s["accountId"] = QString();
            s["accountName"] = QString();
            s["folderId"] = QString();
            s["folderName"] = QString();
            applySettings(s);
            gdrivePanel_->setFolders({});
            gdrivePanel_->setNotice({});
        }
        refreshCredentialHint();
        const auto revokeError = result["revokeError"].toObject();
        if (result["sharedGrantPreserved"].toBool()) {
            setupFeedback(QStringLiteral("Signed out of this destination. Google access was kept active because another Google Drive destination uses the same account."), true);
        } else if (result["revoked"].toBool()) {
            setupFeedback(QStringLiteral("Signed out. Google Drive access was revoked."), true);
        } else if (!revokeError.isEmpty()) {
            setupFeedback(QStringLiteral("Signed out locally, but couldn't revoke access on Google's servers (") +
                          revokeError["message"].toString() +
                          QStringLiteral("). You can remove put.gd in your Google Account under Security → Third-party apps & services."));
        } else {
            setupFeedback(QStringLiteral("Signed out."), true);
        }
        return true;
    }

    if (kind == QLatin1String("testDestination") && shown && currentTest) {
        if (error.code == QLatin1String("gdrive_folder_unavailable") || error.code == QLatin1String("gdrive_folder_required")) {
            gdrivePanel_->setNotice(error.message, true);
        } else if (!error) {
            gdrivePanel_->setNotice({});
            const QString liveFolderName = result["folderName"].toString();
            auto s = gdrivePanel_->settings();
            if (!s["folderId"].toString().isEmpty() && !liveFolderName.isEmpty() && s["folderName"].toString() != liveFolderName) {
                s["folderName"] = liveFolderName;
                applySettings(s);
            }
        }
    }
    return false;
}

void SettingsWindow::gdriveCommand(const QJsonObject& params, std::function<void(Error, QJsonObject)> reply) {
    const auto action = params["action"].toString();
    const auto shown = [this](QWidget* widget) { return widget && widget->isVisibleTo(destinationPage_); };
    const auto usable = [&shown](QWidget* widget) { return shown(widget) && widget->isEnabled(); };
    const Error unavailable{QStringLiteral("control_unavailable"),
                            QStringLiteral("That control isn't shown or can't be used for this destination right now."), {}};
    if (!destinationPage_ || !destinationPage_->isVisible()) {
        reply({QStringLiteral("ui_view_closed"), QStringLiteral("Open Destinations before driving it."), {}}, {});
        return;
    }
    if (QApplication::activeModalWidget()) { reply(unavailable, {}); return; }

    if (action == QLatin1String("add")) {
        if (!usable(addDestination_)) { reply(unavailable, {}); return; }
        const auto count = profile_->count();
        addS3Profile(QStringLiteral("Google Drive"), params["label"].toString(), gdrive::providerId);
        if (profile_->count() == count) {
            reply({QStringLiteral("profile_limit"), QStringLiteral("The destination could not be added."), {}}, {});
            return;
        }
        queueEdit(profileLabel_);
    } else {
        const auto requested = params["profileId"].toString();
        if (!requested.isEmpty() && requested != profileId_->text()) {
            const int index = profile_->findData(requested);
            if (index < 0) {
                reply({QStringLiteral("profile_not_found"), QStringLiteral("No destination has this ID."), {}}, {});
                return;
            }
            if (!usable(destinationList_)) { reply(unavailable, {}); return; }
            profile_->setCurrentIndex(index);
        }
    }

    if (profileIndex_ < 0 || providerType_->currentData().toString() != gdrive::providerId) {
        reply({QStringLiteral("gdrive_not_selected"),
               QStringLiteral("Select a Google Drive destination in Destinations first, or name it with profileId."), {}}, {});
        return;
    }

    const auto press = [&](const char* name) -> bool {
        auto* button = findControl<QPushButton*>(name);
        if (!usable(button)) return false;
        button->click();
        return true;
    };

    if (action == QLatin1String("set")) {
        const auto field = params["field"].toString();
        const auto value = params["value"].toString();
        if (field == QLatin1String("folderId")) {
            auto* combo = findControl<QComboBox*>("gdriveFolder");
            if (!usable(combo) || !gdrivePanel_->setFolderById(value)) { reply(unavailable, {}); return; }
            dirty();
            queueEdit(gdrivePanel_, "/profiles/{profile}/settings");
        } else if (field == QLatin1String("shareByDefault")) {
            if (value != QLatin1String("true") && value != QLatin1String("false")) {
                reply({QStringLiteral("invalid_request"), QStringLiteral("shareByDefault must be true or false."), {}}, {});
                return;
            }
            auto* radio = findControl<QRadioButton*>(value == QLatin1String("true") ? "gdriveCreateShareLink" : "gdriveKeepPrivate");
            if (!usable(radio)) { reply(unavailable, {}); return; }
            radio->click();
        } else if (field == QLatin1String("connectTimeoutMs") || field == QLatin1String("requestTimeoutMs")) {
            if (!setupJobs_.isEmpty() || !usable(gdrivePanel_)) { reply(unavailable, {}); return; }
            bool ok = false;
            const int ms = value.toInt(&ok);
            const int maxMs = field == QLatin1String("connectTimeoutMs") ? 120000 : 3600000;
            if (!ok || ms < 1000 || ms > maxMs) {
                reply({QStringLiteral("invalid_request"),
                       QStringLiteral("Timeout must be an integer between 1000 and %1 milliseconds.").arg(maxMs), {}}, {});
                return;
            }
            auto s = gdrivePanel_->settings();
            s[field] = ms;
            gdrivePanel_->setSettings(s);
            dirty();
            queueEdit(gdrivePanel_, "/profiles/{profile}/settings");
        } else {
            reply({QStringLiteral("invalid_request"), QStringLiteral("Unsupported Google Drive field."), {}}, {});
            return;
        }
    } else if (action == QLatin1String("createFolder")) {
        if (!usable(findControl<QPushButton*>("gdriveCreateFolder"))) { reply(unavailable, {}); return; }
        const QString name = params["name"].toString().trimmed();
        if (name.isEmpty()) { reply({QStringLiteral("invalid_request"), QStringLiteral("Folder name is required."), {}}, {}); return; }
        if (admitSetup()) beginSetup("createFolder", {{"name", name}});
    } else if (action == QLatin1String("customClient")) {
        auto* toggle = findControl<QPushButton*>("gdriveUseCustomClient");
        if (!usable(toggle)) { reply(unavailable, {}); return; }
        if (toggle->isChecked() != (params["value"].toString() == QLatin1String("show"))) toggle->click();
    } else if (action == QLatin1String("store")) {
        auto* button = findControl<QPushButton*>("storeCredentials");
        if (!usable(button) || !gdrivePanel_->hasTypedSecrets()) { reply(unavailable, {}); return; }
        button->click();
    } else {
        static const QHash<QString, const char*> buttons{
            {QStringLiteral("signIn"), "gdriveSignIn"},
            {QStringLiteral("cancelSignIn"), "gdriveCancelSignIn"},
            {QStringLiteral("openBrowser"), "gdriveRetryBrowser"},
            {QStringLiteral("signOut"), "gdriveSignOut"},
            {QStringLiteral("refreshFolders"), "gdriveRefreshFolders"},
            {QStringLiteral("clearClient"), "gdriveClearClient"},
            {QStringLiteral("test"), "testDestination"},
            {QStringLiteral("unlock"), "unlockCredentials"}};
        if (buttons.contains(action) && !press(buttons.value(action))) { reply(unavailable, {}); return; }
    }

    auto state = gdrivePanel_->state();
    state["profileId"] = profileId_->text();
    state["label"] = profileLabel_->text();
    state["saved"] = !selectedDestinationChanged() && !savePending();
    state["status"] = destinationStatus_ ? destinationStatus_->text() : QString();
    state["storedHint"] = credentialHint_->text();
    state["storeEnabled"] = usable(findControl<QPushButton*>("storeCredentials"));
    state["testEnabled"] = usable(findControl<QPushButton*>("testDestination"));
    state["setupRunning"] = !setupJobs_.isEmpty();
    reply({}, state);
}
}
