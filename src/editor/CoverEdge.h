#pragma once
#include <QImage>
#include <QList>
#include <QRect>
namespace putgd::editor::quickRedact {
// A cover's margin above its words can reach into the line above, such as the tail of a Q (#3101). Draws the top of
// `mark` back from such a tail, never into `box`, the matched words' own box. `others` are the boxes of the words that
// are not matched; `image` is the recognized picture.
//
// The margin is there for ink of the words that their box missed, so it only gives way where the picture rules that
// out: the rows right above the box are empty, more of them than between a letter and its accent, and what stands
// above those comes down from outside the mark without a break. Otherwise it stays whole, also when recognition read no
// line above and where the picture is transparent. The margin below always stays whole: an underscore stands as far
// from its word as the tops of the next line do.
QRect clearOfLineAbove(const QImage& image,QRect mark,const QRect& box,const QList<QRect>& others);
}
