// Scrolling capture at fractional desktop scale (#2708). A page drawn the way
// GTK 4 draws at 125% or 150%: the content is laid out in whole logical
// pixels, scrolled by whole logical pixels, and each physical row is the
// area-weighted mean (a box filter) of the logical rows it covers. One wheel
// notch moves 106.25 or 107.5 physical rows at 125%, so every edge lands on
// a new quarter-pixel phase each step and no whole-pixel offset reproduces
// the frame before. The tracker must place every move within half a row of
// where it truly is, or refuse; never anywhere else.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "core/ScrollSubpixel.h"
#include "core/ScrollTracker.h"

using namespace putgd::scroll;

namespace {

int g_fail = 0;

void check(const std::string& name, bool ok) {
  if (!ok) {
    ++g_fail;
    std::fprintf(stderr, "FAIL: %s\n", name.c_str());
  }
}

struct Buf {
  int w = 0, h = 0;
  std::vector<uint8_t> px;
  FrameView view() const { return {px.data(), w, h, std::ptrdiff_t(w) * 4}; }
};

enum class Content {
  GtkRuler,     // the #2708 GTK 4 ruler: barcode, six colour swatches and a label, unique per row
  LabelsOnly,   // a ruler whose rows repeat but for a short number at the left
  Identical,    // every row the same
};

// The page in logical rows, each already at the physical width (columns are
// mapped from logical to physical by nearest; only rows are filtered).
struct FracPage {
  int w = 0;           // physical columns
  int num = 5, den = 4;  // scale = num / den physical pixels per logical pixel
  int logicalRows = 0;
  std::vector<uint8_t> rows;  // logicalRows x w x 4

  double scale() const { return double(num) / den; }
  // What the capture tells the tracker: the stream's scale is not whole.
  TrackerOptions options() const {
    TrackerOptions o;
    o.scale = double(num) / den;
    return o;
  }
  // Physical rows from the page top for a scroll of s whole logical pixels.
  double physical(int s) const { return s * scale(); }

