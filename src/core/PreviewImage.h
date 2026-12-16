#pragma once
#include <QImage>
#include <QImageWriter>

namespace putgd::preview {
// A scale or format conversion can preserve source text and other metadata.
// Give the synchronous PNG writer a view of only the pixels, while the
// converted image still owns the buffer. Never use this for video posters.
inline bool writePixels(QImageWriter& writer,const QImage& image){
 const auto pixels=image.convertToFormat(image.hasAlphaChannel()?QImage::Format_ARGB32:QImage::Format_RGB32);
 if(pixels.isNull())return false;
 const QImage view(pixels.constBits(),pixels.width(),pixels.height(),pixels.bytesPerLine(),pixels.format());
 return writer.write(view);
}
}
