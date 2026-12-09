#include "Dialog.h"
#include "Ui.h"
#include "Theme.h"
#include "RoundedBox.h"

#include <QBoxLayout>
#include <QColorDialog>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QEvent>
#include <QGridLayout>
#include <QClipboard>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QShowEvent>
#include <QTextLayout>
#include <QWindow>
#include <algorithm>
#include <memory>
#include "putgd/strings/core.h"
#include "putgd/strings/ui.h"

namespace putgd::Ui {
namespace {
constexpr auto toneProperty = "uiDialogTone";

QColor edgeColor(DialogTone tone) {
    const auto& tokens = Theme::current();
    switch (tone) {
    case DialogTone::Warning: return tokens.warning;
    case DialogTone::Error: return tokens.danger;
    default: return tokens.accent;
    }
}

// Paints the card behind the dialog's own widgets and moves the window by its body.
class DialogFrame final : public QObject {
public:
    explicit DialogFrame(QDialog* dialog) : QObject(dialog), dialog_(dialog) { dialog->installEventFilter(this); }
protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (watched != dialog_) return false;
        if (event->type() == QEvent::Show && dialog_->testAttribute(Qt::WA_TranslucentBackground)) {
            // A scrolled body sits on the card: QScrollArea fills its widget with the window colour.
            for (auto* scroll : dialog_->findChildren<QScrollArea*>()) {
                transparentView(scroll);
                if (scroll->widget()) scroll->widget()->setAutoFillBackground(false);
            }
        }
        if (event->type() == QEvent::Paint && dialog_->testAttribute(Qt::WA_TranslucentBackground)) {
            QPainter painter(dialog_);
            paintDialogCard(painter, QRectF(dialog_->rect()), edgeColor(DialogTone(dialog_->property(toneProperty).toInt())));
        } else if (event->type() == QEvent::MouseButtonPress && dialog_->testAttribute(Qt::WA_TranslucentBackground)) {
            // No title bar to hold: the panel moves by its body, through the desktop's own move.
            auto* press = static_cast<QMouseEvent*>(event);
            if (press->button() == Qt::LeftButton && dialog_->windowHandle() && dialog_->windowHandle()->startSystemMove()) return true;
        }
        return false;
    }
private:
    QDialog* dialog_;
};

QString glyphName(DialogTone tone) {
    switch (tone) {
    case DialogTone::Warning: case DialogTone::Error: return QStringLiteral("alert");
    case DialogTone::Help: return QStringLiteral("info");
    default: return {};
    }
}
QColor glyphColor(DialogTone tone) {
    const auto& tokens = Theme::current();
    switch (tone) {
    case DialogTone::Warning: return tokens.warning;
    case DialogTone::Error: return tokens.danger;
    default: return tokens.accent;
    }
}

// QDialog centres a dialog on its parent before showEvent; the layout there resizes it, so
// centre put.gd's frameless card again on X11, where the window is exactly its widget. A
// Wayland compositor places windows itself, and a desktop-framed one is the window manager's.
void recentre(QDialog* dialog) {
    auto* parent = dialog->parentWidget();
    if (!parent || QGuiApplication::platformName() != QLatin1String("xcb") || !dialog->windowFlags().testFlag(Qt::FramelessWindowHint)) return;
    const auto centre = parent->window()->frameGeometry().center();
    QRect placed(centre - QPoint(dialog->width() / 2, dialog->height() / 2), dialog->size());
    // Never past the edges of the screen the parent is on.
    if (auto* screen = parent->window()->screen()) {
        const auto area = screen->availableGeometry();
        placed.moveLeft(std::max(area.left(), std::min(placed.left(), area.right() + 1 - placed.width())));
        placed.moveTop(std::max(area.top(), std::min(placed.top(), area.bottom() + 1 - placed.height())));
    }
    dialog->move(placed.topLeft());
}

// The message layout: an optional glyph beside the heading, the explanation
// below it, then the buttons on the right, safe choice first. One text column
// no wider than 420 scaled px (520 for help), its heading lines balanced. The text
// is set before the box is shown and stays as it is while shown.
class Message final : public QMessageBox {
public:
    Message(DialogTone tone, const QString& title, const QString& text, StandardButtons buttons, QWidget* parent)
        : QMessageBox(QMessageBox::NoIcon, title, text, buttons, parent), tone_(tone) {
        heading_->setObjectName(QStringLiteral("dialogHeading"));
        const auto name = glyphName(tone);
        if (!name.isEmpty()) {
            glyph_ = new QLabel(this);
            glyph_->setObjectName(QStringLiteral("dialogGlyph"));
            glyph_->setAccessibleName(tone == DialogTone::Help ? putgd::strings::ui::dialog::help() : tone == DialogTone::Error ? putgd::strings::ui::dialog::error() : putgd::strings::ui::dialog::warning());
        }
    }
    void setVisible(bool visible) override {
        // QMessageBox::setWindowModality sets the window flags again (Sheet or Dialog), and
        // callers set the modality after building the box: frame it again before it is shown.
        if (visible && !isVisible() && WindowHeader::customFrame()) {
            if (!windowFlags().testFlag(Qt::FramelessWindowHint)) setWindowFlag(Qt::FramelessWindowHint, true);
            setAttribute(Qt::WA_TranslucentBackground);
        }
        QMessageBox::setVisible(visible);
    }
protected:
    void keyPressEvent(QKeyEvent* event) override {
        // The text doesn't take the mouse (the card moves by it), so Copy takes the whole message;
        // QMessageBox does this only on Windows.
        if (event == QKeySequence::Copy) {
            const auto body = informativeText();
            QGuiApplication::clipboard()->setText(body.isEmpty() ? text() : text() + QLatin1Char('\n') + body);
            event->accept();
            return;
        }
        QMessageBox::keyPressEvent(event);
    }
    bool event(QEvent* event) override {
        // The glyph follows the scheme.
        if (glyph_ && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)) paintGlyph();
        return QMessageBox::event(event);
    }
    void showEvent(QShowEvent* event) override {
        QMessageBox::showEvent(event);
        auto* grid = qobject_cast<QGridLayout*>(layout());
        // The card's own heading: QMessageBox turns its label's word wrap off whenever the box is
        // narrower than its soft limit (half the screen, at most 500 px), which would cut a heading
        // a little wider than the column. Its label stays, hidden, for QMessageBox::text().
        if (auto* stock = findChild<QLabel*>("qt_msgbox_label")) stock->hide();
        auto* title = heading_;
        title->setText(text());
        auto* body = findChild<QLabel*>("qt_msgbox_informativelabel");
        auto* buttons = findChild<QDialogButtonBox*>();
        if (!grid || !title || !buttons) return;
        if (body && body->text().isEmpty()) body = nullptr;
        while (auto* item = grid->takeAt(0)) delete item;
        for (int row = 0; row < grid->rowCount(); ++row) { grid->setRowMinimumHeight(row, 0); grid->setRowStretch(row, 0); }
        grid->setSpacing(0);
        grid->setContentsMargins(space(Space::xl), space(Space::l) + space(Space::xs), space(Space::xl), space(Space::l));
        for (int column = 0; column < grid->columnCount(); ++column) { grid->setColumnMinimumWidth(column, 0); grid->setColumnStretch(column, 0); }
        title->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        int indent = 0;
        if (glyph_) {
            paintGlyph();
            const int size = scaled(20);
            indent = size + space(Space::s);
            grid->setColumnMinimumWidth(0, indent);
            // The glyph sits centred on the heading's first line.
            title->ensurePolished();
            const int drop = std::max(0, (title->fontMetrics().height() - size) / 2);
            glyph_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
            glyph_->setContentsMargins(0, drop, 0, 0);
            glyph_->setFixedSize(size, size + drop);
            grid->addWidget(glyph_, 0, 0, Qt::AlignLeft | Qt::AlignTop);
            glyph_->show();
        }
        grid->addWidget(title, 0, 1);
        if (body) {
            body->setContentsMargins(0, 0, 0, 0);
            body->setAlignment(Qt::AlignLeft | Qt::AlignTop);
            grid->setRowMinimumHeight(1, space(Space::s));
        }
        grid->setRowMinimumHeight(3, space(Space::l));
        grid->addWidget(buttons, 4, 0, 1, 2);
        // One column: the heading beside the glyph, the explanation under both. Help reads wider.
        const auto margins = grid->contentsMargins();
        const QRect area = screen()->availableGeometry();
        const int available = area.width() - 2 * space(Space::xl) - margins.left() - margins.right();
        title->ensurePolished();
        const int naturalTitle = title->fontMetrics().size(Qt::TextExpandTabs, title->text()).width();
        const int natural = std::max({naturalTitle + indent,
            body ? body->fontMetrics().size(Qt::TextExpandTabs, body->text()).width() : 0,
            buttons->sizeHint().width()});
        const int width = std::max(1, std::min({scaled(tone_ == DialogTone::Help ? 520 : 420), available, natural}));
        const int titleColumn = std::max(1, width - indent);
        int titleWidth = titleColumn;
        if (naturalTitle > titleColumn) {
            const auto linesAt = [&](int columnWidth) {
                QTextLayout text(title->text(), title->font());
                QTextOption option; option.setWrapMode(QTextOption::WordWrap); text.setTextOption(option);
                text.beginLayout();
                int lines = 0;
                for (auto line = text.createLine(); line.isValid(); line = text.createLine()) { line.setLineWidth(columnWidth); ++lines; }
                text.endLayout();
                return lines;
            };
            const int lines = linesAt(titleColumn);
            int low = 1, high = titleColumn;
            // Balance the title without changing its text or the shared column.
            while (low < high) {
                const int middle = (low + high) / 2;
                if (linesAt(middle) <= lines) high = middle;
                else low = middle + 1;
            }
            titleWidth = low;
        }
        title->setContentsMargins(0, 0, titleColumn - titleWidth, 0);
        title->setFixedWidth(titleColumn);
        if (body) {
            // Never taller than the screen: a long explanation scrolls, the heading and buttons stay.
            const int room = area.height() - 2 * space(Space::xl) - margins.top() - margins.bottom() - title->heightForWidth(titleColumn)
                - space(Space::s) - space(Space::l) - buttons->sizeHint().height();
            body->setMinimumHeight(0);
            body->setMaximumHeight(QWIDGETSIZE_MAX);
            body->setFixedWidth(width);
            if (body->heightForWidth(width) > room) {
                if (!scroll_) {
                    scroll_ = new QScrollArea(this);
                    scroll_->setObjectName(QStringLiteral("dialogBodyScroll"));
                    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
                    transparentView(scroll_);
                }
                const int inner = width - scroll_->verticalScrollBar()->sizeHint().width() - space(Space::s);
                body->setFixedWidth(inner);
                body->setFixedHeight(body->heightForWidth(inner));
                if (scroll_->widget() != body) scroll_->setWidget(body);
                body->setAutoFillBackground(false);
                scroll_->setFixedSize(width, std::max(room, scaled(80)));
                scroll_->show();
                grid->addWidget(scroll_, 2, 0, 1, 2);
            } else {
                if (scroll_ && scroll_->widget() == body) { scroll_->takeWidget(); scroll_->hide(); }
                grid->addWidget(body, 2, 0, 1, 2);
                body->show();
            }
        }
        grid->activate();
        adjustSize();
        // QMessageBox sizes itself again on the layout request this posted. Take it now, before the
        // window is mapped: a desktop places (and X11 keeps) the window at the size it first maps at.
        QCoreApplication::sendPostedEvents(this, QEvent::LayoutRequest);
        recentre(this);
        // The safe choice has the focus, as before the layout moved the labels.
        if (auto* safe = defaultButton()) safe->setFocus(Qt::OtherFocusReason);
    }
private:
    void paintGlyph() {
        const int size = scaled(20);
        glyph_->setPixmap(Ui::icon(glyphName(tone_), glyphColor(tone_)).pixmap(size, size));
    }
    DialogTone tone_;
    QLabel* glyph_ = nullptr;
    QScrollArea* scroll_ = nullptr;
    QLabel* heading_ = new QLabel(this);
};

