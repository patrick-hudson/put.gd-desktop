#include "ShortenersPanel.h"
#include "PreferenceRows.h"
#include "Ui.h"
#include "core/Shorteners.h"
#include "core/Settings.h"
#include "putgd/strings/settings.h"
#include "putgd/strings/core.h"
#include <QComboBox>
#include <QFormLayout>
#include <QEvent>
#include <QLabel>
#include <QListWidget>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QUuid>

namespace putgd {
namespace label = strings::settings::shorteners;
ShortenersPanel::ShortenersPanel(UiSession& session, Save saveDefinitions, QFormLayout* list, QFormLayout* form, const Row& row, QWidget* parent)
    : QObject(parent), session_(session), saveDefinitions_(std::move(saveDefinitions)), card_(PreferenceRows::sectionFor(form)) {
    heading_ = card_->findChild<QLabel*>(QString(), Qt::FindDirectChildrenOnly);
    empty_ = PreferenceRows::caption(label::no_services());
    list->addRow(empty_);
    saved_ = new QListWidget(parent);
    saved_->setObjectName("savedShorteners");
    saved_->setAccessibleName(label::saved());
    saved_->setFrameShape(QFrame::NoFrame);
    saved_->setItemDelegate(new Ui::NavigationDelegate(saved_));
    saved_->setMouseTracking(true);
    saved_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    saved_->setProperty("preferenceRowInset", true);
    Ui::transparentView(saved_);
    list->addRow(saved_);
    add_ = new QPushButton(label::add(), parent);
    add_->setObjectName("shortenerAdd");
    auto* footer = new QWidget;
    auto* buttons = new QHBoxLayout(footer);
    buttons->setContentsMargins(0, 0, 0, 0);
    buttons->addWidget(add_);
    buttons->addStretch();
    removed_ = PreferenceRows::caption(label::removed());
    removed_->hide();
    buttons->addWidget(removed_, 1);
    list->addRow(footer);
    service_ = Ui::choiceBox(parent);
    service_->setObjectName("shortenerService");
    for (const auto& service : shorteners::services()) service_->addItem(service.name, service.id);
    row(form, label::service(), service_, {});
    auto line = [parent](const QString& name, int limit) {
        auto* edit = new QLineEdit(parent);
        edit->setObjectName(name);
        edit->setMaxLength(limit);
        Ui::role(edit, "body");
        return edit;
    };
    label_ = line("shortenerLabel", 128);
    row(form, label::name(), label_, {});
    base_ = line("shortenerBase", 2048);
    baseRow_ = row(form, label::server(), base_, label::server_hint());
    domain_ = line("shortenerDomain", 253);
    domainRow_ = row(form, label::domain(), domain_, {});
    group_ = line("shortenerGroup", 128);
    groupRow_ = row(form, label::group(), group_, {});
    // Let validation see an overlong paste rather than silently storing its prefix.
    token_ = line("shortenerToken", 32767);
    card_->installEventFilter(this);
    token_->setEchoMode(QLineEdit::Password);
    token_->setInputMethodHints(Qt::ImhSensitiveData | Qt::ImhNoPredictiveText);
    tokenRow_ = row(form, label::token(), token_, label::key_hint());
    auto* actions = new QWidget(parent);
    actions->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto* layout = new QHBoxLayout(actions);
    actions->setProperty("preferenceRowInset", true);
    const auto inset = Ui::space(Ui::Space::l);
    layout->setContentsMargins(inset, Ui::space(Ui::Space::s), inset, Ui::space(Ui::Space::s));
    auto button = [&](const QString& name, const QString& text) {
        auto* b = new QPushButton(text, actions);
        b->setObjectName(name);
        b->setFixedHeight(Ui::scaled(Ui::Metric::control));
        layout->addWidget(b, 0, Qt::AlignVCenter);
        return b;
    };
    save_ = button("shortenerSave", label::save());
    Ui::role(save_, "primary");
    test_ = button("shortenerTest", label::test());
    unlock_ = button("shortenerUnlock", label::unlock());
    remove_ = button("shortenerRemove", label::remove());
    auto* cancel = button("shortenerCancel", label::cancel());
    layout->addStretch();
    Ui::responsiveColumns(layout, actions, 600);
    layout->setAlignment(Qt::AlignTop);
    form->addRow(actions);
    feedback_ = PreferenceRows::caption({});
    feedback_->setObjectName("shortenerFeedback");
    feedback_->setTextFormat(Qt::PlainText);
    form->addRow(feedback_);
    connect(cancel, &QPushButton::clicked, this, [this] { closeForm(); });
    connect(add_, &QPushButton::clicked, this, [this] { load({}); service_->setFocus(); });
    const auto select = [this](QListWidgetItem* item) {
        if (item && !busy_) load(item->data(Qt::UserRole).toString());
    };
    connect(saved_, &QListWidget::itemClicked, this, select);
    connect(saved_, &QListWidget::itemActivated, this, select);
    card_->hide();
    feedback_->hide();
    connect(service_, &QComboBox::activated, this, [this] {
        const auto* service = shorteners::service(service_->currentData().toString());
        base_->setText(service->base);
        token_->clear();
        feedback_->hide();
        group_->clear();
        domain_->clear();
        label_->setText(service->name);
        update();
    });
    for (auto* edit : {label_, base_, domain_, group_, token_})
        connect(edit, &QLineEdit::textEdited, this, [this, edit] {
            if (edit == base_) token_->clear();
            feedback_->hide();
            update();
        });
    connect(save_, &QPushButton::clicked, this, [this] { save(false); });
    connect(remove_, &QPushButton::clicked, this, [this] { save(true); });
    connect(test_, &QPushButton::clicked, this, [this] { setup("testShortener"); });
    connect(unlock_, &QPushButton::clicked, this, [this] { setup("unlockShortener"); });
    connect(&session_, &UiSession::shortenerStatusChanged, this, [this] { refresh(); });
    connect(&session_, &UiSession::accepted, this, [this] { refresh(); });
}

bool ShortenersPanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == card_ && event->type() == QEvent::Hide && !token_->text().isEmpty()) {
        token_->clear();
        update();
    }
    return false;
}
void ShortenersPanel::refresh() {
    const auto id = editing_.value("id").toString();
    const auto definitions = session_.document()["shorteners"].toArray();
    const QSignalBlocker block(saved_);
    saved_->clear();
    const auto states = session_.shortenerStatus();
    for (const auto& v : definitions) {
        const auto def = v.toObject();
        const auto* service = shorteners::service(def["service"].toString());
        if (!service) continue;
        const auto key = def["id"].toString();
        const auto status = states[key].toString();
        const auto text = status == "passed" ? (service->auth == shorteners::Auth::None ? label::reached() : label::passed())
                        : status == "locked" ? label::locked() : status == "failed" ? label::failed() : label::untested();
        auto* item = new QListWidgetItem(Ui::icon("open-external"), def["label"].toString(), saved_);
        item->setData(Qt::UserRole, key);
        item->setData(Ui::NavigationDelegate::SecondLineRole, service->name);
        item->setData(Ui::NavigationDelegate::TrailingRole, text);
        item->setData(Ui::NavigationDelegate::StatusToneRole, status == "failed" ? "error" :
                      status == "locked" ? "warning" : status == "passed" ? "success" : "secondary");
        item->setData(Qt::AccessibleDescriptionRole, service->name + " · " + text);
        if (id == key) saved_->setCurrentItem(item);
    }
    empty_->setVisible(!saved_->count());
    saved_->setVisible(saved_->count());
    if (saved_->count()) saved_->setFixedHeight(qMin(5, saved_->count()) * saved_->sizeHintForRow(0));
    if (!id.isEmpty() && editing_ != shorteners::find(session_.document(), id)) closeForm();
    update();
}
void ShortenersPanel::closeForm() {
    token_->clear();
    editing_ = {};
    saved_->setCurrentRow(-1);
    card_->hide();
    feedback_->hide();
}
void ShortenersPanel::load(const QString& id) {
    removed_->hide();
    editing_ = shorteners::find(session_.document(), id);
    if (id.isEmpty()) saved_->setCurrentRow(-1);
    if (heading_) heading_->setText(id.isEmpty() ? label::add() : label::edit());
    card_->show();
    service_->setCurrentIndex(qMax(0, service_->findData(editing_.value("service").toString())));
    const auto& service = shorteners::services().at(service_->currentIndex());
    label_->setText(editing_.value("label").toString(service.name));
    base_->setText(editing_.value("baseUrl").toString(service.base));
    domain_->setText(editing_.value("domain").toString());
    group_->setText(editing_.value("group").toString());
    token_->clear();
    feedback_->hide();
    update();
}
QJsonObject ShortenersPanel::definition() const {
    const auto& s = shorteners::services().at(service_->currentIndex());
    QJsonObject def{{"id", editing_.value("id").toString()}, {"label", label_->text().trimmed()},
                    {"service", s.id}, {"baseUrl", base_->text().trimmed()}};
    if (s.domain && !domain_->text().trimmed().isEmpty()) def["domain"] = domain_->text().trimmed();
    if (s.id == "bitly" && !group_->text().trimmed().isEmpty()) def["group"] = group_->text().trimmed();
    return def;
}
void ShortenersPanel::update() {
    const auto& s = shorteners::services().at(service_->currentIndex());
    const bool auth = s.auth != shorteners::Auth::None;
    const bool saved = !editing_.isEmpty() && definition() == editing_ && token_->text().isEmpty();
    baseRow_->setVisible(s.customBase);
    domainRow_->setVisible(s.domain);
    domain_->setPlaceholderText(s.id == "shortio" ? label::required() : label::optional());
    groupRow_->setVisible(s.id == "bitly");
    tokenRow_->setVisible(auth);
    token_->setPlaceholderText(s.auth == shorteners::Auth::Signature ? label::signature() : label::token());
    test_->setToolTip(auth ? label::test_hint() : label::reach_hint());
    unlock_->setVisible(auth && session_.shortenerStatus().value(editing_.value("id").toString()) == "locked");
    unlock_->setEnabled(saved);
    remove_->setVisible(!editing_.isEmpty());
    save_->setEnabled(!saved);
}
void ShortenersPanel::finish(const QString& text, bool error) {
    busy_ = false;
    saved_->setEnabled(true);
    add_->setEnabled(true);
    card_->setEnabled(true);
    if (!text.isEmpty()) {
        Ui::feedback(feedback_, text, error);
        feedback_->show();
    }
    update();
}
void ShortenersPanel::save(bool remove) {
    if (busy_) return;
    const auto token = remove ? QString{} : token_->text().trimmed();
    if (!remove && !token_->text().isEmpty() && !shorteners::validKey(token))
        return finish(label::invalid_key(), true);
    auto doc = session_.document().isEmpty() ? Settings::defaults() : session_.document();
    auto defs = doc.value("shorteners").toArray();
    auto def = definition();
    if (editing_.isEmpty()) def["id"] = QUuid::createUuid().toString(QUuid::Id128);
    const auto id = def["id"].toString();
    if (editing_ != shorteners::find(doc, id)) return finish(label::changed(), true);
    int index = 0;
    while (index < defs.size() && defs.at(index) != editing_) ++index;
    if (remove) defs.removeAt(index);
    else if (editing_.isEmpty()) defs.append(def);
    else defs.replace(index, def);
    busy_ = true;
    card_->setEnabled(false);
    saved_->setEnabled(false);
    add_->setEnabled(false);
    saveDefinitions_(defs, remove ? id : QString{}, [guard=QPointer<ShortenersPanel>(this), remove, id, token](Result result) {
        if (!guard) return;
        if (result.error) return guard->finish(result.error.message, true);
        if (remove) { guard->closeForm(); guard->removed_->show(); }
        else guard->load(id);
        guard->refresh();
        if (!remove && !token.isEmpty()) guard->setup("storeShortenerKey", token);
        else guard->finish(remove ? QString{} : label::saved_ok());
    });
}
void ShortenersPanel::setup(const QString& kind, const QString& token) {
    busy_ = true;
    card_->setEnabled(false);
    saved_->setEnabled(false);
    add_->setEnabled(false);
    Ui::feedback(feedback_, label::working());
    feedback_->show();
    QJsonObject params{{"profileId", editing_.value("id")}, {"expectedRevision", session_.revision()}};
    if (kind == "testShortener" && (definition() != editing_ || !token_->text().isEmpty())) {
        auto def = definition();
        if (editing_.isEmpty()) def["id"] = QUuid::createUuid().toString(QUuid::Id128);
        if (shorteners::retiredHost(def)) return finish(strings::core::shorteners::retired_host(), true);
        if (!shorteners::valid(def)) return finish(strings::core::shorteners::invalid(), true);
        params["profileId"] = def["id"];
        QJsonObject input{{"definition", def}};
        if (!token_->text().isEmpty()) {
            const auto typed = token_->text().trimmed();
            if (!shorteners::validKey(typed)) return finish(label::invalid_key(), true);
            input["token"] = typed;
        }
        params["input"] = input;
    } else if (!token.isEmpty()) params["input"] = QJsonObject{{"token", token}};
    session_.request("setup." + kind, params, this, [this, kind](Error e, QJsonObject job) {
        if (e) return finish(e.message, true);
        inspect(job["setupId"].toString(), kind);
    });
}
void ShortenersPanel::inspect(const QString& id, const QString& kind) {
    session_.request("setup.inspect", {{"id", id}}, this, [this, id, kind](Error e, QJsonObject job) {
        if (e) return finish(e.message, true);
        if (job["state"] == "running") {
            QTimer::singleShot(180, this, [this, id, kind] { inspect(id, kind); });
            return;
        }
        session_.refreshSnapshot();
        if (job["state"] != "completed") return finish(job["error"].toObject()["message"].toString(), true);
        if (kind == "testShortener")
            return finish(shorteners::services().at(service_->currentIndex()).auth == shorteners::Auth::None
                          ? label::reachable() : label::connected());
        finish(kind == "storeShortenerKey" ? label::saved_ok() : label::unlocked());
    });
}
}
