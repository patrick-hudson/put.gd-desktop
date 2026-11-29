#include "RoundedBox.h"
#include <QPainter>
#include <QTransform>
#include <algorithm>
#include <cmath>

namespace putgd::Ui {
namespace {
// One corner, in the frame of the corner point c: `along` points along the
// incoming edge, `down` along the outgoing one. The profile follows Figma's
// corner smoothing: a cubic eases from the edge into a circular arc of radius
// r centred on the plain corner's centre, and a mirrored cubic eases out.
void addCorner(QPainterPath& path, const QPointF& c, const QPointF& along, const QPointF& down, qreal r, qreal smoothing) {
    if (r <= 0) { path.lineTo(c); return; }
    constexpr qreal pi = 3.14159265358979323846;
    const qreal s = std::clamp<qreal>(smoothing, 0, 1);
    const qreal p = (1 + s) * r;                      // how much of each edge the corner uses
    const qreal arcAngle = (pi / 2) * (1 - s);        // the arc keeps this much of the 90 degrees
    const qreal arcSide = std::sin(arcAngle / 2) * r * std::sqrt(2.0);
    const qreal alpha = (pi / 2 - arcAngle) / 2;
    const qreal beta = (pi / 4) * s;
    const qreal reach = r * std::tan(alpha / 2);
    const qreal cc = reach * std::cos(beta), dd = cc * std::tan(beta);
    const qreal b = (p - arcSide - cc - dd) / 3, a = 2 * b;
    auto at = [&](qreal u, qreal v) { return c + along * (u - p) + down * v; };
    // Ease in along the edge.
    path.lineTo(at(0, 0));
    if (s > 0) path.cubicTo(at(a, 0), at(a + b, 0), at(a + b + cc, dd));
    // The arc, as one cubic (error below 0.03% of r for 90 degrees).
    const QPointF centre = c - along * r + down * r;
    const QPointF from = at(a + b + cc, dd), to = at(a + b + cc + arcSide, dd + arcSide);
    const qreal k = 4.0 / 3.0 * std::tan(arcAngle / 4) * r;
    auto tangent = [&](const QPointF& point) {
        const QPointF radial = (point - centre) / r;
        // Perpendicular to the radius, pointing the way the outline travels.
        QPointF t(-radial.y(), radial.x());
        if (t.x() * (along.x() + down.x()) + t.y() * (along.y() + down.y()) < 0) t = -t;
        return t;
    };
    if (arcAngle > 1e-6) path.cubicTo(from + tangent(from) * k, to - tangent(to) * k, to);
    // Ease out along the next edge.
    const qreal v = dd + arcSide;
    if (s > 0) path.cubicTo(at(p, v + cc), at(p, v + b + cc), at(p, p));
}
}

QPainterPath roundedPath(const QRectF& input, qreal radius, unsigned corners, qreal smoothing) {
    QPainterPath path;
    const QRectF r = input.normalized();
    if (r.isEmpty()) return path;
    const qreal budget = std::min(r.width(), r.height()) / 2;
    qreal radiusUsed = std::clamp<qreal>(radius, 0, budget), s = std::max<qreal>(0, smoothing);
    // A box too small for the eased corner gives up smoothing before radius.
    if (radiusUsed > 0 && (1 + s) * radiusUsed > budget) s = std::max<qreal>(0, budget / radiusUsed - 1);
    const qreal rTL = corners & TopLeft ? radiusUsed : 0, rTR = corners & TopRight ? radiusUsed : 0, rBR = corners & BottomRight ? radiusUsed : 0, rBL = corners & BottomLeft ? radiusUsed : 0;
    const qreal reachTL = (1 + s) * rTL;
    path.moveTo(r.left() + reachTL, r.top());
    addCorner(path, r.topRight(), {1, 0}, {0, 1}, rTR, s);
    addCorner(path, r.bottomRight(), {0, 1}, {-1, 0}, rBR, s);
    addCorner(path, r.bottomLeft(), {-1, 0}, {0, -1}, rBL, s);
    addCorner(path, r.topLeft(), {0, -1}, {1, 0}, rTL, s);
    path.closeSubpath();
    return path;
}

QRectF pixelSnapped(const QPainter* painter, const QRectF& rect) {
    if (!painter) return rect;
    const QTransform& t = painter->deviceTransform();
    if (t.type() > QTransform::TxScale) return rect;
    bool invertible = false;
    const QTransform back = t.inverted(&invertible);
    if (!invertible) return rect;
    const QRectF device = t.mapRect(rect);
    const QRectF snapped(QPointF(std::round(device.left()), std::round(device.top())), QPointF(std::round(device.right()), std::round(device.bottom())));
    return back.mapRect(snapped);
}

namespace {
// The painter's device pixels per logical pixel, along x and y.
QPointF deviceScale(const QPainter* painter) {
    const QTransform& t = painter->deviceTransform();
    if (t.type() > QTransform::TxScale) return {1, 1};
    return {std::abs(t.m11()) > 0 ? std::abs(t.m11()) : 1, std::abs(t.m22()) > 0 ? std::abs(t.m22()) : 1};
}
}

QPainterPath roundedClip(const QPainter* painter, const QRectF& bounds, qreal radius, unsigned corners) {
    return roundedPath(pixelSnapped(painter, bounds), radius, corners);
}

void paintRoundedBox(QPainter* p, const QRectF& bounds, const QColor& fill, const QColor& stroke, qreal radius, qreal strokeWidth, unsigned corners) {
    if (!p || bounds.isEmpty()) return;
    const QRectF box = pixelSnapped(p, bounds);
    if (box.isEmpty()) return;
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setPen(Qt::NoPen);
    const QPainterPath outer = roundedPath(box, radius, corners);
    const bool stroked = stroke.isValid() && stroke.alpha() > 0 && strokeWidth > 0;
    // A whole number of device pixels, so straight edges stay crisp.
    const QPointF scale = deviceScale(p);
    const qreal devicePixels = std::max<qreal>(1, std::round(strokeWidth * std::min(scale.x(), scale.y())));
    const qreal wx = devicePixels / scale.x(), wy = devicePixels / scale.y();
    if (fill.isValid() && fill.alpha() > 0) {
        p->setBrush(fill);
        // Under an outline the fill stops halfway into the ring: the ring covers its edge, and
        // the fill's colour doesn't tint the ring's antialiased outer pixels.
        p->drawPath(stroked ? roundedPath(box.adjusted(wx / 2, wy / 2, -wx / 2, -wy / 2), innerRadius(radius, std::max(wx, wy) / 2), corners) : outer);
    }
    if (stroked) {
        const QRectF inner = box.adjusted(wx, wy, -wx, -wy);
        QPainterPath ring = outer;
        if (!inner.isEmpty()) {
            ring.addPath(roundedPath(inner, innerRadius(radius, std::max(wx, wy)), corners));
            ring.setFillRule(Qt::OddEvenFill);
        }
        p->setBrush(stroke);
        p->drawPath(ring);
    }
    p->restore();
}
}