Message* message(QWidget* parent, DialogTone tone, const QString& title, const QString& text, QMessageBox::StandardButtons buttons) {
    const int split = text.indexOf('\n');
    auto* box = new Message(tone, title, split < 0 ? text : text.left(split), buttons, parent);
    frameDialog(box, tone);
    // QMessageBox constructed its button box before it was a put.gd dialog: lay the buttons out again.
    if (auto* row = box->findChild<QDialogButtonBox*>()) {
        QEvent change(QEvent::StyleChange);
        QCoreApplication::sendEvent(row, &change);
    }
    box->setTextFormat(Qt::PlainText);
    box->setProperty("confirmationText", text);
    if (split >= 0) box->setInformativeText(text.mid(split + 1).trimmed());
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    // Always put.gd's own layout, never a platform theme's message box.
    box->setOption(QMessageBox::Option::DontUseNativeDialog);
#endif
    // The type roles of put.gd's other dialogs and prompts: a section title over body text.
    if (auto* heading = box->findChild<QLabel*>("dialogHeading")) {
        role(heading, "sectionTitle");
        heading->setTextFormat(Qt::PlainText);
        heading->setWordWrap(true);
        // The card moves by its body, text included; Ctrl+C copies the message (Message::keyPressEvent).
        heading->setTextInteractionFlags(Qt::NoTextInteraction);
    }
    if (auto* consequence = box->findChild<QLabel*>("qt_msgbox_informativelabel")) {
        role(consequence, "body");
        // Messages are plain text, the explanation as well as the heading.
        consequence->setTextFormat(Qt::PlainText);
        consequence->setOpenExternalLinks(false);
        consequence->setTextInteractionFlags(Qt::NoTextInteraction);
    }
    return box;
}