  // The frame GTK draws at scroll s (whole logical pixels), h physical rows.
  // Physical row y covers units [num*s + den*y, num*s + den*y + den) where one
  // unit is 1/num of a logical row and 1/den of a physical one; each unit
  // lies inside one logical row, so the box filter is the mean over units.
  // chromeRows: a header of that many physical rows that stays where it is
  // (a window's title and tool bar over the scrolled area).
  Buf frame(int s, int h, int chromeRows = 0) const { return frameAtUnits((long long)num * s, h, chromeRows); }
  // The frame scrolled by u units (u / den physical rows): an application
  // that does not move by whole logical pixels.
  Buf frameAtUnits(long long u, int h, int chromeRows = 0) const {
    Buf f{w, h, std::vector<uint8_t>(size_t(w) * size_t(h) * 4)};
    std::vector<int> acc(size_t(w) * 3);
    for (int y = 0; y < h; ++y) {
      std::fill(acc.begin(), acc.end(), 0);
      const long long u0 = u + (long long)den * y;
      for (int k = 0; k < den; ++k) {
        const long long lr = std::clamp<long long>((u0 + k) / num, 0, logicalRows - 1);
        const uint8_t* src = rows.data() + size_t(lr) * size_t(w) * 4;
        for (int x = 0; x < w; ++x)
          for (int c = 0; c < 3; ++c) acc[size_t(x) * 3 + c] += src[x * 4 + c];
      }
      uint8_t* dst = f.px.data() + size_t(y) * size_t(w) * 4;
      for (int x = 0; x < w; ++x) {
        for (int c = 0; c < 3; ++c) dst[x * 4 + c] = uint8_t((acc[size_t(x) * 3 + c] + den / 2) / den);
        dst[x * 4 + 3] = 255;
      }
      if (y < chromeRows)
        for (int x = 0; x < w; ++x) {
          // A plain bar with a title and a few buttons, drawn the same every frame.
          const bool ink = (y > 20 && y < 44 && ((x / 6 + y / 4) % 5 == 0) && (x < 600 || (x > 1200 && x % 40 < 24))) || y == chromeRows - 1;
          dst[x * 4] = dst[x * 4 + 1] = dst[x * 4 + 2] = ink ? 30 : 236;
        }
    }
    return f;
  }
};

uint32_t mix(uint32_t v) {
  v ^= v >> 16; v *= 0x7feb352du; v ^= v >> 15; v *= 0x846ca68bu; v ^= v >> 16;
  return v;
}

// Draws the page in logical pixels: rows of 40, every other one shaded, as
// gtk4_ruler.py on the f44 lab guest draws it (#2708).
// Page width in physical pixels: narrower than a real window to keep the test
// quick in a Debug build; the matcher compares every column the same way.
constexpr int kPageW = 800;

FracPage makeFracPage(Content content, int physW, int pageRows, int num = 5, int den = 4) {
  FracPage p;
  p.w = physW; p.num = num; p.den = den;
  p.logicalRows = pageRows * 40;
  p.rows.assign(size_t(p.logicalRows) * size_t(physW) * 4, 0);
  const int logicalW = physW * den / num;
  std::vector<uint8_t> line(size_t(logicalW) * 3);
  auto put = [&](int x0, int x1, uint8_t r, uint8_t g, uint8_t b) {
    for (int x = std::max(0, x0); x < std::min(logicalW, x1); ++x) {
      line[size_t(x) * 3] = b; line[size_t(x) * 3 + 1] = g; line[size_t(x) * 3 + 2] = r;
    }
  };
  for (int ly = 0; ly < p.logicalRows; ++ly) {
    const int row = ly / 40, yy = ly % 40;
    if (row % 2) put(0, logicalW, 48, 51, 69);
    else put(0, logicalW, 33, 36, 48);
    if (content == Content::GtkRuler && yy >= 6 && yy < 34) {
      // The bar code: "10", the row in 11 bits, "01", 8 logical pixels a cell.
      for (int j = 0; j < 15; ++j) {
        const int bit = j < 2 ? (j == 0) : j >= 13 ? (j == 14) : (row >> (12 - j)) & 1;
        put(8 + j * 8, 16 + j * 8, bit ? 255 : 0, bit ? 255 : 0, bit ? 255 : 0);
      }
    }
    if (content == Content::GtkRuler && yy >= 8 && yy < 32) {
      const uint32_t k = uint32_t(row + 2698) * 2654435761u;
      for (int t = 0; t < 6; ++t)
        put(145 + t * 18, 157 + t * 18, uint8_t(k >> (t * 4)), uint8_t(k >> (t * 3 + 5)), uint8_t(row * 37 + t * 53));
    }
    if (content != Content::Identical && yy >= 13 && yy < 27) {
      // A label: glyphs of 7 x 14 logical pixels in 1 px strokes, light on
      // the shading. The GTK ruler's says "GTK4 ROW nnnn hash=..." (unique per
      // row); the labels-only ruler's is a three digit number, the only thing
      // that tells its rows apart.
      const int glyphs = content == Content::GtkRuler ? 44 : 3;
      for (int gch = 0; gch < glyphs; ++gch) {
        const int digit = gch == 0 ? row / 100 % 10 : gch == 1 ? row / 10 % 10 : row % 10;
        const uint32_t key = content == Content::GtkRuler ? mix(uint32_t(row) * 131u + uint32_t(gch)) : mix(uint32_t(digit) + 7u);
        const int gx = 270 + gch * 9;
        for (int cx = 0; cx < 7; ++cx) {
          const uint32_t bits = mix(key + uint32_t(cx) * 977u);
          if ((bits >> ((yy - 13) % 14)) & 1 && ((bits >> 20) & 3)) put(gx + cx, gx + cx + 1, 235, 240, 250);
        }
      }
    }
    if (content == Content::LabelsOnly && yy >= 6 && yy < 34) {
      // Ruler ticks the same on every row.
      for (int j = 0; j < 15; ++j) put(8 + j * 8, 10 + j * 8, 200, 200, 200);
    }
    uint8_t* dst = p.rows.data() + size_t(ly) * size_t(physW) * 4;
    for (int x = 0; x < physW; ++x) {
      const int lx = std::min(logicalW - 1, x * den / num);
      dst[x * 4] = line[size_t(lx) * 3]; dst[x * 4 + 1] = line[size_t(lx) * 3 + 1]; dst[x * 4 + 2] = line[size_t(lx) * 3 + 2]; dst[x * 4 + 3] = 255;
    }
  }
  return p;
}

// GTK 4 takes whole logical pixels of the adjustment: floor of 85.67 per notch
// at 125% on the lab guest (its ruler log).
int scrollAfter(int notches, double perNotch) { return int(std::floor(notches * perNotch + 1e-9)); }

struct StepOutcome {
  int placed = 0, refused = 0, wrong = 0;
  std::string detail;
};

// Runs frames at the given cumulative notch counts. hints: the session's
// per-step hint (notches x pxPerNotch), from notchPx; 0 leaves the steps
// unhinted. claimed[i] are the notches the driver believes it sent for step
// i (a burst the compositor delivered short differs from the true ones).
StepOutcome runSteps(const FracPage& page, const std::vector<int>& at, const std::vector<int>& claimed, int notchPx, double perNotch, int frameH) {
  MemoryCanvas canvas(page.w);
  ScrollTracker tracker(canvas, page.options());
  StepOutcome out;
  const double base = page.physical(scrollAfter(at[0], perNotch));
  long long t = 0;
  for (size_t i = 0; i < at.size(); ++i) {
    const int s = scrollAfter(at[i], perNotch);
    TrackerHint hint;
    if (i > 0 && notchPx > 0 && claimed[i] != 0) {
      hint.known = true;
      hint.offset = claimed[i] * notchPx;
      hint.uncertainty = int(std::lround(0.35 * std::abs(hint.offset))) + 4;
      hint.notchPixels = notchPx;
      hint.sentNotches = claimed[i];
    }
    const TrackResult r = tracker.addFrame(page.frame(s, frameH).view(), hint, t += 700);
    if (i == 0) continue;
    const double truth = page.physical(s) - base;
    char buf[200];
    if (r.status == TrackStatus::Placed) {
      ++out.placed;
      const bool ok = std::fabs(double(r.position) - truth) <= 0.5;
      if (!ok) ++out.wrong;
      std::snprintf(buf, sizeof buf, " [%zu placed %lld true %.2f%s%s%s]", i, r.position, truth, r.recovered ? " recovered" : "",
                    r.byExpectation ? " by-hint" : "", ok ? "" : " WRONG");
    } else {
      ++out.refused;
      std::snprintf(buf, sizeof buf, " [%zu %s %s true %.2f]", i, toString(r.status), toString(r.reason), truth);
    }
    out.detail += buf;
  }
  return out;
}

void report(const std::string& name, const StepOutcome& o) {
  std::printf("%-48s placed=%d refused=%d wrong=%d%s\n", name.c_str(), o.placed, o.refused, o.wrong, o.detail.c_str());
}

std::vector<int> cumulative(const std::vector<int>& steps) {
  std::vector<int> at{0};
  for (int n : steps) at.push_back(at.back() + n);
  return at;
}

// The real lab sequence (#2708, frames125): +1 x6, +3 x4, +2 x2, -3, -1. At
// 125% every move must be placed, within half a row.
void testGtkRulerFollows(int num, int den, double perNotchLogical, const char* label) {
  const FracPage page = makeFracPage(Content::GtkRuler, kPageW, 200, num, den);
  const std::vector<int> steps{1, 1, 1, 1, 1, 1, 3, 3, 3, 3, 2, 2, -3, -1};
  const std::vector<int> at = cumulative(steps);
  std::vector<int> claimed{0};
  claimed.insert(claimed.end(), steps.begin(), steps.end());
  const int notchPx = int(std::lround(perNotchLogical * num / den));
  for (int hinted : {1, 0}) {
    const StepOutcome o = runSteps(page, at, claimed, hinted ? notchPx : 0, perNotchLogical, 800);
    const std::string name = std::string(label) + (hinted ? " hinted" : " unhinted");
    report(name, o);
    check(name + ": no wrong placement", o.wrong == 0);
    check(name + ": every move placed", o.refused == 0);
  }
}

// Fresh pairs of the same page at every quarter-pixel phase: one step of 1
// to 3 notches from four starting phases, unhinted.
void testGtkRulerFreshPairs() {
  const FracPage page = makeFracPage(Content::GtkRuler, kPageW, 200);
  int wrong = 0, refused = 0, n = 0;
  std::string detail;
  for (int start = 0; start < 4; ++start)
    for (int notches : {1, 3, -2}) {
      const int s0 = 400 + start * 85;  // the four quarter-pixel phases of 1.25
      const int s1 = s0 + (notches > 0 ? scrollAfter(notches, 85.67) : -scrollAfter(-notches, 85.67));
      MemoryCanvas canvas(page.w);
      ScrollTracker tracker(canvas, page.options());
      tracker.addFrame(page.frame(s0, 800).view(), {}, 0);
      const TrackResult r = tracker.addFrame(page.frame(s1, 800).view(), {}, 700);
      const double truth = page.physical(s1) - page.physical(s0);
      ++n;
      if (r.status != TrackStatus::Placed) { ++refused; detail += " refused(" + std::to_string(truth) + ")"; }
      else if (std::fabs(double(r.position) - truth) > 0.5) { ++wrong; detail += " WRONG(" + std::to_string(r.position) + " vs " + std::to_string(truth) + ")"; }
    }
  std::printf("%-48s pairs=%d refused=%d wrong=%d%s\n", "125% GTK ruler fresh pairs", n, refused, wrong, detail.c_str());
  check("fresh pairs: no wrong placement", wrong == 0);
  check("fresh pairs: every pair placed", refused == 0);
}

// The hint is one ruler period (50 physical rows, two at 100) off the truth,
// both ways: what a skipped or doubled notch on a repeating page looks like.
// Placed where it truly is, or refused; never on the hint's alias.
void testBiasedHint() {
  const FracPage page = makeFracPage(Content::GtkRuler, kPageW, 200);
  int wrong = 0;
  std::string detail;
  for (int bias : {-100, -50, 50, 100}) {
    const int s0 = 300, s1 = s0 + scrollAfter(2, 85.67);
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas, page.options());
    tracker.addFrame(page.frame(s0, 800).view(), {}, 0);
    const double truth = page.physical(s1) - page.physical(s0);
    TrackerHint hint{true, int(std::lround(truth)) + bias, int(std::lround(0.35 * std::abs(truth + bias))) + 4, 107, 2};
    const TrackResult r = tracker.addFrame(page.frame(s1, 800).view(), hint, 700);
    if (r.status == TrackStatus::Placed && std::fabs(double(r.position) - truth) > 0.5) {
      ++wrong;
      detail += " bias " + std::to_string(bias) + " placed " + std::to_string(r.position) + " true " + std::to_string(truth);
    }
  }
  std::printf("%-48s wrong=%d%s\n", "125% GTK ruler, hint one period off", wrong, detail.c_str());
  check("biased hint: never on the alias", wrong == 0);
}

