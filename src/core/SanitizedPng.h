#pragma once
#include "Error.h"
#include <QByteArray>
#include <QImage>
#include <QSize>
namespace putgd {
// Structural check for a finalized editor export. Accepts exactly one PNG
// stream with valid CRCs and only pixel/rendering chunks: IHDR, PLTE, tRNS,
// gAMA, cHRM, sRGB, pHYs, IDAT and a final IEND with no trailing bytes.
// Text, EXIF, time, ICC, private and unknown chunks are rejected. This does
// not decode IDAT; pixel admission remains the caller's separate check.
Error inspectSanitizedPng(const QByteArray&,QSize* size=nullptr);
// Verifies a single-stream 8-bit RGB or RGBA PNG against its decoded pixels,
// rejects any hidden colour under fully transparent pixels (alpha == 0), and
// strips all ancillary/metadata chunks so only IHDR, IDAT and IEND remain.
// Returns empty on any mismatch or unsupported format so callers fall back to
// a fresh pixel encode.
QByteArray sanitizePngBytes(const QByteArray& png,const QImage& decoded);
}
