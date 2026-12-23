#pragma once
#include <QImage>
#include <QList>
#include <QRect>
namespace putgd::editor::quickRedact {
// A cover's margin above and below its words can reach into the letters of the next line (#3101). Draws `mark` back
// from those letters, never into `box`, the matched words' own box. `others` are the boxes of the words that are not
// matched; `image` is the recognized picture.
//
// On each side the picture is searched from the middle of the nearest line towards the match. The mark may end at the
// first row that is one color over the mark's whole width: everything on the match's side of that row stays covered,
// so a box that sits a little too low or too high shows nothing. What lies on the other side has to be the other
// line's. That is ink that runs on past the mark, or a dot that stands close to that line's ink and not to the match's
// (an "i"). Anything else, such as an underscore between the tall letters of the line below or the ring of an "Å",
// can be the match's own, and the margin stays whole. It also stays whole when no such row exists, when recognition
// read no line there, and where the picture is transparent.
QRect clearOfLines(const QImage& image,QRect mark,const QRect& box,const QList<QRect>& others);
}