// A 3-notch burst that the compositor delivered as 2: the driver's hint says
// three notches. Placed at the two it moved, or refused.
void testShortBurst() {
  const FracPage page = makeFracPage(Content::GtkRuler, kPageW, 200);
  // Steps of one notch to learn the pace, then bursts claimed as 3 that
  // moved 2, then a burst claimed 3 that moved 3.
  const std::vector<int> steps{1, 1, 2, 2, 3};
  const std::vector<int> at = cumulative(steps);
  const std::vector<int> claimed{0, 1, 1, 3, 3, 3};
  const StepOutcome o = runSteps(page, at, claimed, 107, 85.67, 800);
  report("125% GTK ruler, 3-notch burst delivered 2", o);
  check("short burst: never forced to the claimed notches", o.wrong == 0);
}

// The page under a header that stays put (64 rows of a window's bars): one
// notch, the same frame again (the page came to rest), one more notch.
// Nightly placed the last step of a linear-blend version of this at 57 for
// a true 214 (#2708, the #2741 owner's replay). Placed exactly, or refused.
void testUnderStillChrome() {
  const FracPage page = makeFracPage(Content::GtkRuler, kPageW, 200);
  for (int hinted : {1, 0}) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas, page.options());
    const int at[] = {0, 1, 1, 2, 3};
    int wrong = 0;
    std::string detail;
    long long t = 0;
    for (int i = 0; i < 5; ++i) {
      const int s = scrollAfter(at[i], 85.67);
      TrackerHint hint;
      const int notches = i ? at[i] - at[i - 1] : 0;
      if (hinted && notches) hint = {true, notches * 107, int(std::lround(0.35 * notches * 107)) + 4, 107, notches};
      const TrackResult r = tracker.addFrame(page.frame(s, 800, 64).view(), hint, t += 700);
      const double truth = page.physical(s);
      if (r.status == TrackStatus::Placed && std::fabs(double(r.position) - truth) > 0.5) {
        ++wrong;
        detail += " step " + std::to_string(i) + " placed " + std::to_string(r.position) + " true " + std::to_string(truth);
      }
    }
    const std::string name = std::string("125% GTK ruler under still chrome") + (hinted ? " hinted" : " unhinted");
    std::printf("%-48s wrong=%d%s\n", name.c_str(), wrong, detail.c_str());
    check(name + ": no wrong placement", wrong == 0);
  }
}

// Pages with nothing that tells one row from the next but a short number, or
// with nothing at all: every step is refused (an honest stop), never placed
// on a look-alike.
void testRepeatingPagesRefuse() {
  for (Content content : {Content::LabelsOnly, Content::Identical}) {
    const FracPage page = makeFracPage(content, kPageW, 200);
    const std::vector<int> steps{1, 1, 1, 3, 2};
    const std::vector<int> at = cumulative(steps);
    std::vector<int> claimed{0};
    claimed.insert(claimed.end(), steps.begin(), steps.end());
    for (int hinted : {1, 0}) {
      const StepOutcome o = runSteps(page, at, claimed, hinted ? 107 : 0, 85.67, 800);
      const std::string name = std::string(content == Content::LabelsOnly ? "125% labels-only ruler" : "125% identical rows") + (hinted ? " hinted" : " unhinted");
      report(name, o);
      check(name + ": no wrong placement", o.wrong == 0);
    }
  }
}

