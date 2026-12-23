#pragma once
#include <QImage>
#include <QList>
#include <QPoint>
#include <functional>
#include <memory>

// #3220: a red wavy spelling line runs through the feet of the letters above it, and text recognition misreads them. The
// line is drawn half transparent and repeats every few pixels, so its color and its strength at each place can be learnt
// from the gaps between the letters, and what is under it computed back. Only the copy of the picture that is read is
// cleaned this way (TextJob), never the picture itself. A page without such a line stays as it is, to the pixel.
namespace putgd {
class SpellingLines {
public:
 // A cleaned part of the picture (RGB32) and where it belongs.
 struct Patch {QPoint at;QImage pixels;};
 explicit SpellingLines(int height);
 ~SpellingLines();
 // The picture's rows from top to bottom, in strips of any height: opaque RGB32, all of one width.
 void add(const QImage& strip);
 // After the last strip: the cleaned parts, none when the page has no spelling line or when stopped() says so on the way.
 QList<Patch> clean(const std::function<bool()>& stopped={});
private:
 struct Private;
 std::unique_ptr<Private> d;
};
}
