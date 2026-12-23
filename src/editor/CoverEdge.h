#pragma once
#include <QImage>
#include <QList>
#include <QRect>
namespace putgd::editor::quickRedact {
// A cover's margin above and below its words can reach into the letters of the next line (#3101). Draws `mark` back
// from those letters, never into `box`, the matched words' own box. `others` are the boxes of the words that are not
// matched; `image` is the recognized picture.
//
// On each side the picture is searched from the middle of the nearest line towards the match, for rows that show
// nothing but the match's background over the mark's whole width. The mark may end at the first such rows that are
// more than stand between a letter and its own accent, dot or underscore, so everything on the match's side of them
// stays covered, also when a box sits a little too low or too high. The margin stays whole when there are no such rows,
// when recognition read no line there, and where the picture is transparent.
QRect clearOfLines(const QImage& image,QRect mark,const QRect& box,const QList<QRect>& others);
}