// A repeating page moved by whole periods (#2708, repeat.html at 125%): the
// frame moved, so it is placed where it truly is or skipped; never taken as
// standing still. Told it stood still, the session drops the hints of the step
// that moved it (ScrollSession::dropOwed keeps them only after a skipped
// frame), and the next frame lands a period short with no seam.
void testRepeatingPeriodMoves() {
  const FracPage page = makeFracPage(Content::LabelsOnly, kPageW, 200);
  for (int hinted : {1, 0}) {
    // Its rows alternate two shades: a period is two rows.
    for (int k : {2, 4, 6, 8, 10}) {
      MemoryCanvas canvas(page.w);
      ScrollTracker tracker(canvas, page.options());
      tracker.addFrame(page.frame(400, 800).view(), {}, 0);
      TrackerHint hint;
      if (hinted) hint = {true, int(std::lround(page.physical(40 * k))), 4, 0, 0};
      const TrackResult r = tracker.addFrame(page.frame(400 + 40 * k, 800).view(), hint, 700);
      const double truth = page.physical(40 * k);
      const std::string name = "125% labels-only ruler, " + std::to_string(k) + " rows" + (hinted ? " hinted" : " unhinted");
      std::printf("%-48s %s %s %lld (true %.2f)\n", name.c_str(), toString(r.status), toString(r.reason), r.position, truth);
      check(name + ": not taken as still", r.status != TrackStatus::NoMovement);
      check(name + ": placed only where it is", r.status != TrackStatus::Placed || std::fabs(double(r.position) - truth) <= 0.5);
    }
  }
}

// The other side: a repeating page held still is still, also while the hint
// says the wheel moved it (a step the page did not take). Its periods fit as
// well as no movement but for the labels; skipped instead, a pause would run
// into lost track.
void testRepeatingStill() {
  const FracPage page = makeFracPage(Content::LabelsOnly, kPageW, 200);
  for (int hinted : {1, 0}) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas, page.options());
    tracker.addFrame(page.frame(400, 800).view(), {}, 0);
    int still = 0, lost = 0;
    for (int i = 1; i <= 8; ++i) {
      TrackerHint hint;
      if (hinted) hint = {true, 107, 41, 107, 1};
      const TrackResult r = tracker.addFrame(page.frame(400, 800).view(), hint, 700 * i);
      still += r.status == TrackStatus::NoMovement;
      lost += r.state == TrackState::Lost;
    }
    const std::string name = std::string("125% labels-only ruler held still") + (hinted ? ", hint says moved" : " unhinted");
    std::printf("%-48s still=%d/8 lost=%d\n", name.c_str(), still, lost);
    check(name + ": every frame still", still == 8);
    check(name + ": never lost", lost == 0);
  }
}

// A page lost while the user scrolls (no hint) stays lost at a fractional
// scale however they scroll back, so the bar must not tell them to scroll
// back there (#2708). At 100% scrolling back to the image finds it again.
void testLostByHand() {
  for (int den : {4, 1}) {
    const int num = den == 4 ? 5 : 1;
    const FracPage page = makeFracPage(Content::GtkRuler, kPageW, 200, num, den);
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas, page.options());
    int64_t t = 0;
    tracker.addFrame(page.frame(400, 800).view(), {}, t);
    tracker.addFrame(page.frame(420, 800).view(), {}, t += 700);
    for (int i = 0; i < 4; ++i) tracker.addFrame(page.frame(5000 + 37 * i, 800).view(), {}, t += 700);
    const bool lost = tracker.state() == TrackState::Lost;
    TrackState back = TrackState::Lost;
    for (int i = 0; i < 4; ++i) back = tracker.addFrame(page.frame(420, 800).view(), {}, t += 700).state;
    const std::string name = den == 4 ? "125% ruler lost by hand" : "100% ruler lost by hand";
    std::printf("%-48s lost=%d back=%s byHand=%d\n", name.c_str(), lost, back == TrackState::Lost ? "lost" : "found", tracker.recoversByHand());
    check(name + ": lost after the jump", lost);
    if (den == 4) {
      check(name + ": scrolling back does not find it", back == TrackState::Lost);
      check(name + ": reports it cannot recover by hand", !tracker.recoversByHand());
    } else {
      check(name + ": scrolling back finds it", back != TrackState::Lost);
      check(name + ": reports it recovers by hand", tracker.recoversByHand());
    }
  }
}

// The filter itself: at 125% a logical edge on a quarter-pixel phase gives a
// physical row of mixed coverage, as Mutter's real frames show (#2708).
void testBoxFilter() {
  const FracPage page = makeFracPage(Content::Identical, 64, 4);
  // Logical row 40 starts the shaded row: physical 50 exactly at s=0; at
  // s=1 the edge is at 48.75, so physical row 48 is three quarters plain.
  const Buf a = page.frame(0, 60), b = page.frame(1, 60);
  const int plain = 36, shade = 51;  // green of the two shadings
  check("box filter: edge on a whole pixel", a.px[size_t(49) * 64 * 4 + 1] == plain && a.px[size_t(50) * 64 * 4 + 1] == shade);
  const int mixed = b.px[size_t(48) * 64 * 4 + 1];
  check("box filter: quarter-pixel edge mixes", mixed > plain && mixed < shade && std::abs(mixed - (3 * plain + shade + 2) / 4) <= 1);
}

