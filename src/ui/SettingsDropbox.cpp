// Destinations for Dropbox (#2359): browser OAuth2 PKCE sign-in flow, folder refresh/create,
// account-change guard, sign-out before removal, and ui.dropboxDestination.
// Kept out of SettingsWindow.cpp; the form widgets live in DropboxPanel.
#include "SettingsWindow.h"
#include "DropboxPanel.h"
#include "Ui.h"
#include "platform/HostOpen.h"
#include "storage/dropbox/DropboxCommon.h"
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
void SettingsWindow::dropboxSignInEvent(const QString& setupId, const QUrl& url) {
    if (!dropboxPanel_ || providerType_->currentData().toString() != dropbox::providerId) return;
    QJsonObject job;
    for (const auto& value : std::as_const(setupJobs_))
        if (value.toObject()["setupId"] == setupId) job = value.toObject();
    if (job["kind"] != QLatin1String("connectAccount") || job["profileId"] != profileId_->text()) return;
    if (dropboxSignInSetup_.isEmpty()) {
        dropboxSignInSetup_ = setupId;
        dropboxAdoptedSetup_ = setupId;
        if (dropboxPanel_->signIn() == DropboxPanel::SignIn::Idle)
            dropboxPanel_->setSignIn(DropboxPanel::SignIn::Starting);
    }
    if (setupId != dropboxSignInSetup_ || url.isEmpty() ||
        dropboxPanel_->signIn() == DropboxPanel::SignIn::Waiting ||
        dropboxPanel_->signIn() == DropboxPanel::SignIn::BrowserFailed)
        return;
    const auto settings = dropboxPanel_->settings();
    if (!dropbox::authUrlAllowed(url, settings)) return;
    dropboxPanel_->setSignIn(DropboxPanel::SignIn::Waiting, url);
    if (dropboxAdoptedSetup_ != setupId) openDropboxBrowser();
    emit viewStateChanged();
}

void SettingsWindow::openDropboxBrowser() {
    if (!dropboxPanel_ || !dropboxPanel_->signInUrl().isValid()) return;
    const auto settings = dropboxPanel_->settings();
    if (!dropbox::authUrlAllowed(dropboxPanel_->signInUrl(), settings)) return;
    const auto id = dropboxSignInSetup_;
    host::openLink(dropboxPanel_->signInUrl(), [guard = QPointer<SettingsWindow>(this), id](const QJsonObject& result) {
        if (!guard || guard->dropboxSignInSetup_ != id ||
            guard->dropboxPanel_->signIn() == DropboxPanel::SignIn::Idle)
            return;
        guard->dropboxPanel_->setSignIn(result["opened"].toBool()
                                            ? DropboxPanel::SignIn::Waiting
                                            : DropboxPanel::SignIn::BrowserFailed);
        emit guard->viewStateChanged();
    });
}

void SettingsWindow::cancelDropboxSignIn() {
    if (dropboxSignInSetup_.isEmpty()) {
        if (dropboxPanel_->signIn() != DropboxPanel::SignIn::Idle) dropboxCancelPending_ = true;
        dropboxPanel_->setSignIn(DropboxPanel::SignIn::Idle);
        emit viewStateChanged();
        return;
    }
    settings_.request("setup.cancel", {{"id", dropboxSignInSetup_}}, this, [this](Error e, QJsonObject) {
        if (e) status(e);
    });
}

