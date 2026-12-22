#pragma once

#include <QComboBox>
#include <QApplication>
#include <QAbstractItemModel>
#include "ui/Ui.h"
#include <QAbstractItemView>
#include <algorithm>
#include <QPainter>
#include <QStyleOptionComboBox>
#include <QStyledItemDelegate>
#include "putgd/strings/record.h"

namespace putgd::record {
// The roles each format item carries beside its label (Overlays.cpp addFormat): the popup's title and the closed
// box's purpose. Nothing here cuts a label into parts.
enum FormatRole { FormatTitleRole = Qt::UserRole + 1, FormatPurposeRole };
class FormatDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    static QString tradeoff(const QModelIndex& index) {
        const auto format = index.data(Qt::UserRole).toStringList();
        if (format.value(0) == "mp4") return format.value(1) == "h265" ? putgd::strings::record::format_box::smaller_files_limited_browser_compatibility() : putgd::strings::record::format_box::recommended_browser_sharing();
        if (format.value(0) == "webm") return putgd::strings::record::format_box::browser_playback_older_safari_unsupported();
        return format.value(0) == "gif" ? putgd::strings::record::format_box::silent_animation_larger_files() : putgd::strings::record::format_box::silent_animation_smaller_than_gif();
    }
    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex& index) const override {
        const QFontMetrics title(Ui::font()), description(Ui::font(Ui::Type::metadata));
        return {std::max(title.horizontalAdvance(index.data(FormatTitleRole).toString()), description.horizontalAdvance(tradeoff(index))) + 2 * Ui::space(Ui::Space::m), title.height() + description.height() + Ui::space(Ui::Space::xs) + 2 * Ui::space(Ui::Space::s)};
    }
    void paint(QPainter* painter, const QStyleOptionViewItem& base, const QModelIndex& index) const override {
        auto option = base; initStyleOption(&option, index); option.text.clear();
        const auto* style = option.widget ? option.widget->style() : qApp->style();
        style->drawControl(QStyle::CE_ItemViewItem, &option, painter, option.widget);
        const auto& colors = Theme::current();
        const auto area = option.rect.adjusted(Ui::space(Ui::Space::m), Ui::space(Ui::Space::s), -Ui::space(Ui::Space::m), -Ui::space(Ui::Space::s));
        const int titleHeight = QFontMetrics(Ui::font()).height();
        Ui::paintText(*painter, QRect(area.left(), area.top(), area.width(), titleHeight), index.data(FormatTitleRole).toString(), colors.text, Ui::font(), Qt::AlignLeft | Qt::AlignVCenter);
        Ui::paintText(*painter, QRect(area.left(), area.top() + titleHeight + Ui::space(Ui::Space::xs), area.width(), QFontMetrics(Ui::font(Ui::Type::metadata)).height()), tradeoff(index), colors.textSecondary, Ui::font(Ui::Type::metadata), Qt::AlignLeft | Qt::AlignVCenter);
    }
};
// The closed choice leads with purpose; its popup and tooltip keep the codec
// and recommendation without making every review action row that wide.
class FormatBox final : public QComboBox {
public:
    static constexpr int TitleRole = FormatTitleRole, PurposeRole = FormatPurposeRole;
    explicit FormatBox(QWidget* parent = nullptr) : QComboBox(parent) {
        Ui::leaveWheelToPane(this);
        setItemDelegate(new FormatDelegate(this));
        // The accessible name of a drop-down is its chosen text on Linux, so the description says its title (#2962). It
        // leaves out the tooltip's first line, that same text: Orca skips a description that repeats the name.
        const auto describe = [this] { setToolTip(currentData(Qt::ToolTipRole).toString()); setAccessibleDescription(accessibleName() + "\n" + toolTip().section(QLatin1Char('\n'), 1)); };
        connect(this, &QComboBox::currentIndexChanged, this, describe);
        connect(model(), &QAbstractItemModel::dataChanged, this, describe);
    }
    QSize sizeHint() const override {
        auto size = QComboBox::sizeHint();
        int width = 0;
        for (int i = 0; i < count(); ++i) width = std::max(width, fontMetrics().horizontalAdvance(itemData(i, PurposeRole).toString()));
        size.setWidth(width + Ui::scaled(44));
        return size;
    }
    QSize minimumSizeHint() const override {
        auto size = sizeHint();
        if (!property("purposeMinimum").toBool()) {
            int compact = 0;
            for (int i = 0; i < count(); ++i) compact = std::max(compact, fontMetrics().horizontalAdvance(compactLabel(itemData(i).toStringList())));
            size.setWidth(std::min(size.width(), compact + Ui::scaled(44)));
        }
        return size;
    }
    void showPopup() override {
        int width = 0;
        for (int i = 0; i < count(); ++i) width = std::max(width, fontMetrics().horizontalAdvance(itemText(i)));
        view()->setMinimumWidth(width + Ui::scaled(40));
        QComboBox::showPopup();
    }
    QString displayedText() const {
        QStyleOptionComboBox option; initStyleOption(&option);
        const int available = style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxEditField, this).width();
        const auto label = currentData(PurposeRole).toString();
        if (fontMetrics().horizontalAdvance(label) <= available) return label;
        return compactLabel(currentData().toStringList());
    }
protected:
    void paintEvent(QPaintEvent*) override {
        QStyleOptionComboBox option;
        initStyleOption(&option);
        option.currentText = displayedText();
        QPainter painter(this);
        style()->drawComplexControl(QStyle::CC_ComboBox, &option, &painter, this);
        style()->drawControl(QStyle::CE_ComboBoxLabel, &option, &painter, this);
    }
private:
    static QString compactLabel(const QStringList& value) {
        const auto format = value.value(0), codec = value.value(1);
        if (format == "mp4" && codec == "h264") return QStringLiteral("H.264");
        if (format == "mp4" && codec == "h265") return QStringLiteral("H.265");
        return format == "webm" ? QStringLiteral("WebM") : format == "webp" ? QStringLiteral("WebP") : format.toUpper();
    }
};
}