// Frames at the notch counts of the real subsequence 0,2,3,5,7,8,10,12,14
// (gaps of 2, 1, 2, 4, 3, 6, 4 and -3 notches). A 6-notch gap leaves a
// narrow overlap the scale's multiples cannot pin; nothing after it may be
// placed off by a row on its word.
void testGapSequence() {
  const FracPage page = makeFracPage(Content::GtkRuler, kPageW, 200);
  const std::vector<int> at{0, 2, 3, 5, 9, 12, 18, 22, 19};
  std::vector<int> claimed{0};
  for (size_t i = 1; i < at.size(); ++i) claimed.push_back(at[i] - at[i - 1]);
  for (int hinted : {1, 0}) {
    const StepOutcome o = runSteps(page, at, claimed, hinted ? 107 : 0, 85.67, 800);
    const std::string name = std::string("125% GTK ruler, notch gaps") + (hinted ? " hinted" : " unhinted");
    report(name, o);
    check(name + ": no wrong placement", o.wrong == 0);
  }
}

// At 125% an application that does not move by whole logical pixels: by
// whole physical rows (as a browser may), or by any quarter row (a smooth
// scroller). The scale's multiples must never pull these off the image's
// snap.
void testOffGridScrolling() {
  const FracPage page = makeFracPage(Content::GtkRuler, kPageW, 200);
  struct Run {
    const char* name;
    std::vector<long long> units;  // offsets in 1/4 physical rows
  };
  const std::vector<Run> runs{
      {"125% whole-row scrolling", {0, 4 * 100, 4 * 213, 4 * 333, 4 * 440, 4 * 541, 4 * 667, 4 * 560, 4 * 459}},
      {"125% quarter-row scrolling", {0, 402, 853, 1290, 1717, 2159, 2589, 3026, 2611, 2190}},
  };
  for (const Run& run : runs) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas, page.options());
    int placed = 0, wrong = 0, refused = 0;
    std::string detail;
    long long t = 0;
    for (size_t i = 0; i < run.units.size(); ++i) {
      const TrackResult r = tracker.addFrame(page.frameAtUnits(run.units[i], 800).view(), {}, t += 700);
      if (i == 0) continue;
      const double truth = double(run.units[i] - run.units[0]) / page.den;
      char buf[160];
      if (r.status == TrackStatus::Placed) {
        ++placed;
        const bool ok = std::fabs(double(r.position) - truth) <= 0.5;
        wrong += !ok;
        std::snprintf(buf, sizeof buf, " [%zu placed %lld true %.2f%s]", i, r.position, truth, ok ? "" : " WRONG");
      } else {
        ++refused;
        std::snprintf(buf, sizeof buf, " [%zu %s true %.2f]", i, toString(r.reason), truth);
      }
      detail += buf;
    }
    std::printf("%-48s placed=%d refused=%d wrong=%d%s\n", run.name, placed, refused, wrong, detail.c_str());
    check(std::string(run.name) + ": no wrong placement", wrong == 0);
    check(std::string(run.name) + ": every move placed", refused == 0);
  }
}

// A long unhinted run forward and back by irregular bursts of 1 to 3 notches:
// nothing may drift off the page by a row.
void testDriftRun() {
  const FracPage page = makeFracPage(Content::GtkRuler, kPageW, 400);
  uint32_t r = 2708;
  std::vector<int> at{0};
  int dir = 1;
  while (at.size() < 41) {
    r = r * 1664525u + 1013904223u;
    if ((r >> 28) == 0) dir = -dir;
    const int n = dir * int(1 + (r >> 13) % 3);
    const int next = at.back() + n;
    if (next < 0 || next > 75) {
      dir = -dir;
      continue;
    }
    at.push_back(next);
  }
  std::vector<int> claimed{0};
  for (size_t i = 1; i < at.size(); ++i) claimed.push_back(at[i] - at[i - 1]);
  // Unhinted: nothing but the frames keeps the position.
  const StepOutcome o = runSteps(page, at, claimed, 0, 85.67, 800);
  const std::string name = "125% GTK ruler, 40-step drift run unhinted";
  std::printf("%-48s placed=%d refused=%d wrong=%d\n", name.c_str(), o.placed, o.refused, o.wrong);
  if (o.wrong || o.refused) std::printf("%s\n", o.detail.c_str());
  check(name + ": no wrong placement", o.wrong == 0);
  check(name + ": every move placed", o.refused == 0);
}

// The synthetic noise page of the #2708 sweep (dots of ink in 10 of every 18
// rows, from a hash of the row, the column and the row's band of 6), moved by
// fractions of a row: each row of the frame blends the two page rows it covers.
Buf noisePage(int w, int h) {
  Buf b{w, h, std::vector<uint8_t>(size_t(w) * size_t(h) * 4, 240)};
  for (int y = 0; y < h; ++y) {
    uint8_t* row = b.px.data() + size_t(y) * size_t(w) * 4;
    const uint32_t rowHash = uint32_t(y / 6) * 2654435761u;
    for (int x = 0; x < w; ++x) {
      const uint32_t v = rowHash ^ (uint32_t(x / 4) * 2246822519u) ^ (uint32_t(y) * 3266489917u);
      const bool ink = (y % 18) < 10 && ((v >> 17) & 3) == 0;
      row[x * 4] = ink ? uint8_t(30 + (v & 63)) : uint8_t(230 + ((y + x) & 15));
      row[x * 4 + 1] = ink ? uint8_t(20 + ((v >> 8) & 79)) : uint8_t(235);
      row[x * 4 + 2] = ink ? uint8_t(40 + ((v >> 16) & 95)) : uint8_t(240);
      row[x * 4 + 3] = 255;
    }
  }
  return b;
}

Buf blendCrop(const Buf& page, double y0, int h) {
  Buf f{page.w, h, std::vector<uint8_t>(size_t(page.w) * size_t(h) * 4)};
  const int whole = int(std::floor(y0));
  const double fr = y0 - whole;
  for (int y = 0; y < h; ++y) {
    const int a = std::clamp(whole + y, 0, page.h - 1), b = std::clamp(a + 1, 0, page.h - 1);
    const uint8_t* pa = page.px.data() + size_t(a) * size_t(page.w) * 4;
    const uint8_t* pb = page.px.data() + size_t(b) * size_t(page.w) * 4;
    uint8_t* d = f.px.data() + size_t(y) * size_t(page.w) * 4;
    for (int x = 0; x < page.w * 4; ++x) d[x] = uint8_t(std::lround((1.0 - fr) * pa[x] + fr * pb[x]));
  }
  return f;
}

