#include "Annotation.h"
#include "putgd/strings/editor.h"
#include "putgd/strings/record.h"
#include <QFontMetrics>
#include <QPainter>
#include <QPainterPathStroker>

namespace putgd::record {
QString annotationLabel(const QString& kind) {
    namespace label = putgd::strings::editor::editor_window;
    if (kind == "arrow") return label::arrow();
    if (kind == "rectangle") return label::rectangle();
    if (kind == "ellipse") return label::ellipse();
    if (kind == "line") return label::line();
    if (kind == "pen") return label::pen();
    if (kind == "highlighter") return putgd::strings::record::annotation::highlighter();
    if (kind == "text") return label::text_label();
    return label::step();
}
QString annotationGlyph(const QString& kind) {
    if (kind == "arrow") return QStringLiteral("annotate-arrow");
    if (kind == "highlighter") return QStringLiteral("highlight");
    if (kind == "solid") return QStringLiteral("redact");
    return kind;
}
editor::Shape annotationShape(const RecordingMask& mask) {
    using Kind = editor::Shape::Kind;
    static const QHash<QString, Kind> kinds{{"arrow", Kind::Arrow}, {"rectangle", Kind::Rectangle},
        {"ellipse", Kind::Ellipse}, {"line", Kind::Line}, {"pen", Kind::Pen},
        {"highlighter", Kind::Highlight}, {"text", Kind::Text}, {"step", Kind::Step}};
    editor::Shape shape;
    shape.kind = kinds.value(mask.kind);
    shape.rect = mask.rect;
    shape.color = QColor(mask.mark.color);
    shape.width = shape.fontPixels = mask.mark.size;
    shape.number = mask.mark.number;
    shape.text = mask.mark.text;
    shape.points = mask.mark.points;
    if (mask.twoPoint() && shape.points.size() == 2) {
        shape.from = shape.points.first();
        shape.to = shape.points.last();
    }
    return shape;
}
LabelPaths freezeLabels(const QList<RecordingMask>& masks) {
    LabelPaths labels;
    for (qsizetype i = 0; i < masks.size(); ++i) {
        const auto& m = masks[i];
        if (m.kind == "text") labels.insert(i, editor::textGraphic(annotationShape(m)));
        if (m.kind == "step") labels.insert(i, {editor::stepLabelPath(annotationShape(m)), {}, {}});
    }
    return labels;
}
void paintAnnotation(QPainter& painter, const RecordingMask& mask, const editor::TextGraphic* label) {
    auto shape = annotationShape(mask);
    // A video highlighter is a constant translucent wash. Never sample the source.
    if (shape.kind == editor::Shape::Kind::Highlight) {
        shape.color.setAlpha(100);
        painter.fillRect(mask.rect, shape.color);
    } else {
        // An inset stroke has no centre line left when it consumes the box.
        if ((shape.kind == editor::Shape::Kind::Ellipse || shape.kind == editor::Shape::Kind::Rectangle)
            && shape.width >= std::min(mask.rect.width(), mask.rect.height())) {
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            painter.setBrush(shape.color);
            if (shape.kind == editor::Shape::Kind::Ellipse) painter.drawEllipse(QRectF(mask.rect));
            else painter.drawRect(QRectF(mask.rect));
            painter.restore();
            return;
        }
        editor::EditDocument::paintAnnotation(painter, shape, label);
    }
}
void paintAnnotations(QImage& image, const QList<RecordingMask>& masks, const QSize& canvas, qint64 sourceUs, const LabelPaths& labels) {
    if (canvas.isEmpty()) return;
    QPainter painter;
    for (qsizetype i = 0; i < masks.size(); ++i) {
        const auto& mask = masks[i];
        if (!mask.annotation() || mask.start > sourceUs || mask.end <= sourceUs) continue;
        if (!painter.isActive()) {
            painter.begin(&image);
            painter.scale(double(image.width()) / canvas.width(), double(image.height()) / canvas.height());
        }
        const auto label = labels.constFind(i);
        paintAnnotation(painter, mask, label == labels.cend() ? nullptr : &label.value());
    }
}
void fitText(RecordingMask& mask, const QSize& canvas) {
    if (canvas.isEmpty()) return;
    const QFontMetrics metrics(editor::textFont({}, mask.mark.size));
    mask.rect.setSize(QSize(std::max(1, metrics.horizontalAdvance(mask.mark.text)), metrics.height()).boundedTo(canvas));
    mask.rect.moveLeft(std::clamp(mask.rect.left(), 0, canvas.width() - mask.rect.width()));
    mask.rect.moveTop(std::clamp(mask.rect.top(), 0, canvas.height() - mask.rect.height()));
}
void fitAnnotation(RecordingMask& mask, const QRect& box, const QSize& canvas) {
    if (canvas.isEmpty() || !box.isValid()) return;
    const auto from = mask.rect;
    mask.rect = box;
    if (!mask.mark.points.isEmpty()) {
        mask.mark.points = editor::fitStroke(mask.mark.points, from, box);
        mask.rect = annotationShape(mask).box();
    } else if (mask.kind == "text") {
        const double ratio = box.height() != from.height() ? double(box.height()) / from.height() : double(box.width()) / from.width();
        mask.mark.size = std::clamp(qRound(mask.mark.size * ratio), editor::minimumFontPixels, editor::maximumFontPixels);
        fitText(mask, canvas);
        if (from.right() == box.right()) mask.rect.moveRight(std::max(mask.rect.width() - 1, box.right()));
        if (from.bottom() == box.bottom()) mask.rect.moveBottom(std::max(mask.rect.height() - 1, box.bottom()));
    } else if (mask.kind == "step") {
        const int extent = box.width() != from.width() ? box.width() : box.height();
        const int d = std::min({canvas.width(), canvas.height(),
                                std::clamp(extent, editor::minimumStepPixels, editor::maximumStepPixels)});
        mask.rect.setSize(QSize(d, d));
        if (from.right() == box.right()) mask.rect.moveRight(box.right());
        if (from.bottom() == box.bottom()) mask.rect.moveBottom(box.bottom());
        mask.rect.moveLeft(std::clamp(mask.rect.left(), 0, canvas.width() - d));
        mask.rect.moveTop(std::clamp(mask.rect.top(), 0, canvas.height() - d));
    }
}
bool hitsAnnotation(const RecordingMask& m, QPointF point, qreal tolerance) {
    QPainterPath path;
    if (m.twoPoint()) {
        path.moveTo(m.mark.points.first());
        path.lineTo(m.mark.points.last());
    } else if (m.kind == "pen") path = editor::strokePath(m.mark.points);
    else if (m.kind == "ellipse") path.addEllipse(QRectF(m.rect));
    else if (m.kind == "rectangle") path.addRect(QRectF(m.rect));
    else return QRectF(m.rect).contains(point);
    QPainterPathStroker stroke;
    stroke.setWidth(2 * tolerance + m.mark.size);
    return stroke.createStroke(path).contains(point);
}
}
