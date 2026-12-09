#pragma once
#include <QColor>
#include <QString>
#include <QStringList>

class QDialog;class QMessageBox;class QPainter;class QRectF;class QWidget;

// put.gd's one dialog component: every confirmation, error notice, warning, help
// and short question goes through here, never a stock QMessageBox, QInputDialog or
// QColorDialog (tests/ci/test_themed_dialogs.py). File choosers are FileDialog's.
//
// A dialog is put.gd's own panel, drawn like the sensitive text prompt: where put.gd
// draws its own window chrome (WindowHeader::customFrame) it has no desktop title
// bar or frame, it is a raised rounded card with a coloured top edge, and it moves
// by its body. The window title still names it for window switchers and agents.
// With PUTGD_SYSTEM_DECORATIONS=1 the desktop frames it as before.
namespace putgd::Ui {
// The card's top edge and the heading glyph: Neutral has the accent edge and no
// glyph; Warning and Error show the alert glyph and edge in their colour; Help
// shows the info glyph.
enum class DialogTone { Neutral, Warning, Error, Help };

// Draws a hand-built QDialog as the put.gd panel. Call before it is first shown.
// A non-empty heading is put above the dialog's own layout (for dialogs whose
// content has no heading, such as the color picker).
void frameDialog(QDialog*, DialogTone = DialogTone::Neutral, const QString& heading = {});
// The panel's background: shared with the prompts that are panels of their own.
void paintDialogCard(QPainter&, const QRectF&, const QColor& edge);

// A confirmation that names its action: the topic, the consequence and its
// concrete target in text, Cancel (initially focused, Escape) and the named
// action. The topic is the window's (core.window.title makes the window title
// from it) and the heading of a one-line question. The action is QMessageBox::Yes underneath and window titles stay as
// they were, so agents and tests that find a dialog and press Yes keep working.
// The window is named confirmAction and its action button confirmDiscard.
// True when the action was chosen.
bool confirm(QWidget* parent, const QString& topic, const QString& text, const QString& action, bool destructive = false);
// The same component for asynchronous session control; caller opens and owns it.
QMessageBox* confirm(QWidget* parent, const QString& topic, const QString& text, const QString& action, const QString& safe, bool destructive);

// A message with one Close button (Enter and Escape): an error, a warning or
// help. The first line of text is its heading, the rest its explanation. Not
// shown yet; the caller opens it. It deletes itself when closed.
QMessageBox* notice(QWidget* parent, const QString& title, const QString& text, DialogTone tone);
// The explanation of a setting, from its help button.
void showHelp(const QString& title, const QString& description, QWidget* parent);

// A short name asked for one action, under the topic (its heading, and the
// window title through core.window.title): Cancel (Escape) and the named action
// (Enter). The trimmed text, or empty when cancelled; accepted says which.
// edited, when given, says whether the person changed the text from initial in any way (typing it back counts).
QString askText(QWidget* parent, const QString& topic, const QString& label, const QString& initial, const QString& action, bool* accepted = nullptr, bool* edited = nullptr);

// put.gd's colour picker under the topic (its heading, and the window title
// through core.window.title); an invalid colour when cancelled. Its custom-colour
// grid shows recent (colour names, most recent first), white past them, so no
// earlier picker's colours stay in it.
QColor chooseColor(const QColor& initial, QWidget* parent, const QString& topic, const QStringList& recent = {});
}