// Sweep config 616, late hints: at 150% a 600-row frame jumps 642.5 rows,
// beyond any overlap with the last placed frame, while the hint, three frames
// late, still says it did not move. The noise page looks nearly the same 432
// rows away (467.5 for 899.5), but the columns do not agree there: the frame
// must be refused, or placed where it is; never on the near-repeat. Told the
// jump, the tracker refuses it: no overlap can show it.
void testBeyondOverlapNearRepeat() {
  const Buf page = noisePage(1200, 3000);
  for (int told : {0, 1}) {
    MemoryCanvas canvas(page.w);
    TrackerOptions o;
    o.scale = 1.5;
    ScrollTracker tracker(canvas, o);
    tracker.addFrame(blendCrop(page, 0, 600).view(), {true, 0, 4, 0, 0}, 0);
    const TrackResult r1 = tracker.addFrame(blendCrop(page, 257.01, 600).view(), {true, 0, 4, 0, 0}, 33);
    // Late, the hints say -257 (a step back three frames ago) and 0; told,
    // they say the steps the page took (+771, then -128.5).
    tracker.addFrame(blendCrop(page, 1028.04, 600).view(), {true, told ? 771 : -257, told ? 274 : 94, 0, 0}, 66);
    const TrackResult r = tracker.addFrame(blendCrop(page, 899.535, 600).view(), {true, told ? -129 : 0, told ? 49 : 4, 0, 0}, 99);
    const bool placed = r.status == TrackStatus::Placed;
    std::printf("%-48s first=%s %lld, jump %s %lld\n", told ? "150% noise, jump past the overlap, told" : "150% noise, jump past the overlap, late hint",
                toString(r1.status), r1.position, toString(r.status), r.position);
    check("beyond overlap: first step placed", r1.status == TrackStatus::Placed && std::llabs(r1.position - 257) <= 1);
    if (told) check("beyond overlap, told: refused", !placed);
    else check("beyond overlap, late hint: refused or placed true", !placed || r.position == 900);
  }
}

// A page that has scrolled on the 125% lattice (whole notches) then stops
// between two lattice rows (smooth scrolling): the fit's own estimate stands,
// it is not pulled half a step to the nearest lattice row.
void testOffLatticeKeepsEstimate() {
  putgd::scroll::subpixel::Matcher m(1.25);
  for (int i = 1; i <= 8; ++i) m.learn(1.25 * i);
  check("lattice learned", m.model() == putgd::scroll::subpixel::Model::Lattice);
  check("on the lattice: snapped", std::fabs(m.snap(11.3) - 11.25) < 1e-9);
  check("off the lattice: kept", std::fabs(m.snap(11.75) - 11.75) < 1e-9);
  check("off the lattice again: kept", std::fabs(m.snap(13.1) - 13.1) < 1e-9);
}

// Still panel widths in physical pixels, of the 800 the frame shows: every
// step is placed up to 100 px, none from 180 (measured: 4, 2 and 1 of 5 at
// 120, 140 and 160). Nightly 82e31cd3d put 2 of 5 steps in the wrong place
// with a panel of 420 to 560 px.
constexpr int kPlacedPanel = 100, kRefusedPanel = 180;

// Paints the right w columns of a frame with a panel that never moves: a
// grid of small dark marks on light grey, like a column of page thumbnails.
void stillPanel(Buf& f, int w) {
  for (int y = 0; y < f.h; ++y)
    for (int x = f.w - w; x < f.w; ++x) {
      const bool ink = (x % 23 < 15) && (y % 31 < 22) && ((mix(uint32_t(x / 3) * 7919u + uint32_t(y / 2) * 104729u) & 3) == 0);
      uint8_t* p = f.px.data() + (size_t(y) * size_t(f.w) + size_t(x)) * 4;
      p[0] = p[1] = p[2] = ink ? 40 : 222;
    }
}

int panelStepsPlaced(int panelW, int* wrong) {
  const FracPage page = makeFracPage(Content::GtkRuler, kPageW, 200);
  MemoryCanvas canvas(page.w);
  ScrollTracker tracker(canvas, page.options());
  int placed = 0;
  *wrong = 0;
  const int base = 400;
  for (int i = 0; i <= 5; ++i) {
    const int s = base + scrollAfter(i, 85.67);
    Buf f = page.frame(s, 800);
    stillPanel(f, panelW);
    TrackerHint hint;
    if (i > 0) hint = {true, 107, 41, 107, 1};
    const TrackResult r = tracker.addFrame(f.view(), hint, 700 * i);
    if (i == 0 || r.status != TrackStatus::Placed) continue;
    ++placed;
    if (std::fabs(double(r.position) - (page.physical(s) - page.physical(base))) > 0.5) ++*wrong;
  }
  return placed;
}

// A still panel beside the page the wheel moves (Papers' thumbnails, #2708).
// With the panel in, the frame shows two motions and the sub-row match
// refuses it: past a narrow panel the capture stops early, a known limit.
// Leaving the still columns out was tried and dropped, because it also
// placed a still page at the movement of a box beside it
// (testStillPageMovingBox, testStillPageBoxUnderHint). Whatever the width,
// no step is placed anywhere but where it is.
void testStillPanel() {
  for (int panelW : {kPlacedPanel, kRefusedPanel, 560}) {
    int wrong = 0;
    const int placed = panelStepsPlaced(panelW, &wrong);
    const std::string name = "125% GTK ruler beside a still panel " + std::to_string(panelW) + " px";
    std::printf("%-48s placed=%d/5 wrong=%d\n", name.c_str(), placed, wrong);
    check(name + ": no wrong placement", wrong == 0);
    if (panelW == kPlacedPanel) check(name + ": every step placed", placed == 5);
    if (panelW >= kRefusedPanel) check(name + ": not placed", placed == 0);
  }
}

