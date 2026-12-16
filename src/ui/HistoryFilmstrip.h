#pragma once

#include "HistoryModel.h"
#include "RoundedBox.h"
#include "Theme.h"
#include "Ui.h"
#include "putgd/strings/history.h"
#include <QKeyEvent>
#include <QStyle>
#include <functional>
#include <QListView>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QStyledItemDelegate>

namespace putgd {

// The stage is an ordinary accessible button. Painting the shared image directly
// avoids allocating a scaled pixmap for each intermediate splitter position.
class HistoryStage final : public QPushButton {
public:
    explicit HistoryStage(QWidget* parent) : QPushButton(parent) {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
        setAccessibleName(strings::history::window::expand_preview());
        setToolTip(strings::history::window::expand_preview_enter_space());
    }
    void showImage(const QImage& image, const QString& message, bool stored) {
        image_ = image;
        message_ = message;
        stored_ = stored;
        setEnabled(!image.isNull() || property("expanded").toBool());
        setAccessibleDescription(message);
        update();
    }
    std::function<void(int)> step;
protected:
    void keyPressEvent(QKeyEvent* e) override {
        if ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) &&
            !(e->modifiers() & ~Qt::KeypadModifier)) {
            if (!e->isAutoRepeat()) click();
            e->accept();
            return;
        }
        if (step && e->modifiers() == Qt::NoModifier && (e->key() == Qt::Key_Left || e->key() == Qt::Key_Right)) {
            step(e->key() == Qt::Key_Left ? -1 : 1);
            e->accept();
            return;
        }
        QPushButton::keyPressEvent(e);
    }
    void paintEvent(QPaintEvent*) override {
        const auto& t = Theme::current();
        QPainter painter(this);
        painter.fillRect(rect(), t.well);
        const int pad = Ui::space(Ui::Space::l);
        const auto caption = Ui::font(Ui::Type::technical);
        const int bar = QFontMetrics(caption).height() + pad;
        const QRect room = rect().adjusted(pad, pad, -pad, -bar);
        if (!room.isEmpty() && image_.isNull()) {
            painter.setPen(t.textSecondary);
            painter.drawText(room, Qt::AlignCenter | Qt::TextWordWrap, message_);
        } else if (!room.isEmpty()) {
            auto size = image_.size();
            if (size.width() > room.width() || size.height() > room.height())
                size.scale(room.size(), Qt::KeepAspectRatio);
            QRect frame(QPoint(), size.expandedTo(QSize(1, 1)));
            frame.moveCenter(room.center());
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.drawImage(frame, image_);
        }
        painter.setFont(caption);
        painter.setPen(t.textMuted);
        const QRect footer(pad, height() - bar, width() - pad * 2, bar);
        const auto help = property("expanded").toBool() ? strings::history::window::stage_return() : strings::history::window::stage_help();
        const auto stored = stored_ && !image_.isNull() ? strings::history::window::stored_preview() : QString{};
        const auto metrics = painter.fontMetrics();
        painter.drawText(footer, Qt::AlignLeft | Qt::AlignVCenter, metrics.elidedText(stored, Qt::ElideRight, footer.width()));
        if (isEnabled() && metrics.horizontalAdvance(stored) + pad + metrics.horizontalAdvance(help) <= footer.width())
            painter.drawText(footer, Qt::AlignRight | Qt::AlignVCenter, help);
        if (Ui::keyboardFocus(this)) Ui::paintRoundedBox(&painter, QRectF(rect()).adjusted(2,2,-2,-2), {}, t.accent, 5);
    }
private:
    QImage image_;
    QString message_;
    bool stored_ = false;
};