void SettingsWindow::revokeDropboxBeforeRemoving(const QString& profileId) {
    const auto proceed = [guard = QPointer<SettingsWindow>(this), profileId](bool confirmed, bool sharedPreserved) {
        if (!guard) return;
        const int index = guard->profile_->findData(profileId);
        if (index < 0) return;
        if (guard->profile_->currentIndex() != index) guard->profile_->setCurrentIndex(index);
        if (guard->profileId_->text() != profileId) return;
        guard->dropboxRemoving_ = profileId;
        if (auto* remove = guard->findControl<QPushButton*>("removeDestination")) remove->click();
        if (!confirmed && !sharedPreserved) {
            guard->setupFeedback(QStringLiteral(
                "Removed locally, but couldn't confirm that Dropbox revoked access. "
                "You can disconnect put.gd in Dropbox under Settings → Connected apps."));
        }
    };
    setupFeedback(QString::fromUtf8("Signing out of Dropbox…"));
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

bool SettingsWindow::dropboxSetupFinished(const QJsonObject& job, const QJsonObject& data, const Error& error, bool currentTest) {
    const auto profileId = job["profileId"].toString();
    const auto kind = job["kind"].toString();
    auto profiles = draft_["profiles"].toArray();
    int index = -1;
    for (int i = 0; i < profiles.size(); ++i)
        if (profiles[i].toObject()["id"] == profileId) index = i;
    const auto provider = index >= 0 ? profiles[index].toObject()["provider"].toString() : QString();
    if (provider != dropbox::providerId) return false;

    const bool shown = profileId == profileId_->text() && providerType_->currentData().toString() == dropbox::providerId;
    const auto result = data["result"].toObject();

    const auto applySettings = [&](const QJsonObject& updated) -> bool {
        if (!shown || conflict_) return false;
        dropboxPanel_->setSettings(updated);
        dirty();
        queueEdit(dropboxPanel_, "/profiles/{profile}/settings");
        refreshDestinationList();
        return true;
    };

    if (kind == QLatin1String("connectAccount")) {
        if (data["setupId"] == dropboxSignInSetup_ || job["setupId"] == dropboxSignInSetup_)
            dropboxSignInSetup_.clear();
        if (shown) dropboxPanel_->setSignIn(DropboxPanel::SignIn::Idle);
        if (error.code == QLatin1String("dropbox_signin_cancelled")) {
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
        auto s = dropboxPanel_->settings();
        const QString oldAccountId = s["accountId"].toString();
        const bool accountChanged = !oldAccountId.isEmpty() && !newAccountId.isEmpty() && oldAccountId != newAccountId;
        s["accountId"] = newAccountId;
        s["accountName"] = newAccountName;
        if (accountChanged) {
            s["folderPath"] = QString();
            s["folderName"] = QString();
        }
        applySettings(s);
        dropboxPanel_->setFolders(result["folders"].toArray());
        dropboxPanel_->setNotice({});
        refreshCredentialHint();

        const auto warning = result["revokeWarning"].toString();
        if (accountChanged) {
            setupFeedback(QStringLiteral("Signed in as ") + newAccountName +
                          QStringLiteral(". Switched Dropbox account, so the upload folder was reset to App folder (/Apps/put.gd)."));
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
        auto s = dropboxPanel_->settings();
        const QString liveAccountId = result["accountId"].toString();
        const QString liveAccountName = result["accountName"].toString(result["accountEmail"].toString(liveAccountId));
        bool changed = false;
        if (!liveAccountId.isEmpty() && s["accountId"].toString() != liveAccountId) {
            if (!s["accountId"].toString().isEmpty()) {
                s["folderPath"] = QString();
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
        if (!s["folderPath"].toString().isEmpty() && result["folderValid"].toBool() &&
            !liveFolderName.isEmpty() && s["folderName"].toString() != liveFolderName) {
            s["folderName"] = liveFolderName;
            changed = true;
        }
        if (changed) applySettings(s);
        dropboxPanel_->setFolders(result["folders"].toArray());
        if (!s["folderPath"].toString().isEmpty() && !result["folderValid"].toBool()) {
            dropboxPanel_->setNotice(
                QStringLiteral("The selected Dropbox folder is no longer available. Choose App folder (/Apps/put.gd), another subfolder, or select New folder…"),
                true);
        } else {
            dropboxPanel_->setNotice({});
        }
        setupFeedback(QStringLiteral("Dropbox folders refreshed."), true);
        return true;
    }

    if (kind == QLatin1String("createFolder")) {
        if (error) { status(error); return true; }
        if (!shown || conflict_) {
            setupFeedback(QStringLiteral("Folder created for the original destination. Select it again to apply."));
            return true;
        }
        const QString newPath = result["folderPath"].toString();
        const QString newName = result["folderName"].toString();
        if (!newPath.isEmpty()) {
            dropboxPanel_->selectFolder(newPath, newName);
            auto s = dropboxPanel_->settings();
            s["folderPath"] = newPath;
            s["folderName"] = newName;
            applySettings(s);
            dropboxPanel_->setNotice({});
        }
        setupFeedback(QStringLiteral("Folder \"") + newName + QStringLiteral("\" created and selected."), true);
        return true;
    }

    if (kind == QLatin1String("signOut")) {
        if (error) { status(error); return true; }
        if (result["credentialReferenceDetached"].toBool()) {
            settings_.refreshSnapshot();
            if (shown) {
                dropboxPanel_->setFolders({});
                dropboxPanel_->setNotice({});
            }
        } else if (shown && !conflict_) {
            auto s = dropboxPanel_->settings();
            s["accountId"] = QString();
            s["accountName"] = QString();
            s["folderPath"] = QString();
            s["folderName"] = QString();
            applySettings(s);
            dropboxPanel_->setFolders({});
            dropboxPanel_->setNotice({});
        }
        refreshCredentialHint();
        const auto revokeError = result["revokeError"].toObject();
        if (result["sharedGrantPreserved"].toBool()) {
            setupFeedback(QStringLiteral("Signed out of this destination. Dropbox access was kept active because another Dropbox destination uses the same account."), true);
        } else if (result["revoked"].toBool()) {
            setupFeedback(QStringLiteral("Signed out. Dropbox access was revoked."), true);
        } else if (!revokeError.isEmpty()) {
            setupFeedback(QStringLiteral("Signed out locally, but couldn't revoke access on Dropbox's servers (") +
                          revokeError["message"].toString() +
                          QStringLiteral("). You can disconnect put.gd in Dropbox under Settings → Connected apps."));
        } else {
            setupFeedback(QStringLiteral("Signed out."), true);
        }
        return true;
    }

    if (kind == QLatin1String("testDestination") && shown && currentTest) {
        if (error.code == QLatin1String("dropbox_folder_unavailable")) {
            dropboxPanel_->setNotice(error.message, true);
        } else if (!error) {
            dropboxPanel_->setNotice({});
            const QString liveFolderName = result["folderName"].toString();
            auto s = dropboxPanel_->settings();
            if (!s["folderPath"].toString().isEmpty() && !liveFolderName.isEmpty() && s["folderName"].toString() != liveFolderName) {
                s["folderName"] = liveFolderName;
                applySettings(s);
            }
        }
    }
    return false;
}

void SettingsWindow::dropboxCommand(const QJsonObject& params, std::function<void(Error, QJsonObject)> reply) {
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
        addS3Profile(QStringLiteral("Dropbox"), params["label"].toString(), dropbox::providerId);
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

    if (profileIndex_ < 0 || providerType_->currentData().toString() != dropbox::providerId) {
        reply({QStringLiteral("dropbox_not_selected"),
               QStringLiteral("Select a Dropbox destination in Destinations first, or name it with profileId."), {}}, {});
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
        if (field == QLatin1String("folderPath")) {
            auto* combo = findControl<QComboBox*>("dropboxFolder");
            if (!usable(combo) || !dropboxPanel_->setFolderByPath(value)) { reply(unavailable, {}); return; }
            dirty();
            queueEdit(dropboxPanel_, "/profiles/{profile}/settings");
        } else if (field == QLatin1String("shareByDefault")) {
            if (value != QLatin1String("true") && value != QLatin1String("false")) {
                reply({QStringLiteral("invalid_request"), QStringLiteral("shareByDefault must be true or false."), {}}, {});
                return;
            }
            auto* radio = findControl<QRadioButton*>(value == QLatin1String("true") ? "dropboxCreateShareLink" : "dropboxKeepPrivate");
            if (!usable(radio)) { reply(unavailable, {}); return; }
            radio->click();
        } else if (field == QLatin1String("connectTimeoutMs") || field == QLatin1String("requestTimeoutMs")) {
            if (!setupJobs_.isEmpty() || !usable(dropboxPanel_)) { reply(unavailable, {}); return; }
            bool ok = false;
            const int ms = value.toInt(&ok);
            const int maxMs = field == QLatin1String("connectTimeoutMs") ? 120000 : 3600000;
            if (!ok || ms < 1000 || ms > maxMs) {
                reply({QStringLiteral("invalid_request"),
                       QStringLiteral("Timeout must be an integer between 1000 and %1 milliseconds.").arg(maxMs), {}}, {});
                return;
            }
            auto s = dropboxPanel_->settings();
            s[field] = ms;
            dropboxPanel_->setSettings(s);
            dirty();
            queueEdit(dropboxPanel_, "/profiles/{profile}/settings");
        } else {
            reply({QStringLiteral("invalid_request"), QStringLiteral("Unsupported Dropbox field."), {}}, {});
            return;
        }
    } else if (action == QLatin1String("createFolder")) {
        if (!usable(findControl<QPushButton*>("dropboxCreateFolder"))) { reply(unavailable, {}); return; }
        const QString name = params["name"].toString().trimmed();
        if (name.isEmpty()) { reply({QStringLiteral("invalid_request"), QStringLiteral("Folder name is required."), {}}, {}); return; }
        if (admitSetup()) beginSetup("createFolder", {{"name", name}});
    } else if (action == QLatin1String("customClient")) {
        auto* toggle = findControl<QPushButton*>("dropboxUseCustomClient");
        if (!usable(toggle)) { reply(unavailable, {}); return; }
        if (toggle->isChecked() != (params["value"].toString() == QLatin1String("show"))) toggle->click();
    } else if (action == QLatin1String("store")) {
        auto* button = findControl<QPushButton*>("storeCredentials");
        if (!usable(button) || !dropboxPanel_->hasTypedSecrets()) { reply(unavailable, {}); return; }
        button->click();
    } else {
        static const QHash<QString, const char*> buttons{
            {QStringLiteral("signIn"), "dropboxSignIn"},
            {QStringLiteral("cancelSignIn"), "dropboxCancelSignIn"},
            {QStringLiteral("openBrowser"), "dropboxRetryBrowser"},
            {QStringLiteral("signOut"), "dropboxSignOut"},
            {QStringLiteral("refreshFolders"), "dropboxRefreshFolders"},
            {QStringLiteral("clearClient"), "dropboxClearClient"},
            {QStringLiteral("test"), "testDestination"},
            {QStringLiteral("unlock"), "unlockCredentials"}};
        if (buttons.contains(action) && !press(buttons.value(action))) { reply(unavailable, {}); return; }
    }

    auto state = dropboxPanel_->state();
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