// The other side (#2708 adversarial sweep, config 1159): a page held still
// beside a box whose content runs on (a video over half the width). Its own
// columns stand still; were they left out, only the box would be compared and
// the frame placed at the box's movement. Without a hint that the page moved,
// or with one that says it did not, the page stays where it is.
void testStillPageMovingBox() {
  const FracPage page = makeFracPage(Content::GtkRuler, kPageW, 200);
  const Buf noise = noisePage(kPageW, 3000);
  for (int hinted : {0, 1}) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas, page.options());
    int still = 0, placed = 0;
    for (int i = 0; i <= 6; ++i) {
      Buf f = page.frame(400, 800);
      // Columns 400 on, rows 100 to 550: the box, its content 96 rows on a frame.
      const Buf box = blendCrop(noise, 96.0 * i, 450);
      for (int y = 0; y < box.h; ++y)
        std::memcpy(f.px.data() + (size_t(100 + y) * size_t(f.w) + 400) * 4, box.px.data() + (size_t(y) * size_t(box.w) + 400) * 4,
                    size_t(f.w - 400) * 4);
      TrackerHint hint;
      if (hinted && i > 0) hint = {true, 0, 4, 0, 0};
      const TrackResult r = tracker.addFrame(f.view(), hint, 700 * i);
      if (i == 0) continue;
      still += r.status == TrackStatus::NoMovement;
      placed += r.status == TrackStatus::Placed;
    }
    const std::string name = std::string("125% still GTK ruler beside a moving box") + (hinted ? ", hint 0" : " unhinted");
    std::printf("%-48s still=%d/6 placed=%d\n", name.c_str(), still, placed);
    check(name + ": never placed", placed == 0);
    check(name + ": still", still == 6);
  }
}

// A still page at its end beside a box whose content runs on, while the
// wheel turns (hint: one notch down). The page did not move, so a placed
// frame is a wrong one. With the box from column 400 on, no frame is placed.
// From column 200 on (the box three quarters of the frame) some are: the
// frame then looks like a page scrolling beside a 200 px still panel, a
// known limit of #2708. The counts are pinned so that any rise fails;
// nightly 82e31cd3d placed every frame in all of these cases.
void testStillPageBoxUnderHint() {
  const FracPage page = makeFracPage(Content::GtkRuler, kPageW, 200);
  const Buf noise = noisePage(kPageW, 3000);
  struct Case {
    int x0, top, rows;
    double speed;
    int maxPlaced;
  };
  const Case cases[] = {
      {400, 100, 600, 60, 0}, {400, 100, 600, 100, 0}, {400, 100, 600, 150, 0},
      {400, 0, 800, 60, 0},   {400, 0, 800, 100, 0},   {400, 0, 800, 150, 0},
      {200, 100, 600, 60, 1}, {200, 100, 600, 100, 5}, {200, 100, 600, 150, 5},
      {200, 0, 800, 60, 2},   {200, 0, 800, 100, 3},   {200, 0, 800, 150, 5},
  };
  for (const Case& c : cases) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas, page.options());
    int placed = 0;
    for (int i = 0; i <= 10; ++i) {
      Buf f = page.frame(400, 800);
      const Buf box = blendCrop(noise, c.speed * i, c.rows);
      for (int y = 0; y < box.h; ++y)
        std::memcpy(f.px.data() + (size_t(c.top + y) * size_t(f.w) + size_t(c.x0)) * 4, box.px.data() + (size_t(y) * size_t(box.w) + size_t(c.x0)) * 4,
                    size_t(f.w - c.x0) * 4);
      TrackerHint hint;
      if (i > 0) hint = {true, 107, 41, 107, 1};
      const TrackResult r = tracker.addFrame(f.view(), hint, 700 * i);
      if (i > 0) placed += r.status == TrackStatus::Placed;
    }
    char name[120];
    std::snprintf(name, sizeof name, "125%% still page, box from x %d rows %d-%d, %.0f/frame", c.x0, c.top, c.top + c.rows, c.speed);
    std::printf("%-48s placed=%d/10\n", name, placed);
    check(std::string(name) + (c.maxPlaced ? ": no more placed than pinned" : ": never placed"), placed <= c.maxPlaced);
  }
}

// put.gd's own bar over the page (#2708, repeat.html at 125%, frame 725 of
// run 6): the bar stands still while the page moves. Left in the depth curve
// that ranks offsets, its mismatch, divided by the overlap, costs a long move
// the most: there the true move ranked 13th, was never fitted, and the frame
// was placed five periods short. Here a page whose shading repeats every two
// rows moves 11 to 13 rows under the bar: the true move must be fitted and
// placed where it is. A page that repeats but for a short number at the left
// may still be refused (its periods fit as well), never placed anywhere else.
void barOver(Buf& f, int x0, int y0, int w, int h) {
  for (int y = y0; y < y0 + h; ++y)
    for (int x = x0; x < x0 + w; ++x) {
      // A dark bar with light buttons and labels, the same every frame.
      const bool ink = (y > y0 + 12 && y < y0 + h - 12) && ((x - x0) % 120 < 96) && ((mix(uint32_t(x / 3) * 31u + uint32_t(y / 3)) & 3) != 0);
      uint8_t* p = f.px.data() + (size_t(y) * size_t(f.w) + size_t(x)) * 4;
      p[0] = p[1] = p[2] = ink ? 230 : 46;
    }
}

