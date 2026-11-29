#pragma once
#include <QColor>
#include <QPainterPath>
#include <QRectF>
#include <QtGlobal>

class QPainter;

// Rounded boxes (#2150): every rounded fill, outline and clip in the app's
// interface goes through these, so corners look the same everywhere.
//
// Why a helper: QPainter draws a pen of 1 device pixel or less with its
// cosmetic line stroker, which splits each step of a curve between two pixels
// with a total of one pixel of ink. Along a corner's diagonal that is about
// 70% of the ink a 1 px line needs, so the outline thinned and stepped around
// every corner. paintRoundedBox() draws the outline as a filled ring instead
// (exact area coverage, the same weight all the way round) and snaps the box
// to device pixels, so a 1 px border stays one crisp device pixel at 1x, 2x
// and fractional scales and the fill and border line up.
namespace putgd::Ui {
enum Corner : unsigned { TopLeft = 1, TopRight = 2, BottomRight = 4, BottomLeft = 8, LeftCorners = TopLeft | BottomLeft, RightCorners = TopRight | BottomRight, TopCorners = TopLeft | TopRight, BottomCorners = BottomLeft | BottomRight, AllCorners = 15 };
// The corner profile: 0 is a circular arc; above 0 the curvature eases in
// along the straight edge (continuous curvature, a "squircle"), using up to
// (1 + smoothing) x radius of each side. Small boxes fall back towards an arc.
inline constexpr qreal cornerSmoothing = 0.6;
// The outline of a box with rounded corners. Geometry only: no device-pixel
// snapping, so it also serves IconArt's 24-unit glyphs.
QPainterPath roundedPath(const QRectF& rect, qreal radius, unsigned corners = AllCorners, qreal smoothing = cornerSmoothing);
// rect with its edges moved to the nearest device pixel under the painter's
// current transform (unchanged when the transform rotates or shears).
QRectF pixelSnapped(const QPainter*, const QRectF& rect);
// A rounded box filling bounds: fill (none when the colour is invalid) and
// an outline of strokeWidth drawn inside bounds. The box is snapped to device
// pixels and the outline is a whole number of device pixels (at least one).
void paintRoundedBox(QPainter*, const QRectF& bounds, const QColor& fill, const QColor& stroke = {}, qreal radius = 6, qreal strokeWidth = 1, unsigned corners = AllCorners);
// The snapped area paintRoundedBox fills, for clipping a picture to a box.
QPainterPath roundedClip(const QPainter*, const QRectF& bounds, qreal radius, unsigned corners = AllCorners);
// A box nested inset pixels inside one of radius outer stays concentric.
constexpr qreal innerRadius(qreal outer, qreal inset) { return outer > inset ? outer - inset : 0; }
}