// QInputDialog's field under the window's topic, with put.gd's spacing and a named action.
class TextQuestion final : public QInputDialog {
public:
    using QInputDialog::QInputDialog;
    // The heading over the field: the window's topic, which the window title holds with the product name.
    QString topic;
protected:
    void showEvent(QShowEvent* event) override {
        QInputDialog::showEvent(event);
        auto* column = qobject_cast<QBoxLayout*>(layout());
        if (!column) return;
        // QInputDialog builds its layout when first shown, so the heading joins it here.
        if (!findChild<QLabel*>(QStringLiteral("dialogHeading"))) {
            auto* heading = label(topic, "sectionTitle", this);
            heading->setObjectName(QStringLiteral("dialogHeading"));
            heading->setTextFormat(Qt::PlainText);
            column->insertWidget(0, heading);
            column->insertSpacing(1, space(Space::xs));
        }
        column->setContentsMargins(space(Space::xl), space(Space::l) + space(Space::xs), space(Space::xl), space(Space::l));
        column->setSpacing(space(Space::s));
        if (auto* field = findChild<QLineEdit*>()) field->setMinimumWidth(scaled(320));
        if (auto* buttons = findChild<QDialogButtonBox*>()) {
            const int at = column->indexOf(buttons);
            // The buttons stand apart from the field, as in a confirmation.
            if (at > 0 && !buttons->property("uiSpaced").toBool()) { column->insertSpacing(at, space(Space::s)); buttons->setProperty("uiSpaced", true); }
        }
        adjustSize();
        recentre(this);
    }
};
}

