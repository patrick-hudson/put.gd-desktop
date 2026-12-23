// Text whose lines did not all move by the same number of rows (#2832).
//
// At a fractional display scale a line of text can be 22.5 rows high. Kate and
// Konsole draw every line on whole rows, so after an odd number of lines half
// of the lines moved a row further than the others, and no single offset fits
// the two frames. A place an even number of lines away, where the rounding is
// the same again, then fits better than the right one.
//
// This finds the two neighbouring offsets that explain the frame together and
// puts its lines back on the rows they have in the frame before: a row between
// two lines is repeated or left out. The rest of the tracker sees a frame that
// moved by one offset. The frame before was put on the same rows itself, so the
// halves never add up over a long page.
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace putgd::scroll {

// What the comparison needs of a frame: a value for each cell (a few columns of
// one row) and whether the cell has texture. rows * cells of each.
struct CellRows {
  const uint16_t* cell = nullptr;
  const uint16_t* texture = nullptr;
  int rows = 0;
  int cells = 0;
  const uint16_t* row(int y) const { return cell + size_t(y) * size_t(cells); }
  const uint16_t* textureRow(int y) const { return texture + size_t(y) * size_t(cells); }
};

struct LineShift {
  int offset = 0;             // how far the straightened frame moved, down when positive
  std::vector<int8_t> from;   // row y of the straightened frame is row y + from[y] of the given one
  int gone = -1;              // the row of it, at one end, that the given frame doesn't show any more: only the one before does
  std::vector<uint8_t> stays;  // rows * cells: 1 where the frame shows what stands still and is not to be moved
};

// `given` is the new frame, `before` the last one the tracker placed, as it took
// it (straightened itself), `onScreen` the cells of the last frame as it came:
// what is the same there didn't move. Cells [lo, hi) are compared; `skip` marks
// cells of the frame that never are (blocks of blockRows rows, row by row).
// Nothing where one offset explains the frame, no two do, or the two don't take
// turns line by line.
std::optional<LineShift> unevenLines(const CellRows& given, const CellRows& before, const uint16_t* onScreen, int lo,
                                     int hi, const std::vector<uint8_t>& skip, int blockRows);

}  // namespace putgd::scroll