void testFarMoveUnderBar() {
  constexpr int H = 800, bx = 300, by = 700, bw = 480, bh = 80;
  for (Content content : {Content::GtkRuler, Content::LabelsOnly}) {
    const FracPage page = makeFracPage(content, kPageW, 200);
    for (int k : {11, 12, 13}) {
      MemoryCanvas canvas(page.w);
      ScrollTracker tracker(canvas, page.options());
      tracker.setExcluded({bx, by, bw, bh});
      Buf a = page.frame(400, H);
      barOver(a, bx, by, bw, bh);
      tracker.addFrame(a.view(), {}, 0);
      Buf b = page.frame(400 + 40 * k, H);
      barOver(b, bx, by, bw, bh);
      const int moved = int(std::lround(page.physical(40 * k)));
      const TrackResult r = tracker.addFrame(b.view(), {true, moved, int(std::lround(0.35 * moved)) + 4, 0, 0}, 700);
      const double truth = page.physical(40 * k);
      const bool here = r.status == TrackStatus::Placed && std::fabs(double(r.position) - truth) <= 0.5;
      const std::string name = std::string(content == Content::GtkRuler ? "125% GTK ruler" : "125% labels-only ruler") +
                               " under a still bar, " + std::to_string(k) + " rows";
      std::printf("%-48s %s %s %lld (true %.2f)\n", name.c_str(), toString(r.status), toString(r.reason), r.position, truth);
      check(name + ": placed only where it is", here || r.status != TrackStatus::Placed);
      if (content == Content::GtkRuler) check(name + ": placed", here);
    }
  }
}


// A torn frame on a page that repeats: KWin sent a frame whose last rows show
// the top of the previous frame (aurora, Plasma at 125%, #2708). Most of that
// sliver lies under put.gd's still bar, so only a few rows of it are kept, and
// they fit a move of nearly a whole frame exactly. Ranked on those few rows,
// the far offset was placed and every later frame was stitched a frame off.
// Here the page moves a fraction of a row with the bottom rows torn: the frame
// is placed where the page is, or skipped, never on the sliver.
void testTornSliverUnderBar() {
  constexpr int H = 800, bx = 300, by = 700, bw = 480, bh = 80;
  for (Content content : {Content::GtkRuler, Content::LabelsOnly}) {
    const FracPage page = makeFracPage(content, kPageW, 200);
    for (int tail : {88, 96, 104}) {
      MemoryCanvas canvas(page.w);
      ScrollTracker tracker(canvas, page.options());
      tracker.setExcluded({bx, by, bw, bh});
      Buf a = page.frame(400, H);
      Buf b = page.frameAtUnits((long long)page.num * 400 + 95, H);
      std::copy(a.px.begin(), a.px.begin() + std::ptrdiff_t(tail) * a.w * 4, b.px.end() - std::ptrdiff_t(tail) * b.w * 4);
      barOver(a, bx, by, bw, bh);
      barOver(b, bx, by, bw, bh);
      tracker.addFrame(a.view(), {}, 0);
      const TrackResult r = tracker.addFrame(b.view(), {}, 700);
      const double truth = 95.0 / page.den;
      const std::string name = std::string(content == Content::GtkRuler ? "125% GTK ruler" : "125% labels-only ruler") +
                               ", torn " + std::to_string(tail) + " rows under the bar";
      std::printf("%-48s %s %s %lld (true %.2f)\n", name.c_str(), toString(r.status), toString(r.reason), r.position, truth);
      check(name + ": not placed on the sliver", r.status != TrackStatus::Placed || std::fabs(double(r.position) - truth) <= 1.0);
    }
  }
}

// A still frame on a page that repeats every 400 rows, with a small box that
// changed (a tooltip, a hover mark) 400 rows down the frame. The true offset,
// 0, and the period behind it both cover the box and miss there; the period
// ahead (+400) overlaps only the rows above the box and fits exactly. The
// rivals' misses lie in rows the period ahead never compares, so they prove
// nothing against them: the frame is still, or refused; never placed 400 rows
// on (#2708 review).
void testStillBoxOffWrongPeriod() {
  constexpr int H = 800, P = 400;
  const Buf tile = noisePage(kPageW, P);
  Buf page{kPageW, 4000, std::vector<uint8_t>(size_t(kPageW) * 4000 * 4)};
  for (int y = 0; y < page.h; ++y)
    std::memcpy(page.px.data() + size_t(y) * page.w * 4, tile.px.data() + size_t(y % P) * tile.w * 4, size_t(page.w) * 4);
  for (int withBar : {0, 1})
    for (int hinted : {0, 1}) {
      MemoryCanvas canvas(page.w);
      TrackerOptions o;
      o.scale = 1.25;
      ScrollTracker tracker(canvas, o);
      if (withBar) tracker.setExcluded({300, 700, 480, 80});
      Buf a = blendCrop(page, 1000, H);
      if (withBar) barOver(a, 300, 700, 480, 80);
      tracker.addFrame(a.view(), {}, 0);
      Buf b = a;
      for (int y = 400; y < 440; ++y)
        for (int x = 100; x < 180; ++x) {
          uint8_t* q = b.px.data() + (size_t(y) * b.w + x) * 4;
          q[0] = 20; q[1] = 30; q[2] = 200;
        }
      TrackerHint hint;
      if (hinted) hint = {true, 0, 4, 0, 0};
      const TrackResult r = tracker.addFrame(b.view(), hint, 700);
      const std::string name = std::string("125% 400-row period, still, box changed") + (withBar ? ", bar" : "") + (hinted ? ", hint 0" : "");
      std::printf("%-48s %s %s %lld\n", name.c_str(), toString(r.status), toString(r.reason), r.position);
      check(name + ": not placed on a period", r.status != TrackStatus::Placed || r.position == 0);
    }
}

}  // namespace

int main() {
  testBoxFilter();
  testGtkRulerFollows(5, 4, 85.67, "125% GTK ruler, lab sequence");
  testGtkRulerFollows(3, 2, 72.33, "150% GTK ruler, lab sequence");
  testGtkRulerFreshPairs();
  testBiasedHint();
  testShortBurst();
  testRepeatingPagesRefuse();
  testRepeatingPeriodMoves();
  testRepeatingStill();
  testLostByHand();
  testStillPanel();
  testStillPageMovingBox();
  testStillPageBoxUnderHint();
  testUnderStillChrome();
  testGapSequence();
  testOffGridScrolling();
  testDriftRun();
  testBeyondOverlapNearRepeat();
  testOffLatticeKeepsEstimate();
  testFarMoveUnderBar();
  testTornSliverUnderBar();
  testStillBoxOffWrongPeriod();
  if (g_fail) return 1;
  std::puts("PASS scroll_fractional_contract");
  return 0;
}
