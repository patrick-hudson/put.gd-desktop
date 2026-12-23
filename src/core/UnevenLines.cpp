#include "UnevenLines.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace putgd::scroll {
namespace {

// Pieces of a row that vote for an offset each, and how often a piece may occur
// in the other frame before it says nothing.
constexpr int kPieces = 16;
constexpr int kSameMax = 16;
// Offsets that get a closer look: so many, with this share of the best one's votes.
constexpr size_t kLooks = 6;
constexpr double kLookVotes = 0.125;
// A row fits an offset when this share of its textured cells is the same.
constexpr double kRowFits = 0.90;
// One offset explains the frame from here on.
constexpr double kOneOffset = 0.95;
// The two offsets together must explain this share of the rows that show
// something, each of them alone at least kEach and kEachRows of them ...
constexpr double kBoth = 0.90;
constexpr double kEach = 0.05;
constexpr int kEachRows = 8;
// ... in an overlap of at least so many rows, and no other place comes near.
// When the two offsets explain nearly every shown row (kExact), a rival at a
// repeating row pitch (e.g. identical icons filling most of every row while
// unique names fill less than kClear, #3447) still stands apart if it leaves at
// least kEach and kEachRows rows unexplained. Non-zero steps under kLineRows
// need the same kExact bar.
constexpr int kRowsNeeded = 48;
constexpr double kClear = 0.15;
constexpr double kExact = 0.99;
// Lines take turns: from one offset to the other and back at least so often. A
// single band that moved a row further is a redraw caught half way.
constexpr int kTurns = 3;
// No line of text is lower than this; a shorter way is no line's.
constexpr int kLineRows = 8;
// What it costs to change from one offset to the other between two blank rows,
// between two that show the same (the middle of a letter), and elsewhere; a row
// that doesn't fit costs 1.
constexpr double kChange = 0.6;
constexpr double kInside = 3.0;
constexpr double kCut = 6.0;
// A row of a header is the same when its cells are no further apart than this
// (TrackerOptions::cellTolerance): a shade more or less is no movement.
constexpr int kSameCell = 480;
// A cell stands still when this many of the five around it in its column do.
constexpr int kStillRows = 3;

struct Rows {
  const CellRows& cur;
  const CellRows& ref;
  const uint16_t* refGiven;
  int lo, hi;
  const std::vector<uint8_t>& skip;
  int blockRows;
  int top, bottom;  // the rows between a header and a footer that stand still
  // Whether the cell is there `d` or `d` + 1 rows further down in the frame
  // before, straightened or as it came. A straightened cell alone would keep a
  // mistake alive: where every line begins with the same digit, what was once
  // left on its row looks as if it stood still for good.
  bool moved(int y, int c, int d) const {
    const uint16_t a = cur.row(y)[c];
    const size_t at = size_t(y + d) * size_t(cur.cells) + size_t(c), below = at + size_t(cur.cells);
    return a == ref.cell[at] || a == ref.cell[below] || a == refGiven[at] || a == refGiven[below];
  }
  const uint8_t* skipRow(int y) const { return &skip[size_t(y / blockRows) * size_t(cur.cells)]; }
};

uint64_t mix(uint64_t h, uint64_t v) {
  h ^= v;
  h *= 0x9E3779B97F4A7C15ull;
  return h ^ (h >> 29);
}

// The rows between a header and a footer: from both ends of the frame the rows
// that stayed, as far as they show something that is nowhere else on it. A
// blank row that stayed is the page's.
std::pair<int, int> betweenBars(const CellRows& f, const uint16_t* onScreen) {
  const int H = f.rows, C = f.cells;
  std::vector<uint64_t> row(static_cast<size_t>(H));
  for (int y = 0; y < H; ++y) {
    uint64_t h = 1;
    for (int c = 0; c < C; ++c) h = mix(h, f.row(y)[c]);
    row[size_t(y)] = h;
  }
  const auto stayed = [&](int y) {
    return std::equal(f.row(y), f.row(y) + C, onScreen + size_t(y) * size_t(C),
                      [](uint16_t a, uint16_t b) { return std::abs(int(a) - int(b)) <= kSameCell; });
  };
  int a = 0, b = H;
  while (a < H && stayed(a)) ++a;
  while (b > a && stayed(b - 1)) --b;
  const auto page = [&](int y) { return std::find(row.begin() + a, row.begin() + b, row[size_t(y)]) != row.begin() + b; };
  while (a > 0 && page(a - 1)) --a;
  while (b < H && page(b)) ++b;
  return {a, b};
}

// The pieces of every row, 0 where one shows nothing or is skipped.
std::vector<uint64_t> pieces(const CellRows& f, const Rows& r, bool withSkip) {
  std::vector<uint64_t> out(size_t(f.rows) * kPieces, 0);
  const int n = r.hi - r.lo;
  for (int y = 0; y < f.rows; ++y) {
    const uint16_t *cell = f.row(y), *tex = f.textureRow(y);
    const uint8_t* skip = withSkip ? r.skipRow(y) : nullptr;
    for (int k = 0; k < kPieces; ++k) {
      const int a = r.lo + n * k / kPieces, b = r.lo + n * (k + 1) / kPieces;
      uint64_t h = uint64_t(k) + 1;
      bool shows = false, hidden = false;
      for (int c = a; c < b; ++c) {
        h = mix(h, cell[c]);
        shows |= tex[c] != 0;
        hidden |= skip && skip[c];
      }
      if (shows && !hidden) out[size_t(y) * kPieces + size_t(k)] = h ? h : 1;
    }
  }
  return out;
}

// How many pieces of rows of the frame lie `d` rows further down in the other
// one, for every d (index d + rows). Pieces that stood still don't count.
std::vector<int> votes(const Rows& r, const uint16_t* onScreen) {
  const int H = r.cur.rows;
  const std::vector<uint64_t> a = pieces(r.cur, r, true), b = pieces(r.ref, r, false);
  const int n0 = r.hi - r.lo;
  size_t size = 1;
  while (size < 2 * b.size()) size *= 2;
  std::vector<int32_t> head(size, -1), next(b.size(), -1);
  for (size_t i = b.size(); i-- > 0;) {
    if (!b[i]) continue;
    int32_t& h = head[size_t(b[i]) & (size - 1)];
    next[i] = h;
    h = int32_t(i);
  }
  std::vector<int> out(size_t(2 * H) + 1, 0);
  int rows[kSameMax];
  for (size_t i = size_t(r.top) * kPieces; i < size_t(r.bottom) * kPieces; ++i) {
    if (!a[i]) continue;
    const int y = int(i / kPieces), k0 = int(i % kPieces);
    const int from = r.lo + n0 * k0 / kPieces, to = r.lo + n0 * (k0 + 1) / kPieces;
    const uint16_t* now = r.cur.row(y);
    if (std::equal(now + from, now + to, onScreen + size_t(y) * size_t(r.cur.cells) + from)) continue;
    int n = 0;
    for (int32_t j = head[size_t(a[i]) & (size - 1)]; j >= 0; j = next[size_t(j)]) {
      if (b[size_t(j)] != a[i]) continue;
      if (n == kSameMax) {
        n = 0;
        break;
      }
      rows[n++] = int(size_t(j) / kPieces);
    }
    for (int k = 0; k < n; ++k) ++out[size_t(rows[k] - y + H)];
  }
  return out;
}

// Which rows fit the offsets d and d + 1.
struct Fit {
  int d = 0;
  int lo = 0, hi = 0;            // the frame's rows that both offsets have in the other one
  std::vector<uint8_t> row;      // per row: bit 0 fits d, bit 1 fits d + 1; 4 shows nothing
  std::vector<uint8_t> stays;    // per cell column
  int shown = 0, first = 0, second = 0, only[2] = {0, 0};
  int explained() const { return first + only[1]; }
  double one() const { return shown ? double(std::max(first, second)) / shown : 0; }
  double both() const { return shown ? double(explained()) / shown : 0; }
};

Fit fit(const Rows& r, const uint16_t* onScreen, int d) {
  const int H = r.cur.rows, C = r.cur.cells;
  Fit f;
  f.d = d;
  f.lo = std::max(r.top, r.top - d);
  f.hi = std::min(r.bottom, r.bottom - d - 1);
  f.row.assign(size_t(H), 4);
  f.stays.assign(size_t(C), 0);
  if (f.hi - f.lo < kRowsNeeded) return f;
  // Columns that stand still (a side bar, a scroll bar) say nothing here. What
  // every line begins with (a 0, a bracket) looks the same in place and moved.
  std::vector<int> still(size_t(C), 0), moved(size_t(C), 0);
  for (int y = f.lo; y < f.hi; ++y) {
    const uint16_t *a = r.cur.row(y), *ta = r.cur.textureRow(y), *g = onScreen + size_t(y) * size_t(C);
    const uint8_t* skip = r.skipRow(y);
    for (int c = 0; c < C; ++c) {
      if (!ta[c] || skip[c]) continue;
      still[size_t(c)] += a[c] == g[c];
      moved[size_t(c)] += r.moved(y, c, d);
    }
  }
  for (size_t c = 0; c < size_t(C); ++c) f.stays[c] = still[c] > 2 * moved[c];
  for (int y = f.lo; y < f.hi; ++y) {
    const uint16_t *a = r.cur.row(y), *ta = r.cur.textureRow(y);
    const uint8_t* skip = r.skipRow(y);
    int fits = 0, shown = 0;
    for (int k = 0; k < 2; ++k) {
      const uint16_t *b = r.ref.row(y + d + k), *tb = r.ref.textureRow(y + d + k);
      const uint8_t* there = r.skipRow(y + d + k);
      int n = 0, same = 0;
      for (int c = r.lo; c < r.hi; ++c) {
        const int in = ((ta[c] | tb[c]) != 0) & !f.stays[size_t(c)] & !skip[c] & !there[c];
        n += in;
        same += in & (a[c] == b[c]);
      }
      shown = std::max(shown, n);
      if (same >= kRowFits * n) fits |= 1 << k;
    }
    if (!shown) continue;
    f.row[size_t(y)] = uint8_t(fits);
    ++f.shown;
    f.first += fits & 1;
    f.second += fits >> 1;
    if (fits == 1 || fits == 2) ++f.only[fits - 1];
  }
  return f;
}

// After how many rows the lines are rounded the same way again: 45 for lines of
// 22.5. 0 where the rows that are known don't say.
int period(const Fit& f) {
  const int n = f.hi - f.lo, all = f.only[0] + f.only[1];
  std::vector<int> a, b;
  int from = 0, to = 0, least = all / 50 + 1;
  for (int p = 2 * kLineRows; 2 * p <= n; ++p) {
    a.assign(size_t(p), 0);
    b.assign(size_t(p), 0);
    for (int y = f.lo; y < f.hi; ++y) {
      const uint8_t v = f.row[size_t(y)];
      if (v == 1) ++a[size_t(y % p)];
      if (v == 2) ++b[size_t(y % p)];
    }
    int off = 0;
    for (size_t k = 0; k < size_t(p); ++k) off += std::min(a[k], b[k]);
    // The first stretch of periods that fit; in it the ones that fit best.
    if (off > all / 50) {
      if (from) break;
      continue;
    }
    if (off < least) {
      from = p;
      least = off;
    }
    if (off == least) to = p;
  }
  return (from + to) / 2;
}

}  // namespace

