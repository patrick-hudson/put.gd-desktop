#pragma once
#include "core/RecordingModel.h"
#include "editor/EditDocument.h"

namespace putgd::record {
editor::Shape annotationShape(const RecordingMask&);
void paintAnnotation(QPainter&, const RecordingMask&);
void paintAnnotations(QImage&, const QList<RecordingMask>&, const QSize& canvas, qint64 sourceUs);
void fitAnnotation(RecordingMask&, const QRect&, const QSize& canvas);
void fitText(RecordingMask&, const QSize& canvas);
bool hitsAnnotation(const RecordingMask&, QPointF point, qreal tolerance);
QString annotationLabel(const QString& kind);
QString annotationGlyph(const QString& kind);
}