class HistoryFrame final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    static QSize cell() {
        return {Ui::scaled(128), Ui::scaled(86) + QFontMetrics(Ui::font(Ui::Type::technical)).height()};
    }
    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override { return cell(); }
    void paint(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        const auto& t = Theme::current();
        const bool selected = option.state & QStyle::State_Selected;
        const bool failed = index.data(HistoryModel::FailedRole).toBool();
        const auto record = index.data(HistoryModel::RecordRole).toJsonObject();
        const auto image = index.data(HistoryModel::ThumbnailRole).value<QImage>();
        const QRect frame = option.rect.adjusted(4, 3, -4, 0);
        const QRect box(frame.left(), frame.top(), frame.width(), Ui::scaled(73));
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        const auto color = selected ? t.accent : failed ? t.danger : (option.state & QStyle::State_MouseOver) ? t.textMuted : t.border;
        Ui::paintRoundedBox(p, box, t.well, color, 6, selected ? 2 : 1);
        const QRect picture = box.adjusted(4,4,-4,-4);
        if (!image.isNull()) {
            p->save();
            p->setClipPath(Ui::roundedClip(p, picture, 3));
            p->setRenderHint(QPainter::SmoothPixmapTransform);
            QRect dest(QPoint(), image.size().scaled(picture.size(), Qt::KeepAspectRatio).expandedTo(QSize(1, 1)));
            dest.moveCenter(picture.center());
            p->drawImage(dest, image);
            p->restore();
        } else {
            Ui::icon(HistoryModel::isPage(record) ? "page-stack" : "text").paint(p, picture, Qt::AlignCenter);
        }
        if (failed || record["encrypted"].toBool()) {
            const int side = Ui::scaled(22);
            const QRect badge(picture.right()-side-2,picture.top()+3,side,side);
            Ui::paintRoundedBox(p,badge,failed ? t.dangerSurface : Theme::mediaScrim(),{},4);
            Ui::icon(failed ? "failed-uploads" : "lock", failed ? t.danger : Theme::onMedia()).paint(p,badge.adjusted(3,3,-3,-3));
        }
        p->setFont(Ui::font(Ui::Type::technical));
        p->setPen(failed ? t.danger : selected ? t.accent : t.textSecondary);
        const auto caption = record["name"].toString(index.data(HistoryModel::CreatedRole).toString());
        p->drawText(frame.adjusted(0,box.height(),0,0), Qt::AlignCenter,
                    p->fontMetrics().elidedText(caption, Qt::ElideMiddle, frame.width()));
        if (option.state & QStyle::State_HasFocus)
            Ui::paintRoundedBox(p,box.adjusted(-3,-3,3,3),{},t.text,8);
        p->restore();
    }
};

class HistoryStrip final : public QListView {
public:
    explicit HistoryStrip(QWidget* parent) : QListView(parent) {
        setAccessibleName(strings::history::window::filmstrip_view());
        setFrameShape(QFrame::NoFrame);
        Ui::transparentView(this);
        setFlow(QListView::LeftToRight);
        setWrapping(false);
        setUniformItemSizes(true);
        setSelectionMode(ExtendedSelection);
        setDragDropMode(DragOnly);
        setHorizontalScrollMode(ScrollPerPixel);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setItemDelegate(new HistoryFrame(this));
        fitHeight();
        setMouseTracking(true);
        setContextMenuPolicy(Qt::CustomContextMenu);
    }
    std::function<void(const QModelIndex&)> dragOut;
    std::function<void()> enlarge;
protected:
    void changeEvent(QEvent* event) override {
        QListView::changeEvent(event);
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) {
            fitHeight();
            doItemsLayout();
        }
    }
    void fitHeight() { setFixedHeight(HistoryFrame::cell().height()+style()->pixelMetric(QStyle::PM_ScrollBarExtent)+4); }
    void mousePressEvent(QMouseEvent* event) override {
        pressed_ = indexAt(event->pos());
        QListView::mousePressEvent(event);
    }
    void startDrag(Qt::DropActions) override {
        if (pressed_.isValid()) dragOut(pressed_);
    }
    void keyPressEvent(QKeyEvent* e) override {
        if (e->key() == Qt::Key_Space && e->modifiers() == Qt::NoModifier) {
            if (!e->isAutoRepeat()) enlarge();
            e->accept();
        } else QListView::keyPressEvent(e);
    }
private:
    QPersistentModelIndex pressed_;
};
} // namespace putgd