std::optional<LineShift> unevenLines(const LineFrames& frames, int lo, int hi, const std::vector<uint8_t>& excluded,
                                     const std::vector<uint8_t>& pinned, int blockRows) {
  const CellRows &cur = frames.given, &ref = frames.before;
  const uint16_t* onScreen = frames.onScreen;
  const int H = cur.rows, C = cur.cells;
  std::vector<uint8_t> skip = excluded;
  for (size_t i = 0; i < skip.size(); ++i) skip[i] |= pinned[i];
  const auto [top, bottom] = betweenBars(cur, onScreen);
  const Rows rows{cur, ref, frames.beforeGiven, lo, hi, skip, blockRows, top, bottom};
  const std::vector<int> v = votes(rows, onScreen);
  const auto at = [&](int d) { return std::abs(d) < H ? v[size_t(d + H)] : 0; };
  std::vector<int> looks;
  std::vector<uint8_t> taken(v.size() + 2, 0);
  int first = 0;
  while (looks.size() < kLooks) {
    int d = 0, most = 0;
    for (int e = 1 - H; e < H - 1; ++e)
      if (!taken[size_t(e + H)] && at(e) + at(e + 1) > most) {
        most = at(e) + at(e + 1);
        d = e;
      }
    first = std::max(first, most);
    if (!most || most < kLookVotes * first) break;
    looks.push_back(d);
    for (int e = d - 1; e <= d + 1; ++e) taken[size_t(e + H)] = 1;
  }
  // The usual case: nowhere do both of two neighbours have a share of the votes.
  const auto shared = [&](int d) { return std::min(at(d), at(d + 1)) >= kEach / 2 * (at(d) + at(d + 1)); };
  if (std::none_of(looks.begin(), looks.end(), shared)) return {};
  std::vector<Fit> fits;
  size_t most = 0;
  for (int d : looks) {
    fits.push_back(fit(rows, onScreen, d));
    if (fits.back().explained() > fits[most].explained()) most = fits.size() - 1;
  }
  const Fit& pick = fits[most];
  const bool exact = pick.both() >= kExact;
  const bool nonZero = pick.d != 0 && pick.d != -1;
  const bool rival = std::any_of(fits.begin(), fits.end(), [&](const Fit& f) {
    if (&f == &pick || f.shown < kRowsNeeded || 2 * f.shown < pick.shown) return false;
    if (f.both() <= pick.both() - kClear) return false;
    return !(exact && f.both() <= pick.both() - kEach && f.shown - f.explained() >= kEachRows);
  });
  if (!nonZero || (std::abs(pick.d) < kLineRows && !exact) || pick.shown < kRowsNeeded || pick.both() < kBoth ||
      pick.one() >= kOneOffset || rival ||
      std::min(pick.only[0], pick.only[1]) < std::max<double>(kEachRows, kEach * pick.shown))
    return {};
  // Every row of the frame gets one of the two offsets: where the rows are
  // known by what fits, elsewhere by the rounding coming round again.
  std::vector<double> cost(size_t(2 * H), 0);
  const int p = period(pick);
  std::vector<int> a(size_t(std::max(p, 1)), 0), b = a;
  if (p)
    for (int y = pick.lo; y < pick.hi; ++y) {
      a[size_t(y % p)] += pick.row[size_t(y)] == 1;
      b[size_t(y % p)] += pick.row[size_t(y)] == 2;
    }
  for (int y = 0; y < H; ++y) {
    if (y >= pick.lo && y < pick.hi) {
      const uint8_t fits = pick.row[size_t(y)];
      if (fits != 1 && fits != 2) continue;
      cost[size_t(2 * y) + (fits == 1)] = 1;
    } else if (p && a[size_t(y % p)] != b[size_t(y % p)]) {
      cost[size_t(2 * y) + (a[size_t(y % p)] > b[size_t(y % p)])] = 1;
    }
  }
  // The cheapest way through, changing between two rows that show the same.
  std::vector<double> sum(size_t(2 * H), 0);
  std::vector<uint8_t> change(size_t(2 * H), 0);
  for (size_t k = 0; k < 2; ++k) sum[k] = cost[k];
  for (int y = 1; y < H; ++y) {
    bool same = true, blank = true;
    const uint16_t *r0 = cur.row(y - 1), *r1 = cur.row(y), *t = cur.textureRow(y);
    const uint8_t *skip0 = rows.skipRow(y - 1), *skip1 = rows.skipRow(y);
    for (int c = 0; c < C && same; ++c) {
      if (pick.stays[size_t(c)] || skip0[c] || skip1[c]) continue;
      same = r0[c] == r1[c];
      blank &= t[c] == 0;
    }
    const double turn = !same ? kCut : blank ? kChange : kInside;
    for (size_t k = 0; k < 2; ++k) {
      const double stay = sum[size_t(2 * y - 2) + k], other_ = sum[size_t(2 * y - 2) + 1 - k] + turn;
      change[size_t(2 * y) + k] = other_ < stay;
      sum[size_t(2 * y) + k] = std::min(stay, other_) + cost[size_t(2 * y) + k];
    }
  }
  std::vector<uint8_t> second(static_cast<size_t>(H));
  size_t k = sum[size_t(2 * H - 1)] < sum[size_t(2 * H - 2)];
  for (int y = H - 1; y >= 0; --y) {
    second[size_t(y)] = uint8_t(k);
    if (change[size_t(2 * y) + k]) k = 1 - k;
  }
  int turns = 0;
  for (int y = pick.lo + 1; y < pick.hi; ++y) turns += second[size_t(y)] != second[size_t(y - 1)];
  if (turns < kTurns) return {};
  // As one offset: that of the rows at the end where new ones come in, so that
  // all of those are there. A row that falls out at the other end is known.
  LineShift out;
  out.stays.resize(size_t(H) * size_t(C));
  const auto same = [&](int y, int c) { return cur.row(y)[c] == onScreen[size_t(y) * size_t(C) + size_t(c)]; };
  const auto known = [&](int y) { return y >= pick.lo && y < pick.hi; };
  const auto stands = [&](int y, int c) {
    return known(y) && cur.textureRow(y)[c] && same(y, c) && !rows.moved(y, c, pick.d);
  };
  for (int c = 0; c < C; ++c)
    for (int y = 0, n = stands(0, c) + stands(1, c); y < H; ++y) {
      n += stands(y + 2, c) - stands(y - 3, c);
      out.stays[size_t(y) * size_t(C) + size_t(c)] =
          pick.stays[size_t(c)] | (n >= kStillRows) | excluded[size_t(y / blockRows) * size_t(C) + size_t(c)];
    }
  // A pinned block that shows what it showed before, and not only what moved there.
  for (int y0 = 0; y0 < H; y0 += blockRows)
    for (int c = 0; c < C; ++c) {
      if (!pinned[size_t(y0 / blockRows) * size_t(C) + size_t(c)]) continue;
      const int y1 = std::min(y0 + blockRows, H);
      bool stay = true, moves = false;
      for (int y = y0; y < y1 && stay; ++y) {
        stay = same(y, c);
        moves |= known(y) && cur.textureRow(y)[c] && rows.moved(y, c, pick.d);
      }
      for (int y = y0; y < y1 && stay && !moves; ++y) out.stays[size_t(y) * size_t(C) + size_t(c)] = 1;
    }
  const int base = second[size_t(pick.d > 0 ? bottom - 1 : top)];
  out.offset = pick.d + base;
  out.from.assign(size_t(H), 0);
  std::vector<uint8_t> have(size_t(H), 0);
  for (int y = top; y < bottom; ++y) {
    const int to = y + second[size_t(y)] - base;
    if (to < top || to >= bottom) continue;
    out.from[size_t(to)] = int8_t(y - to);
    have[size_t(to)] = 1;
  }
  // Between two lines the row above is repeated. At the frame's edge the row
  // isn't on it any more.
  for (int y = top; y < bottom; ++y)
    if (!have[size_t(y)]) {
      if (y == top || y == bottom - 1) out.gone = y;
      if (y > top) out.from[size_t(y)] = int8_t(out.from[size_t(y - 1)] - 1);
    }
  return out;
}

}  // namespace putgd::scroll