void paintDialogCard(QPainter& painter, const QRectF& card, const QColor& edge) {
    const auto& tokens = Theme::current();
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    const qreal radius = scaled(12);
    paintRoundedBox(&painter, card, tokens.surfaceRaised, {}, radius);
    // The coloured edge says this is put.gd asking, before the text is read.
    painter.save();
    painter.setClipPath(roundedClip(&painter, card, radius));
    painter.fillRect(QRectF(card.left(), card.top(), card.width(), scaled(4)), edge);
    painter.restore();
    paintRoundedBox(&painter, card, {}, tokens.borderStrong, radius);
    painter.restore();
}

void frameDialog(QDialog* dialog, DialogTone tone, const QString& heading) {
    if (!dialog || dialog->property("uiDialog").toBool()) return;
    dialog->setProperty("uiDialog", true);
    dialog->setProperty(toneProperty, int(tone));
    if (WindowHeader::customFrame()) {
        dialog->setWindowFlag(Qt::FramelessWindowHint, true);
        dialog->setAttribute(Qt::WA_TranslucentBackground);
    }
    new DialogFrame(dialog);
    if (!heading.isEmpty())
        if (auto* column = qobject_cast<QBoxLayout*>(dialog->layout())) {
            auto* title = label(heading, "sectionTitle", dialog);
            title->setObjectName(QStringLiteral("dialogHeading"));
            title->setWordWrap(true);
            column->insertWidget(0, title);
        }
}

