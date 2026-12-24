#pragma once
#include "core/RecordingModel.h"
#include "editor/EditDocument.h"

namespace putgd::record {
// Resolve text outlines and picture glyphs on the GUI thread once for a
// revision, before passing the implicitly shared graphics to playback,
// skimming or export.
using LabelPaths = QHash<qsizetype, editor::TextGraphic>;
LabelPaths freezeLabels(const QList<RecordingMask>& masks);
struct FrameOverlays {
    QList<RecordingMask> masks;
    LabelPaths labels;
    quint64 revision = 0;
    FrameOverlays() = default;
    explicit FrameOverlays(const RecordingEdit& edit)
        : masks(edit.masks), labels(freezeLabels(masks)), revision(edit.revision) {}
};
editor::Shape annotationShape(const RecordingMask&);
void paintAnnotation(QPainter&, const RecordingMask&, const editor::TextGraphic* label = nullptr);
void paintAnnotations(QImage&, const QList<RecordingMask>&, const QSize& canvas, qint64 sourceUs, const LabelPaths& labels = {});
void fitAnnotation(RecordingMask&, const QRect&, const QSize& canvas);
void fitText(RecordingMask&, const QSize& canvas);
bool hitsAnnotation(const RecordingMask&, QPointF point, qreal tolerance);
QString annotationLabel(const QString& kind);
QString annotationGlyph(const QString& kind);
}
