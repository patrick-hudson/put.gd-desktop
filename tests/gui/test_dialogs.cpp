// put.gd's dialog component (src/ui/Dialog.h): the safe choice is the default
// and Escape's, the action is named, and the dialog is put.gd's own panel where
// put.gd draws its own window chrome. A regression here deletes something on
// Enter or Escape, or brings the desktop's title bar back, without any error.
#include "ui/Ui.h"
#include <QApplication>
#include <QClipboard>
#include <QColorDialog>
#include <QDialogButtonBox>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QtTest>
#include <memory>
#include "fixtures/Waits.h"

using namespace putgd;

namespace {
template<class Dialog> Dialog* openDialog() {
    for (auto* widget : QApplication::topLevelWidgets())
        if (auto* dialog = qobject_cast<Dialog*>(widget); dialog && dialog->isVisible()) return dialog;
    return nullptr;
}
// Answers the next modal dialog of that type with a key press once it shows.
template<class Dialog> void pressInNext(int key) {
    auto* timer = new QTimer(qApp);
    timer->setInterval(10);
    QObject::connect(timer, &QTimer::timeout, timer, [timer, key] {
        auto* dialog = openDialog<Dialog>();
        if (!dialog) return;
        timer->deleteLater();
        auto* target = dialog->focusWidget() ? dialog->focusWidget() : static_cast<QWidget*>(dialog);
        QTest::keyClick(target, Qt::Key(key));
    });
    timer->start();
}
}

class DialogsTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { Ui::apply(*qApp); Ui::WindowHeader::setCustomFrameOverride(1); }
    void cleanupTestCase() { Ui::WindowHeader::setCustomFrameOverride(0); }

    void confirmationKeepsTheSafeChoiceOnEnterAndEscape() {
        QWidget parent;
        parent.show();
        for (const int key : {Qt::Key_Escape, Qt::Key_Return}) {
            pressInNext<QMessageBox>(key);
            QVERIFY2(!Ui::confirm(&parent, "Discard recording", "Discard this recording?\nDeletes it.", "Discard recording", true),
                     key == Qt::Key_Escape ? "Escape chose the action" : "Enter chose the action");
        }
        std::unique_ptr<QMessageBox> box(Ui::confirm(&parent, "Discard recording", "Discard this recording?\nDeletes it.", "Discard recording", "Keep reviewing", true));
        // The topic names the window with the product, for window switchers and agents.
        QCOMPARE(box->windowTitle(), QStringLiteral("Discard recording — put.gd"));
        auto* action = box->findChild<QPushButton*>("confirmDiscard");
        auto* keep = box->button(QMessageBox::Cancel);
        QVERIFY(action && keep);
        QCOMPARE(box->objectName(), QStringLiteral("confirmAction"));
        QCOMPARE(action->text(), QStringLiteral("Discard recording"));
        QCOMPARE(action->property("visualRole").toString(), QStringLiteral("danger"));
        QCOMPARE(box->defaultButton(), keep);
        QCOMPARE(box->escapeButton(), static_cast<QAbstractButton*>(keep));
        // As the review and editor confirmations are opened: modality is set after the box is built.
        box->setWindowModality(Qt::WindowModal);
        box->open();
        // Its final size from the moment it shows: desktops place a window at the size it maps at.
        const auto shown = box->size();
        PUTGD_TRY_VERIFY(box->isVisible());
        QApplication::processEvents();
        QCOMPARE(box->size(), shown);
        // put.gd's panel: no desktop frame, the safe choice before the action on the right.
        QVERIFY(box->windowFlags().testFlag(Qt::FramelessWindowHint));
        // The safe choice has the focus once the card is laid out.
        PUTGD_TRY_COMPARE(box->focusWidget(), static_cast<QWidget*>(keep));
        QVERIFY(box->testAttribute(Qt::WA_TranslucentBackground));
        QVERIFY(keep->mapTo(box.get(), QPoint()).x() < action->mapTo(box.get(), QPoint()).x());
        QCOMPARE(box->findChild<QLabel*>("qt_msgbox_informativelabel")->text(), QStringLiteral("Deletes it."));
        // The text doesn't take the mouse, so Copy copies the whole message.
        QTest::keySequence(box.get(), QKeySequence::Copy);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("Discard this recording?\nDeletes it."));
        action->click();
        QCOMPARE(box->result(), int(QMessageBox::Yes));
        // A one-line question is the explanation under the window's topic.
        std::unique_ptr<QMessageBox> plain(Ui::confirm(&parent, "Clear logs", "Delete every put.gd log file?", "Clear logs", "Cancel", true));
        QCOMPARE(plain->text(), QStringLiteral("Clear logs"));
        QCOMPARE(plain->windowTitle(), QStringLiteral("Clear logs — put.gd"));
        QCOMPARE(plain->informativeText(), QStringLiteral("Delete every put.gd log file?"));
    }

    void noticeClosesOnEscapeWithItsGlyph() {
        QWidget parent;
        parent.show();
        QPointer<QMessageBox> notice = Ui::notice(&parent, "Error — put.gd", "Couldn't restore your saved History state.", Ui::DialogTone::Error);
        QVERIFY(notice->findChild<QLabel*>("dialogGlyph"));
        QCOMPARE(notice->defaultButton(), notice->findChild<QPushButton*>("dialogClose"));
        QCOMPARE(notice->findChild<QPushButton*>("dialogClose")->text(), QStringLiteral("Close"));
        // As the error notice is opened: setWindowModality resets a QMessageBox's window flags.
        notice->setWindowModality(Qt::NonModal);
        notice->show();
        PUTGD_TRY_VERIFY(notice && notice->isVisible());
        QVERIFY(notice->windowFlags().testFlag(Qt::FramelessWindowHint));
        // The heading font and column, for the wide heading below (fonts differ between distributions).
        const auto headingMetrics = notice->findChild<QLabel*>("dialogHeading")->fontMetrics();
        // A notice's column: 420 scaled px less the glyph and its gap.
        const int column = Ui::scaled(420) - Ui::scaled(20) - Ui::space(Ui::Space::s);
        QTest::keyClick(notice->focusWidget() ? notice->focusWidget() : notice.data(), Qt::Key_Escape);
        // It deletes itself once closed.
        PUTGD_TRY_VERIFY(!notice);
        // A heading a little wider than the column (QMessageBox leaves text under 500 px
        // unwrapped) wraps inside it, whole, even after later layout passes.
        QString text = QStringLiteral("Couldn't save your draft:");
        for (const auto* word : {"another", "put.gd", "window", "holds", "it", "open", "right", "now", "so", "try", "again", "later"}) {
            if (headingMetrics.horizontalAdvance(text) > column) break;
            text += QLatin1Char(' ') + QLatin1String(word);
        }
        QPointer<QMessageBox> wide = Ui::notice(&parent, "Error — put.gd", text, Ui::DialogTone::Error);
        wide->show();
        PUTGD_TRY_VERIFY(wide && wide->isVisible());
        auto* heading = wide->findChild<QLabel*>("dialogHeading");
        QApplication::processEvents();
        // The case itself: wider than the column, narrower than QMessageBox's soft limit.
        const int natural = heading->fontMetrics().horizontalAdvance(heading->text());
        QVERIFY2(heading->width() == column && natural > column && natural < 500, qPrintable(QString("natural %1, column %2 of %3").arg(natural).arg(heading->width()).arg(column)));
        QVERIFY(heading->wordWrap());
        QVERIFY2(heading->height() >= heading->heightForWidth(heading->width()), "the heading is cut off");
        auto* close = wide->findChild<QPushButton*>("dialogClose");
        QVERIFY(heading->mapTo(wide.data(), QPoint(0, heading->height())).y() <= close->mapTo(wide.data(), QPoint()).y());
        wide->close();
    }

    void textQuestionNamesItsActionAndCancelsOnEscape() {
        QWidget parent;
        parent.show();
        pressInNext<QInputDialog>(Qt::Key_Escape);
        bool accepted = true;
        QVERIFY(Ui::askText(&parent, "New Proton folder", "Folder name", "put.gd", "Create folder", &accepted).isEmpty());
        QVERIFY(!accepted);
        QString action, title, heading;
        auto* timer = new QTimer(this);
        timer->setInterval(10);
        connect(timer, &QTimer::timeout, timer, [timer, &action, &title, &heading] {
            auto* dialog = openDialog<QInputDialog>();
            if (!dialog) return;
            timer->deleteLater();
            auto* ok = dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
            action = ok->text();
            title = dialog->windowTitle();
            if (auto* label = dialog->findChild<QLabel*>(QStringLiteral("dialogHeading"))) heading = label->text();
            // A blank name does nothing, so the action waits for one.
            dialog->setTextValue("   ");
            if (ok->isEnabled()) action = QStringLiteral("enabled while blank");
            dialog->setTextValue("  Shared  ");
            QTest::keyClick(dialog->findChild<QLineEdit*>(), Qt::Key_Return);
        });
        timer->start();
        QCOMPARE(Ui::askText(&parent, "New Proton folder", "Folder name", "put.gd", "Create folder", &accepted), QStringLiteral("Shared"));
        QVERIFY(accepted);
        QCOMPARE(action, QStringLiteral("Create folder"));
        // The topic heads the field and names the window with the product.
        QCOMPARE(title, QStringLiteral("New Proton folder — put.gd"));
        QCOMPARE(heading, QStringLiteral("New Proton folder"));
    }

    void colorPickerCancelsOnEscape() {
        QWidget parent;
        parent.show();
        pressInNext<QColorDialog>(Qt::Key_Escape);
        QVERIFY(!Ui::chooseColor(Qt::red, &parent, "Custom color").isValid());
    }
};

QTEST_MAIN(DialogsTest)
#include "test_dialogs.moc"
