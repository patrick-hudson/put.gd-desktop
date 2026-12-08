// Destinations for Imgur and "Other uploads go to": the Imgur panel's setup steps (Check browser,
// Sign in, Sign out), the Other uploads card's choices and the link Add destination… makes
// once the new destination is saved, and ui.imgurDestination. Kept out of SettingsWindow.cpp; the
// form widgets live in ImgurPanel and OtherUploadsCard.
#include "SettingsWindow.h"
#include "EncryptedLinksPanel.h"
#include "ImgurPanel.h"
#include "OtherUploadsCard.h"
#include "Ui.h"
#include "core/ImageTypes.h"
#include "storage/imgur/ImgurCommon.h"
#include <QApplication>
#include <QComboBox>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QRadioButton>
#include "putgd/strings/settings.h"

namespace putgd {
namespace {
QJsonObject profileIn(const QJsonArray& profiles, const QString& id) {
    for (const auto& value : profiles)
        if (value.toObject().value("id").toString() == id) return value.toObject();
    return {};
}
}

void SettingsWindow::refreshOtherUploads() {
    if (!otherUploads_) return;
    const auto profile = profileIndex_ >= 0 ? editedProfile() : QJsonObject{};
    const bool show = !profile.isEmpty() && OtherUploadsCard::takesOnlySomeTypes(profile);
    otherUploads_->setVisible(show);
    if (!show) return;
    // Only destinations the file holds: a link must name a saved destination (Settings::validate).
    // What each can make of the uploads it would take: its provider's report, else the types known.
    const auto providers = settings_.diagnostics().value("capabilities").toObject().value("providers").toObject();
    QList<OtherUploadsCard::Choice> choices;
    for (const auto& value : draft_["profiles"].toArray()) {
        const auto other = value.toObject();
        const auto id = other.value("id").toString();
        if (!acceptedHas(id) || !OtherUploadsCard::eligible(profile, other)) continue;
        const auto label = other.value("label").toString().trimmed();
        const bool encrypts = EncryptedLinksPanel::typeUnavailable(other, providers).isEmpty();
        const auto caps = providers.value(other.value("provider").toString()).toObject();
        const bool albums = caps.contains("pages") ? caps.value("pages").toBool() && encrypts : encrypts;
        choices.append({id, label.isEmpty() ? id : label, encrypts, albums});
    }
    // The types the destination takes, as its provider reports them (ProviderCapabilities::acceptedTypes).
    const auto accepted = ImgurPanel::handles(profile.value("provider").toString()) ? imgur::acceptedTypes() : destinationrules::imageTypes();
    const auto host = profileLabel_->text().trimmed();
    otherUploads_->setChoices(host.isEmpty() ? profile.value("id").toString() : host, accepted, choices, profile.value("otherUploads").toString());
}

// A destination added from Add destination… becomes where the other uploads go once the
// file holds both, as if the user had then chosen it: an add that was cancelled, removed or can't
// take every type links nothing. Judged on the destinations as the file has them now, and only the
// host's otherUploads is saved: the rest of it is left as the file has it, never the form's copy.
void SettingsWindow::finishOtherUploadsLink() {
    if (linkHost_.isEmpty()) return;
    if (profileIn(draft_["profiles"].toArray(), linkHost_).isEmpty() || profileIn(draft_["profiles"].toArray(), linkNew_).isEmpty()) { linkHost_.clear(); linkNew_.clear(); return; }
    const auto accepted = acceptedDocument()["profiles"].toArray();
    const auto host = profileIn(accepted, linkHost_), added = profileIn(accepted, linkNew_);
    if (host.isEmpty() || added.isEmpty()) return;
    const auto hostId = std::exchange(linkHost_, {}), newId = std::exchange(linkNew_, {});
    if (!OtherUploadsCard::takesOnlySomeTypes(host) || !OtherUploadsCard::eligible(host, added)) return;
    auto profiles = draft_["profiles"].toArray();
    int index = -1;
    for (int i = 0; i < profiles.size(); ++i)
        if (profiles[i].toObject().value("id").toString() == hostId) index = i;
    if (index >= 0) {
        auto shown = profiles[index].toObject();
        shown["otherUploads"] = newId;
        profiles[index] = shown;
        draft_["profiles"] = profiles;
    }
    dirty();
    if (index >= 0 && index == profileIndex_) queueEdit(otherUploads_, "/profiles/{profile}/otherUploads");
    else {
        SaveOperation op;
        op.kind = SaveOperation::Kind::Fields;
        op.key = "destination:" + hostId;
        op.id = hostId;
        op.profile = host;
        op.profile["otherUploads"] = newId;
        op.values["otherUploads"] = newId;
        op.controls["otherUploads"] = otherUploads_;
        for (const auto& queued : std::as_const(saveQueue_))
            if (queued.key == op.key) { op = merged(queued, op); break; }
        enqueue(std::move(op));
        drainSaves();
    }
    refreshOtherUploads();
    refreshDestinationList();
    updateCaptureInheritance();
    emit viewStateChanged();
}

bool SettingsWindow::imgurSetupFinished(const QJsonObject& job, const QJsonObject& data, const Error& error, bool currentTest) {
    const auto profileId = job["profileId"].toString();
    const auto kind = job["kind"].toString();
    if (!ImgurPanel::handles(profileIn(draft_["profiles"].toArray(), profileId).value("provider").toString())) return false;
    const bool onScreen = profileId == profileId_->text() && ImgurPanel::handles(providerType_->currentData().toString());
    const auto result = data["result"].toObject();
    if (onScreen) imgurPanel_->setBusy(ImgurPanel::Busy::None);
    // The test's answer is the shared one: its message and the row's state follow every destination's.
    if (kind == QLatin1String("testDestination")) return false;
    // An answer for the account or browser the form no longer has says nothing about the one it has.
    const bool shown = onScreen && currentTest;
    if (onScreen && !currentTest) {
        setupFeedback(kind == QLatin1String("connectAccount") ? putgd::strings::settings::settings_imgur::the_account_browser_changed_you()
                    : kind == QLatin1String("signOut") ? putgd::strings::settings::settings_imgur::out_of_the_browser_profile()
                    : putgd::strings::settings::settings_imgur::the_account_browser_changed_during());
        return true;
    }
    const auto signedIn = [&](bool yes) { if (shown) imgurPanel_->setSignIn(yes ? ImgurPanel::SignIn::SignedIn : ImgurPanel::SignIn::SignedOut); };
    if (kind == QLatin1String("inspectAccount")) {
        if (shown && result.contains("browsers")) imgurPanel_->setBrowsers(result["browsers"].toArray());
        if (result.contains("signedIn")) signedIn(result["signedIn"].toBool());
        if (error) {
            if (error.code == QLatin1String("imgur_sign_in_required")) signedIn(false);
            if (shown) imgurPanel_->setCheckResult(error.message, true);
            status(error);
            return true;
        }
        // Which browser and why, then what the page showed.
        QString text = ImgurPanel::browserChoiceText(result) + QStringLiteral(" ");
        if (result["checkAsked"].toBool()) text += QStringLiteral("Imgur's upload page opened, and Imgur is asking to check that a person is uploading. Your next upload opens a window for it");
        else if (!result["pageReady"].toBool()) text += QStringLiteral("The browser started, but Imgur's upload page didn't get ready");
        else text += QStringLiteral("Imgur's upload page opened");
        if (!result["checkAsked"].toBool() && result["pageReady"].toBool() && result.contains("signedIn")) text += result["signedIn"].toBool() ? putgd::strings::settings::settings_imgur::in() : putgd::strings::settings::settings_imgur::in_2();
        text += QStringLiteral(". Nothing was uploaded.");
        const bool usable = result["pageReady"].toBool() || result["checkAsked"].toBool();
        if (shown) imgurPanel_->setCheckResult(text, !usable);
        setupFeedback(text, usable);
        return true;
    }
    if (kind == QLatin1String("connectAccount")) {
        if (error) {
            status(error);
            return true;
        }
        signedIn(result["signedIn"].toBool());
        if (result["signedIn"].toBool()) setupFeedback(putgd::strings::settings::settings_imgur::in_to_imgur(), true);
        else setupFeedback(putgd::strings::settings::settings_imgur::the_browser_window_closed_before());
        return true;
    }
    if (kind == QLatin1String("signOut")) {
        if (error) { status(error); return true; }
        signedIn(false);
        setupFeedback(result["profileRemoved"].toBool() ? putgd::strings::settings::settings_imgur::out_put_gd_deleted_destinations()
                                                         : putgd::strings::settings::settings_imgur::out_there_was_no_browser(), true);
        return true;
    }
    return false;
}

// ui.imgurDestination: the Imgur form as a person uses it. Settings values and button presses
// only; Imgur takes no credentials, and signing in happens in the browser window Sign in opens.
// setOtherUploads and addOtherUploads drive the "Other uploads go to" card of any destination that
// shows it (a custom uploader that takes Images only too).
void SettingsWindow::imgurCommand(const QJsonObject& params, std::function<void(Error, QJsonObject)> reply) {
    const auto action = params["action"].toString();
    const auto shown = [this](QWidget* widget) { return widget && widget->isVisibleTo(destinationPage_); };
    const auto usable = [&shown](QWidget* widget) { return shown(widget) && widget->isEnabled(); };
    const Error unavailable{"control_unavailable", putgd::strings::settings::settings_imgur::that_control_isnt_shown_cant(), {}};
    if (!destinationPage_ || !destinationPage_->isVisible()) { reply({"ui_view_closed", putgd::strings::settings::settings_imgur::open_destinations_before_driving_it(), {}}, {}); return; }
    if (QApplication::activeModalWidget()) { reply(unavailable, {}); return; }
    if (action == QLatin1String("add")) {
        if (!usable(addDestination_)) { reply(unavailable, {}); return; }
        const auto count = profile_->count();
        addS3Profile(QStringLiteral("Imgur"), params["label"].toString(), QStringLiteral("imgur"));
        if (profile_->count() == count) { reply({"profile_limit", putgd::strings::settings::settings_imgur::the_destination_could_be_added(), {}}, {}); return; }
        queueEdit(profileLabel_);
    } else {
        const auto requested = params["profileId"].toString();
        if (!requested.isEmpty() && requested != profileId_->text()) {
            const int index = profile_->findData(requested);
            if (index < 0) { reply({"profile_not_found", putgd::strings::settings::settings_imgur::no_destination_has_id(), {}}, {}); return; }
            if (!usable(destinationList_)) { reply(unavailable, {}); return; }
            profile_->setCurrentIndex(index);
        }
    }
    const bool links = action == QLatin1String("setOtherUploads") || action == QLatin1String("addOtherUploads");
    if (profileIndex_ < 0 || (!links && !ImgurPanel::handles(providerType_->currentData().toString()))) {
        reply({"imgur_not_selected", putgd::strings::settings::settings_imgur::select_an_imgur_destination_in(), {}}, {});
        return;
    }
    if (links && !shown(otherUploads_)) {
        reply({"other_uploads_unavailable", putgd::strings::settings::settings_imgur::destination_takes_every_type_of(), {}}, {});
        return;
    }
    if (action == QLatin1String("set")) {
        const auto field = params["field"].toString(), value = params["value"].toString();
        if (field == QLatin1String("account")) {
            auto* radio = findControl<QRadioButton*>(value == QLatin1String("signedIn") ? "imgurSignedIn" : "imgurAnonymous");
            if (!usable(radio)) { reply(unavailable, {}); return; }
            radio->click();
        } else if (field == QLatin1String("browser")) {
            // The first choice of that kind in the picker, as a person would pick it.
            auto* box = findControl<QComboBox*>("imgurBrowser");
            int index = -1;
            for (int i = 0; box && i < box->count() && index < 0; ++i)
                if (box->itemData(i).toJsonObject().value("kind").toString() == value) index = i;
            if (index < 0 || !usable(box)) { reply(unavailable, {}); return; }
            box->setCurrentIndex(index);
            emit box->activated(index);
        } else if (field == QLatin1String("browserPath")) {
            auto* edit = findControl<QLineEdit*>("imgurBrowserPath");
            if (!usable(edit)) { reply(unavailable, {}); return; }
            edit->setText(value);
            emit edit->editingFinished();
        } else {
            reply({"invalid_request", putgd::strings::settings::settings_imgur::imgur_sets_account_browser_browserpath(), {}}, {});
            return;
        }
    } else if (action == QLatin1String("setOtherUploads")) {
        auto* box = findControl<QComboBox*>("otherUploads");
        const int index = box ? box->findData(params["otherUploads"].toString()) : -1;
        if (index < 0) { reply({"invalid_request", putgd::strings::settings::settings_imgur::otheruploads_names_a_destination_one(), {}}, {}); return; }
        if (!usable(box)) { reply(unavailable, {}); return; }
        box->setCurrentIndex(index);
        emit box->activated(index);
    } else if (action == QLatin1String("addOtherUploads")) {
        // Add destination… then the add menu's choice, as a person picks them.
        if (!usable(addDestination_)) { reply(unavailable, {}); return; }
        const auto type = params["provider"].toString();
        QString name;
        for (const auto& known : destinationTypes()) if (known.id == type) name = known.defaultName;
        if (name.isEmpty() || type == QLatin1String("imgur")) { reply({"invalid_request", putgd::strings::settings::settings_imgur::provider_is_a_destination_type(), {}}, {}); return; }
        const auto host = profileId_->text();
        const auto count = profile_->count();
        addS3Profile(name, params["label"].toString(), type);
        if (profile_->count() == count) { reply({"profile_limit", putgd::strings::settings::settings_imgur::the_destination_could_be_added(), {}}, {}); return; }
        linkHost_ = host;
        linkNew_ = profileId_->text();
        queueEdit(profileLabel_);
        // The new destination is shown now; what the link will be is said for it.
        reply({}, {{"profileId", linkNew_}, {"otherUploadsFor", host}, {"linked", false}});
        return;
    } else if (action == QLatin1String("test")) {
        auto* button = findControl<QPushButton*>("testDestination");
        if (!usable(button)) { reply(unavailable, {}); return; }
        button->click();
    } else if (action == QLatin1String("check") || action == QLatin1String("signIn") || action == QLatin1String("signOut")) {
        auto* button = findControl<QPushButton*>(action == QLatin1String("check") ? "imgurCheckBrowser" : action == QLatin1String("signIn") ? "imgurSignInButton" : "imgurSignOutButton");
        if (!usable(button)) { reply(unavailable, {}); return; }
        button->click();
    } else if (action != QLatin1String("inspect") && action != QLatin1String("add")) {
        reply({"invalid_request", putgd::strings::settings::settings_imgur::unknown_action(), {}}, {});
        return;
    }
    QJsonObject state = ImgurPanel::handles(providerType_->currentData().toString()) ? imgurPanel_->state() : QJsonObject{{"provider", providerType_->currentData().toString()}};
    state["profileId"] = profileId_->text();
    state["label"] = profileLabel_->text();
    state["otherUploads"] = otherUploads_->state();
    if (!linkHost_.isEmpty()) state["pendingOtherUploads"] = QJsonObject{{"for", linkHost_}, {"profileId", linkNew_}};
    state["saved"] = !selectedDestinationChanged() && !savePending();
    state["setupRunning"] = setupAccepting_ > 0 || !setupJobs_.isEmpty();
    state["status"] = destinationStatus_ ? destinationStatus_->text() : QString();
    reply({}, state);
}
}