QMessageBox* confirm(QWidget* parent, const QString& topic, const QString& text, const QString& action, const QString& safe, bool destructive) {
    // A one-line question is the explanation under the window's topic, never a heading of two sentences.
    const auto shown = text.contains(QLatin1Char('\n')) ? text : topic + QLatin1Char('\n') + text;
    auto* box = message(parent, DialogTone::Neutral, putgd::strings::core::window::title(topic), shown, QMessageBox::Yes | QMessageBox::Cancel);
    box->setProperty("confirmationText", text);
    box->setObjectName(QStringLiteral("confirmAction"));
    auto* yes = box->button(QMessageBox::Yes);
    yes->setObjectName("confirmDiscard");
    yes->setText(action);
    yes->setAccessibleName(action);
    yes->setProperty("visualRole", destructive ? "danger" : "primary");
    auto* keep = box->button(QMessageBox::Cancel);
    keep->setText(safe);
    keep->setAccessibleName(safe);
    box->setDefaultButton(QMessageBox::Cancel);
    box->setEscapeButton(QMessageBox::Cancel);
    box->setWindowModality(Qt::WindowModal);
    keep->setFocus();
    return box;
}

bool confirm(QWidget* parent, const QString& topic, const QString& text, const QString& action, bool destructive) {
    std::unique_ptr<QMessageBox> box(confirm(parent, topic, text, action, putgd::strings::ui::dialog::cancel(), destructive));
    return box->exec() == QMessageBox::Yes;
}

QMessageBox* notice(QWidget* parent, const QString& title, const QString& text, DialogTone tone) {
    auto* box = message(parent, tone, title, text, QMessageBox::Close);
    box->setObjectName(QStringLiteral("dialogNotice"));
    auto* close = box->button(QMessageBox::Close);
    close->setObjectName(QStringLiteral("dialogClose"));
    box->setDefaultButton(QMessageBox::Close);
    box->setEscapeButton(QMessageBox::Close);
    box->setAttribute(Qt::WA_DeleteOnClose);
    return box;
}

void showHelp(const QString& title, const QString& description, QWidget* parent) {
    auto* dialog = notice(parent, putgd::strings::core::window::title(putgd::strings::ui::dialog::help_topic()), title + QLatin1Char('\n') + description, DialogTone::Help);
    dialog->setObjectName("settingHelpDialog");
    dialog->open();
}

