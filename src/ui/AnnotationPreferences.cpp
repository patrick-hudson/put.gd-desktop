#include "AnnotationPreferences.h"
#include "Dialog.h"
#include "Ui.h"
#include "core/AnnotationDefaults.h"
#include "editor/EditDocument.h"
#include "editor/VideoBlur.h"
#include "putgd/strings/editor.h"
#include "putgd/strings/settings.h"
#include <QFontComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

namespace putgd {
namespace labels = strings::settings::annotations;
namespace names = strings::editor::editor_window;
namespace {
// Use the image export renderer, including its pixel filters. Scale down only
// when the sample needs more room than the preview at actual size.
QPixmap sample(bool video, const QString& tool, const QColor& color, int size, const QJsonObject& fields) {
    using Kind = editor::Shape::Kind;
    static const QHash<QString, Kind> kinds{
        {"step", Kind::Step}, {"arrow", Kind::Arrow}, {"line", Kind::Line},
        {"pen", Kind::Pen}, {"rectangle", Kind::Rectangle}, {"ellipse", Kind::Ellipse},
        {"highlighter", Kind::Highlight}, {"text", Kind::Text}, {"blur", Kind::Blur}};
    editor::Shape shape;
    shape.kind = kinds.value(tool);
    shape.color = color;
    shape.text = labels::sample();
    shape.fontFamily = fields["font"].toString();
    shape.fontPixels = size;
    shape.pixelate = fields["pixelate"].toBool();
    shape.strength = size;
    shape.width = size;
    const QFontMetrics metrics(editor::textFont(shape.fontFamily, size));
    const QSize text(metrics.horizontalAdvance(shape.text), metrics.height());
    const int extent = tool == "arrow" ? size * 4 : size;
    const int height = std::max(88, (tool == "text" ? text.height() : extent) + 20);
    const int width = std::max(252, (tool == "text" ? text.width() : size) + 20);
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(QColor("#eef2f7"));
    const auto center = image.rect().center();
    shape.rect = QRect(0, 0, 150, 60);
    if (tool == "step") shape.rect.setSize({size, size});
    if (tool == "text") shape.rect.setSize(text);
    shape.rect.moveCenter(center);
    shape.from = center + QPoint(-86, 18);
    shape.to = center + QPoint(86, -18);
    shape.points = {shape.from, center + QPoint(-40, -25), center + QPoint(35, 25), shape.to};
    if (tool == "highlighter" || tool == "blur") {
        QPainter painter(&image);
        painter.setFont(editor::textFont({}, 32));
        painter.drawText(image.rect(), Qt::AlignCenter, shape.text);
    }
    if (video && tool == "highlighter") {
        auto tint = color;
        tint.setAlpha(100);
        QPainter(&image).fillRect(shape.rect, tint);
    } else if (video && tool == "blur") {
        editor::videoBlur(image, shape.rect, std::min(size, shape.rect.height() / 2 - 1));
    } else {
        editor::EditDocument doc(image);
        doc.add(shape);
        image = doc.render();
    }
    return QPixmap::fromImage(image).scaled(Ui::scaled(252), Ui::scaled(88), Qt::KeepAspectRatio, Qt::SmoothTransformation);
}
}

AnnotationPreferences::AnnotationPreferences(QWidget* parent) : QWidget(parent) {
    setObjectName("annotationDefaults");
    setAccessibleName(labels::heading());
    auto* column = new QVBoxLayout(this);
    form_ = new QFormLayout;
    Ui::styleForm(form_);
    form_->setRowWrapPolicy(QFormLayout::WrapLongRows);
    column->addLayout(form_);
    editor_ = Ui::choiceBox(this);
    editor_->setObjectName("annotationEditor");
    const QString photoKey = "photo", videoKey = "video";
    editor_->addItem(labels::photo(), photoKey);
    editor_->addItem(labels::video(), videoKey);
    tool_ = Ui::choiceBox(this);
    tool_->setObjectName("annotationTool");
    const QHash<QString, QString> titles{
        {"step", names::step()}, {"arrow", names::arrow()}, {"line", names::line()},
        {"pen", names::pen()}, {"rectangle", names::rectangle()}, {"ellipse", names::ellipse()},
        {"highlighter", names::highlight()}, {"text", names::text_label()}, {"blur", names::blur()}};
    for (const auto& key : annotationDefaults::tools) tool_->addItem(titles.value(key), key);
    form_->addRow(labels::editor(), editor_);
    form_->addRow(labels::tool(), tool_);
    preview_ = new QLabel;
    preview_->setObjectName("annotationPreview");
    preview_->setFixedHeight(Ui::scaled(88));
    form_->addRow(labels::preview(), preview_);
    color_ = new QPushButton;
    color_->setObjectName("annotationColor");
    color_->setMaximumWidth(Ui::scaled(252));
    form_->addRow(names::color(), color_);
    effect_ = Ui::choiceBox(this);
    effect_->addItems({names::blur(), names::pixelate()});
    effect_->setObjectName("annotationEffect");
    form_->addRow(names::blur_style(), effect_);
    size_ = Ui::wheelSafe<QSpinBox>(this);
    size_->setObjectName("annotationSize");
    size_->setKeyboardTracking(false);
    size_->setSuffix(" " + names::px_unit());
    sizeLabel_ = new QLabel;
    sizeLabel_->setBuddy(size_);
    form_->addRow(sizeLabel_, size_);
    font_ = Ui::wheelSafe<QFontComboBox>(this);
    font_->setObjectName("annotationFont");
    font_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    font_->setMinimumContentsLength(8);
    form_->addRow(names::font(), font_);
    hint_ = new QLabel;
    Ui::role(hint_, "secondary");
    hint_->setWordWrap(true);
    column->addWidget(hint_);
    auto* actions = new QHBoxLayout;
    mirror_ = new QPushButton;
    mirror_->setObjectName("mirrorAnnotations");
    reset_ = new QPushButton;
    reset_->setObjectName("resetAnnotations");
    Ui::role(reset_, "quiet");
    actions->addWidget(mirror_);
    actions->addWidget(reset_);
    actions->addStretch();
    column->addLayout(actions);
    connect(editor_, &QComboBox::currentIndexChanged, this, &AnnotationPreferences::refresh);
    connect(tool_, &QComboBox::currentIndexChanged, this, &AnnotationPreferences::refresh);
    connect(size_, &QSpinBox::valueChanged, this, [this](int value){ updateField("size", value); });
    connect(effect_, &QComboBox::currentIndexChanged, this, [this](int index){ updateField("pixelate", index == 1); });
    connect(font_, &QFontComboBox::currentFontChanged, this, [this](const QFont& font){ updateField("font", font.family()); });
    connect(color_, &QPushButton::clicked, this, [this]{
        const auto value = Ui::chooseColor(QColor(fields()["color"].toString(annotationDefaults::initialColor(tool()))), this, names::custom_color_topic());
        if (value.isValid()) updateField("color", value.name());
    });
    connect(mirror_, &QPushButton::clicked, this, [this]{
        annotationDefaults::mirror(profiles_, editor() == "video");
        refresh();
        emit changed();
    });
    connect(reset_, &QPushButton::clicked, this, [this]{
        profiles_.remove(editor());
        refresh();
        emit changed();
    });
    refresh();
}

QString AnnotationPreferences::editor() const { return editor_->currentData().toString(); }
QString AnnotationPreferences::tool() const { return tool_->currentData().toString(); }
QJsonObject AnnotationPreferences::fields() const { return profiles_[editor()].toObject()[tool()].toObject(); }

void AnnotationPreferences::load(const QJsonObject& profiles) {
    profiles_ = profiles;
    refresh();
}

void AnnotationPreferences::updateField(const QString& key, const QJsonValue& value) {
    auto profile = profiles_.value(editor()).toObject();
    auto item = fields();
    item[key] = value;
    profile[tool()] = item;
    if (annotationDefaults::validEditor(profile, editor() == "video")) {
        profiles_[editor()] = profile;
        emit changed();
    }
    refresh();
}

void AnnotationPreferences::refresh() {
    const QSignalBlocker size(size_), font(font_), effect(effect_);
    const bool video = editor() == "video";
    const auto key = tool();
    const auto item = fields();
    const auto color = QColor(item["color"].toString(annotationDefaults::initialColor(key)));
    color_->setText(color.name());
    QPixmap swatch(Ui::scaled(16), Ui::scaled(16));
    swatch.fill(color);
    color_->setIcon(QIcon(swatch));
    size_->setRange(annotationDefaults::minimum(key), annotationDefaults::maximum(key));
    size_->setValue(item["size"].toInt(annotationDefaults::initialSize(key, video)));
    effect_->setCurrentIndex(item["pixelate"].toBool() ? 1 : 0);
    font_->setCurrentFont(item.contains("font") ? QFont(item["font"].toString()) : QFont());
    const auto sizeName = key == "step" ? labels::diameter() : key == "text" ? labels::text_size() :
                        key == "blur" ? labels::strength() : names::line_width();
    sizeLabel_->setText(sizeName);
    size_->setAccessibleName(sizeName);
    form_->setRowVisible(size_, key != "highlighter");
    form_->setRowVisible(color_, key != "blur");
    form_->setRowVisible(font_, !video && key == "text");
    form_->setRowVisible(effect_, !video && key == "blur");
    preview_->setPixmap(sample(video, key, color, size_->value(), item));
    hint_->setText(video ? labels::to_video() : labels::to_photo());
    mirror_->setText(video ? labels::from_photo() : labels::from_video());
    reset_->setText(video ? labels::reset_video() : labels::reset_photo());
    reset_->setEnabled(!profiles_.value(editor()).toObject().isEmpty());
}
}
