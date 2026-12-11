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

};

QTEST_MAIN(DialogsTest)
#include "test_dialogs.moc"