QString askText(QWidget* parent, const QString& topic, const QString& label, const QString& initial, const QString& action, bool* accepted, bool* edited) {
    TextQuestion dialog(parent);
    dialog.setObjectName(QStringLiteral("askText"));
    dialog.topic = topic;
    dialog.setWindowTitle(putgd::strings::core::window::title(topic));
    dialog.setInputMode(QInputDialog::TextInput);
    dialog.setLabelText(label);
    dialog.setTextValue(initial);
    dialog.setOkButtonText(action);
    dialog.setCancelButtonText(putgd::strings::ui::dialog::cancel());
    frameDialog(&dialog);
    if (auto* buttons = dialog.findChild<QDialogButtonBox*>()) {
        QEvent change(QEvent::StyleChange);
        QCoreApplication::sendEvent(buttons, &change);
        if (auto* ok = buttons->button(QDialogButtonBox::Ok)) {
            ok->setProperty("visualRole", "primary");
            // A blank name does nothing: the action waits for one.
            const auto named = [ok](const QString& value) { ok->setEnabled(!value.trimmed().isEmpty()); };
            QObject::connect(&dialog, &QInputDialog::textValueChanged, ok, named);
            named(initial);
        }
    }
    bool changed = false;
    QObject::connect(&dialog, &QInputDialog::textValueChanged, &dialog, [&changed] { changed = true; });
    const bool ok = dialog.exec() == QDialog::Accepted;
    if (accepted) *accepted = ok;
    if (edited) *edited = changed;
    return ok ? dialog.textValue().trimmed() : QString();
}

QColor chooseColor(const QColor& initial, QWidget* parent, const QString& topic, const QStringList& recent) {
    for (int i = 0; i < QColorDialog::customCount(); ++i) QColorDialog::setCustomColor(i, i < recent.size() ? QColor(recent[i]) : QColor(Qt::white));
    QColorDialog dialog(initial, parent);
    dialog.setObjectName(QStringLiteral("chooseColor"));
    // put.gd's own picker on every desktop, so it can be drawn as a put.gd panel.
    dialog.setOption(QColorDialog::DontUseNativeDialog);
    // The native picker took the colour in the constructor; the widgets made now start from it too.
    dialog.setCurrentColor(initial);
    dialog.setWindowTitle(putgd::strings::core::window::title(topic));
    if (auto* column = qobject_cast<QBoxLayout*>(dialog.layout())) {
        column->setContentsMargins(space(Space::xl), space(Space::l) + space(Space::xs), space(Space::xl), space(Space::l));
        column->setSpacing(space(Space::m));
    }
    frameDialog(&dialog, DialogTone::Neutral, topic);
    // Sentence case, as everywhere else in put.gd; the wheel scrolls past a number, never changes it.
    for (auto* button : dialog.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("&Pick Screen Color")) button->setText(putgd::strings::ui::dialog::pick_screen_color_2());
        else if (button->text() == QStringLiteral("&Add to Custom Colors")) button->setText(putgd::strings::ui::dialog::add_to_custom_colors_2());
    }
    for (auto* number : dialog.findChildren<QSpinBox*>()) leaveWheelToPane(number);
    // Qt's picker fills some of its parts with the window colour: here that is the card.
    {
        auto palette = dialog.palette();
        palette.setColor(QPalette::Window, Theme::current().surfaceRaised);
        dialog.setPalette(palette);
    }
    if (auto* buttons = dialog.findChild<QDialogButtonBox*>()) {
        QEvent change(QEvent::StyleChange);
        QCoreApplication::sendEvent(buttons, &change);
        if (auto* ok = buttons->button(QDialogButtonBox::Ok)) { ok->setText(putgd::strings::ui::dialog::use_color()); ok->setProperty("visualRole", "primary"); }
    }
    return dialog.exec() == QDialog::Accepted ? dialog.selectedColor() : QColor();
}
}
