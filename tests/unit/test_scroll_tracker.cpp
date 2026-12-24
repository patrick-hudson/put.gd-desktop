// Bounded ScrollTracker + MemoryCanvas memory-safety workload for ASan/UBSan.
// Exercises forward scrolling, excluded regions, scroll-back, static frames,
// invalid inputs, height caps, and finish() composition without synthetic matrices.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "core/ScrollTracker.h"
#include "core/UnevenLines.h"
#include "record/ScrollSession.h"
#include "record/ScrollPointerHistory.h"
#include "../fixtures/RepeatPageRows.h"

using namespace putgd::scroll;

namespace {

int g_fail = 0;

void check(const char* name, bool ok) {
  if (!ok) {
    ++g_fail;
    std::fprintf(stderr, "FAIL: %s\n", name);
  }
}

struct Buf {
  int w = 0, h = 0;
  std::vector<uint8_t> px;
  FrameView view() const { return {px.data(), w, h, std::ptrdiff_t(w) * 4}; }
};

// Deterministic high-texture page (width x pageH, BGRx) with distinct row bands.
Buf makePage(int w, int pageH) {
  Buf b{w, pageH, std::vector<uint8_t>(size_t(w) * size_t(pageH) * 4, 240)};
  for (int y = 0; y < pageH; ++y) {
    uint8_t* row = b.px.data() + size_t(y) * size_t(w) * 4;
    const uint32_t rowHash = uint32_t(y / 6) * 2654435761u;
    for (int x = 0; x < w; ++x) {
      // Vary texture across columns and rows so every row band is unique.
      const uint32_t h = rowHash ^ (uint32_t(x / 4) * 2246822519u) ^ (uint32_t(y) * 3266489917u);
      const bool ink = ((y % 18) < 10) && ((h >> 17) & 3) == 0;
      const uint8_t v = ink ? uint8_t(30 + (h & 63)) : uint8_t(230 + ((y + x) & 15));
      row[x * 4 + 0] = v;
      row[x * 4 + 1] = ink ? uint8_t(20 + ((h >> 8) & 79)) : uint8_t(235);
      row[x * 4 + 2] = ink ? uint8_t(40 + ((h >> 16) & 95)) : uint8_t(240);
      row[x * 4 + 3] = 255;
    }
  }
  return b;
}

Buf cropFrame(const Buf& page, int y0, int h, int stickyH = 0) {
  Buf f{page.w, h, std::vector<uint8_t>(size_t(page.w) * size_t(h) * 4)};
  for (int y = 0; y < h; ++y) {
    const int srcY = y < stickyH ? y : y0 + y;
    std::memcpy(f.px.data() + size_t(y) * size_t(page.w) * 4,
                page.px.data() + size_t(srcY) * size_t(page.w) * 4,
                size_t(page.w) * 4);
  }
  return f;
}

// A compositor-scale frame whose source starts between physical rows. GTK 4
// rerasterizes a fractional logical scroll at 125%, so the content moves by a
// non-integer number of stream pixels and every horizontal edge changes phase.
Buf cropFrameFractional(const Buf& page, double y0, int h) {
  Buf f{page.w, h, std::vector<uint8_t>(size_t(page.w) * size_t(h) * 4)};
  const int whole = int(std::floor(y0));
  const double fraction = y0 - whole;
  for (int y = 0; y < h; ++y) {
    const int a = std::clamp(whole + y, 0, page.h - 1);
    const int b = std::clamp(a + 1, 0, page.h - 1);
    const uint8_t* pa = page.px.data() + size_t(a) * size_t(page.w) * 4;
    const uint8_t* pb = page.px.data() + size_t(b) * size_t(page.w) * 4;
    uint8_t* dst = f.px.data() + size_t(y) * size_t(page.w) * 4;
    if (fraction == 0.0) {
      std::memcpy(dst, pa, size_t(page.w) * 4);
      continue;
    }
    const int wb = int(std::lround(fraction * 256.0)), wa = 256 - wb;
    for (int x = 0; x < page.w * 4; ++x) dst[x] = uint8_t((wa * pa[x] + wb * pb[x] + 128) >> 8);
  }
  return f;
}

// A live GTK 4 fractional phase does not blur a previously rendered surface:
// it rerasterizes glyph edges at the new logical origin. Band means therefore
// move by more than their narrow tolerance while most 8 px cells remain within
// the wider cell tolerance. Keep this deterministic approximation separate
// from the interpolated-motion fixture above.
Buf rerasterizeGtkFractional(Buf f) {
  for (int y = 0; y < f.h; ++y) {
    uint8_t* row = f.px.data() + size_t(y) * size_t(f.w) * 4;
    for (int x = 0; x < f.w; ++x) {
      const int cell = x / 8;
      const int band = x * 32 / f.w;
      const bool stablePhase = (band * 13) % 32 < 24;
      const int delta = stablePhase ? 0 : (((cell + y / 32) & 1) ? 14 : 5);
      for (int c = 0; c < 3; ++c) row[4 * x + c] = uint8_t(std::min(255, int(row[4 * x + c]) + delta));
    }
  }
  return f;
}

// An unchanged diagram among text lines. Only the glyph edges acquire
// coloured fringes, with opposite polarity on opposite sides of a stroke.
void testMovingTextRedraw() {
  constexpr int w = 480, h = 400;
  enum class Change { Lcd, Reversed, Tint, NoDiagram, RepeatedDiagram, Revisit };
  auto capture = [&](Change change) {
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    TrackResult result;
    // On a second pass through saved rows, even a verified redraw must
    // pass the stricter check against the image already written.
    // With a taller diagram the store also finds the +32 match. It must
    // not inherit confirmation from the pair the image just refused.
    const bool revisit = change == Change::Revisit;
    const std::vector<int> steps = revisit ? std::vector<int>{0, 16, 32, 48, 64, 80, 96, 128, 32, 48, 80}
                                           : std::vector<int>{0, 16, 32, 48, 64, 80, 96};
    const size_t redraw = revisit ? steps.size() - 1 : 4;
    const int diagramEnd = 154 + (revisit ? 128 : 80);
    for (size_t i = 0; i < steps.size(); ++i) {
      const int pos = steps[i];
      Buf frame{w, h, std::vector<uint8_t>(w * h * 4, 255)};
      for (int y = 0; y < h; ++y) {
        const int row = y + pos;
        const auto ink = [&](int x) {
          unsigned v = unsigned(x / 6) * 2654435761u ^ unsigned(row / 20) * 2246822519u;
          v = (v ^ (v >> 16)) * 3266489917u;
          return x >= 32 && x < w - 32 && row % 20 < 12 && x % 6 < 5 && ((v >> ((x % 6 + 5 * (row % 20)) % 31)) & 1);
        };
        for (int x = 32; x < w - 32; ++x) {
          int grey = ink(x) ? 56 : 220;
          int fringe = 0;
          if (change != Change::NoDiagram && row >= 154 && row < diagramEnd) {
            const unsigned line = unsigned(change == Change::RepeatedDiagram ? row % 16 : row);
            const unsigned v = line * 2654435761u ^ unsigned(x / 8) * 2246822519u;
            grey = 40 + int((v ^ (v >> 13)) % 180);
          } else if (i >= redraw) {
            if (ink(x)) grey -= 13;
            fringe = 32 * (int(ink(x - 1)) - int(ink(x + 1)));
            if (change == Change::Reversed) fringe = -fringe;
            if (change == Change::Tint) fringe = x % 8 < 4 ? 32 : -32;
          }
          uint8_t* p = frame.px.data() + 4 * (y * w + x);
          p[0] = uint8_t(grey + fringe);
          p[1] = uint8_t(grey);
          p[2] = uint8_t(grey - fringe);
        }
      }
      result = tracker.addFrame(frame.view(), {}, static_cast<long long>(i) * 33);
      if (i < redraw || change == Change::Lcd)
        check("moving text stays at the exact row", result.status == TrackStatus::Placed && result.position == pos);
      else
        break;
    }
    return result;
  };
  capture(Change::Lcd);
  check("redraw cannot overrule the saved page", capture(Change::Revisit).status == TrackStatus::Skipped);
  for (Change change : {Change::Reversed, Change::Tint, Change::NoDiagram, Change::RepeatedDiagram})
    check("unverified redraw stays unplaced", capture(change).status == TrackStatus::Skipped);
}

// A scaled image below a block of unchanged detail. Changing the filter
// spreads the same edge vertically without moving its centre.
void testMovingDiagramRedraw() {
  constexpr int w = 480, h = 400;
  enum class Change { Filter, Different, Shifted, Repeated, NoAnchor, Above, Below, Stripes, ChangedRows };
  auto run = [&](Change change, bool fast = false) {
    const int step = fast ? 180 : 20;
    const int bias = change == Change::Above ? -1 : change == Change::Below ? 1 : 0;
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    TrackResult result;
    int i = 0;
    for (int pos : {0, 16, 32, 48, 53, 53 + step, 77 + step, 101 + step}) {
      const bool redraw = pos > 53;
      Buf frame{w, h, std::vector<uint8_t>(w * h * 4, 255)};
      for (int y = 0; y < h; ++y) {
        const int row = y + pos;
        const bool image = row >= (fast ? 313 : 190) || change == Change::NoAnchor;
        for (int x = 24; x < w - 24; ++x) {
          const auto value = [&](int z) {
            if (!image && change == Change::Repeated) z %= 16;
            if (image && fast) z /= 3;  // Three-pixel stripes in the larger diagram.
            unsigned v = unsigned(z) * 2654435761u ^ unsigned(x / 8) * 2246822519u;
            v = (v ^ (v >> 16)) * 3266489917u;
            return 48 + int((v ^ (v >> 13)) % (image && bias ? 120 : 144));
          };
          int grey = value(row);
          // Changing one column leaves many landmarks but no intact row.
          if (redraw && !image && change == Change::ChangedRows && x / 8 == 22) ++grey;
          if (image && redraw) {
            const int z = row + (change == Change::Different ? 67 : change == Change::Shifted ? 1 : 0);
            // Bias a lower-contrast filter towards a neighbour. The seven-row
            // averages still agree, but now a one-row shift also fits.
            grey = ((1 - bias) * value(z - 1) + 6 * value(z) + (1 + bias) * value(z + 1)) / 8;
            // Keep each error's magnitude but make every eighth column
            // brighter, so those errors no longer cancel over seven rows.
            if (change == Change::Stripes && (x / 8) % 8 == 0) grey = value(z) + std::abs(grey - value(z));
          }
          auto* p = &frame.px[size_t(y * w + x) * 4];
          p[0] = p[1] = p[2] = uint8_t(grey);
        }
      }
      result = tracker.addFrame(frame.view(), {}, i++ * 17);
      if (redraw && change != Change::Filter) return result;
      check("diagram follows the measured step", result.status == TrackStatus::Placed && result.position == pos);
    }
    return result;
  };
  run(Change::Filter);
  // A late frame can leave just the paragraph and the top of the diagram.
  run(Change::Filter, true);
  for (Change change : {Change::Different, Change::Shifted, Change::Repeated, Change::NoAnchor,
                        Change::Stripes, Change::ChangedRows})
    check("a fast step needs intact, unique rows and a centred filter", run(change, true).status == TrackStatus::Skipped);
  check("a one-row shift up also fits", run(Change::Above).status == TrackStatus::Skipped);
  check("a one-row shift down also fits", run(Change::Below).status == TrackStatus::Skipped);
  check("local changes must cancel", run(Change::Stripes).status == TrackStatus::Skipped);
  check("unchanged landmarks need intact rows", run(Change::ChangedRows).status == TrackStatus::Skipped);
  for (Change change : {Change::Different, Change::Shifted, Change::Repeated, Change::NoAnchor})
    check("diagram needs unique unchanged detail and a common displacement", run(change).status == TrackStatus::Skipped);
}

// A single illustration fills the crop. The filter drifts by less than
// half a row over the overlap. With a full row of drift the leading and
// trailing features disagree about the step, so neither may win.
void testImageOnlyRedraw() {
  constexpr int w = 480, h = 342;
  enum class Change { Filter, Split, Repeat, Middle, Shift, Excluded };
  auto run = [&](Change change) {
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    TrackResult result;
    for (int pos : {0, 90, 180, 270, 360, 380, 480, 580, 680}) {
      if (pos == 380 && change == Change::Excluded) tracker.setExcluded({80, 80, 32, 32});
      Buf frame{w, h, std::vector<uint8_t>(w * h * 4, 255)};
      for (int y = 0; y < h; ++y) {
        int row = pos + y;
        const bool redraw = pos >= 380;
        if (redraw && y >= 128 && y < 192) {
          if (change == Change::Middle) row += 6;
          if (change == Change::Shift) ++row;
        }
        for (int x = 0; x < w; ++x) {
          const auto value = [&](int z) {
            if (change == Change::Repeat && z >= 508 && z < 540) z -= 128;
            unsigned v = unsigned(z) * 2654435761u ^ unsigned(x / 8) * 2246822519u;
            v = (v ^ (v >> 16)) * 3266489917u;
            return 40 + int((v ^ (v >> 13)) % 144);
          };
          const int weight = redraw ? std::min(h, (row - 360) * (change == Change::Split ? 100 : 35) / 100) : 0;
          const int grey = (value(row) * (h - weight) + value(row + 1) * weight) / h;
          auto* p = &frame.px[size_t(y * w + x) * 4];
          p[0] = uint8_t(grey + 32);
          p[1] = uint8_t(grey);
          p[2] = uint8_t(grey - 32);
        }
      }
      result = tracker.addFrame(frame.view());
      if (pos == 380 && change != Change::Filter) return result;
      check("image-only position", result.status == TrackStatus::Placed && result.position == pos);
    }
    check("image-only capture reaches the last row", tracker.finish().bottom == 680 + h);
    return result;
  };
  run(Change::Filter);
  for (auto change : {Change::Split, Change::Repeat, Change::Middle, Change::Shift, Change::Excluded})
    check("ambiguous diagram stays unplaced", run(change).status == TrackStatus::Skipped);
}

void testForwardAndStaticAndScrollBack() {
  const int w = 320, h = 240;
  const Buf page = makePage(w, 1200);
  MemoryCanvas canvas(w);
  ScrollTracker tracker(canvas);

  const std::vector<int> steps = {0, 60, 60, 120, 200, 280, 340, 280, 420};
  int placed = 0;
  for (size_t i = 0; i < steps.size(); ++i) {
    Buf f = cropFrame(page, steps[i], h);
    const TrackResult r = tracker.addFrame(f.view(), {}, static_cast<long long>(i) * 33);
    if (i == 2) {
      check("static frame reports NoMovement", r.status == TrackStatus::NoMovement);
    } else {
      check("scrolling frame placed", r.status == TrackStatus::Placed);
      if (r.status == TrackStatus::Placed) {
        ++placed;
        check("placed position matches scroll offset", r.position == steps[i]);
      }
    }
  }
  const TrackTotals totals = tracker.finish();
  check("placed count", placed == 8);
  check("extent covers final frame", totals.top == 0 && totals.bottom == 420 + h);
  const auto img = canvas.image(totals.top, totals.bottom);
  check("canvas image byte size", img.size() == size_t(w) * size_t(totals.bottom - totals.top) * 4);
}

// GTK's glow over the last rows of a page that is asked to go further: a tint
// under an arc, solid under a flat one in the last rows. In a dark theme the
// tint is light and the solid part is nearly black and has a soft edge.
void drawGlow(Buf& frame, double left, bool dark = false, int tall = 48) {
  const int rows = int(tall * left);
  for (int y = frame.h - rows; y < frame.h; ++y)
    for (int x = 0; x < frame.w; ++x) {
      const double off = 2. * x / frame.w - 1, up = double(frame.h - y) / rows;
      if (off * off + up * up > 1) continue;
      const double flat = off * off + std::pow((frame.h - y) / 8., 2);
      const int light[3] = {0xd0, 0x8a, 0x5a};
      uint8_t* px = &frame.px[size_t(y * frame.w + x) * 4];
      for (int c = 0; c < 3; ++c) {
        const double colour = !dark ? light[c] : flat > 1 ? 255 : 2;
        const double tint = flat > 1 ? (dark ? .07 : .3 * left) : dark ? std::min(1., 3 * (1 - flat)) : left;
        px[c] = uint8_t(std::lround(px[c] * (1 - tint) + colour * tint));
      }
    }
}

// Text on plain white, as on most pages.
Buf whitePage(int w, int rows) {
  Buf page = makePage(w, rows);
  for (uint8_t& v : page.px)
    if (v >= 230) v = 255;
  return page;
}

// Light text on dark grey, with white boxes in it.
Buf darkPage(int w, int rows) {
  Buf page = whitePage(w, rows);
  for (size_t i = 0; i < page.px.size(); ++i) {
    const size_t x = i / 4 % size_t(w), y = i / 4 / size_t(w);
    if (i % 4 != 3) page.px[i] = x >= 160 && (x / 40 + y / 100) % 2 ? 255 : uint8_t(255 - page.px[i] * 210 / 255);
  }
  return page;
}

// #3047: the glow comes with the frame that brings a page's last rows or, on
// X11, a moment after it, and is gone once the page stands. The image has to be
// the page, whether auto-scroll finds the end or a person scrolls there and
// presses Done.
void testGlowAtPageEnd() {
  using namespace putgd::record;
  // blank: the last step brings this many blank rows, for which a frame waits
  // (SkipReason::HalfDrawn), but not if the glow is over them. lookAfter: how
  // long the look at the screen takes at Done; -1: it finds nothing drawn. In
  // the last two cases no frame shows the glow fade. The first one without it
  // is that look, or comes just before it. It waits, for the blank rows.
  struct Case { bool automatic; int late; bool dark; int blank = 0; int doneAfter = 1000; int lookAfter = 0; int tall = 48; };
  for (const auto [automatic, late, dark, blank, doneAfter, lookAfter, tall] :
       {Case{true, 0, true}, {false, 0, false}, {true, 60, false}, {false, 60, true}, {false, 0, false, 100}, {false, 60, false, 100}, {false, 500, false, 100, 0}, {false, 500, false, 100, 0, -1}, {false, 0, false, 100, 0, 500, 96}, {false, 0, false, 100, 400, 1, 96}}) {
    struct Sim : RunFrames, RunClock, RunInjector, SessionCanvas {
      Buf page = whitePage(320, 1000), shown;
      MemoryCanvas canvas{320};
      int offset = 0, late = 0, doneAfter = 0, lookAfter = 0, tall = 0;
      int64_t time = 0, pushedAt = -1000;
      bool person = false, dark = false;
      std::atomic<bool> stop{false};
      int64_t nowMs() override { return time; }
      void sleepMs(int ms) override { time += ms; }
      bool movePointer(int, int) override { return true; }
      bool scroll(int notches) override {
        if (offset + notches * 120 > page.h - 480) pushedAt = time;
        offset = std::clamp(offset + notches * 120, 0, page.h - 480);
        return true;
      }
      std::optional<RunFrame> nextFrame(int ms) override {
        time += ms;
        if (person && time > 200 && offset < page.h - 480) scroll(1);
        if (person && offset == page.h - 480 && time - pushedAt >= doneAfter) stop = true;
        if (lookAfter > 0 && time > pushedAt && time - pushedAt < 400) return {};
        return freshFrame(0);
      }
      std::optional<RunFrame> freshFrame(int ms) override {
        if (ms > 0) time += std::max(0, lookAfter);
        shown = cropFrame(page, offset, 480);
        if (ms > 0 && lookAfter < 0) std::fill(shown.px.begin(), shown.px.end(), uint8_t(255));
        const int64_t since = time - pushedAt - late;
        if (since >= 0 && since < 400) drawGlow(shown, 1 - double(since) / 400, dark, tall);
        return RunFrame{shown.view(), time};
      }
      void clear() override { canvas = MemoryCanvas(320); }
      long long top() const override { return canvas.top(); }
      long long bottom() const override { return canvas.bottom(); }
      bool readRow(long long y, uint8_t* p) const override { return canvas.readRow(y, p); }
      void writeSpan(long long y, int a, int b, const uint8_t* p) override { canvas.writeSpan(y, a, b, p); }
    } sim;
    sim.person = !automatic;
    sim.late = late;
    sim.dark = dark;
    sim.doneAfter = doneAfter;
    sim.lookAfter = lookAfter;
    sim.tall = tall;
    if (dark) sim.page = darkPage(320, 1000);
    if (blank) sim.page = whitePage(320, lookAfter < 0 ? 600 : 1064);
    std::fill(sim.page.px.end() - blank * 320 * 4, sim.page.px.end(), uint8_t(255));
    int waited = 0;
    SessionOptions opts;
    opts.onFrame = [&](const TrackResult& r, const TrackerHint&, int64_t) { waited += r.reason == SkipReason::HalfDrawn; };
    opts.autoScroll = automatic;
    std::atomic<bool> discard{false};
    ScrollSession session(sim, sim, sim, sim, opts);
    const auto end = session.run(sim.stop, discard);
    check("glow: a frame waits for blank rows, not for a glow", (waited > 0) == (blank && (late || lookAfter)));
    check("glow: the capture ends with the page", end == (automatic ? SessionEnd::PageEnd : SessionEnd::Finished) && session.tracker().height() == sim.page.h);
    check(automatic ? late ? "a later glow: auto-scroll saves the page" : "glow: auto-scroll saves the page"
                    : late ? "a later glow: Done saves the page" : "glow: Done saves the page",
          sim.canvas.image(session.tracker().top(), session.tracker().bottom()) == sim.page.px);
  }
}

// #3068: a video that the last step brings into view plays on while the page
// stands and the capture ends. Every other cell of it is plain. A tooltip that
// comes up at rest, over it and beside it, is not the page.
void testVideoAtPageEnd() {
  constexpr int w = 320, h = 480, step = 160, last = 4 * step, top = last + h - 100, left = 80, right = 240;
  const Buf page = whitePage(w, last + h);
  const auto film = [&](int picture) {
    Buf p = page;
    for (int y = top; y < top + 64; ++y)
      for (int x = left; x < right; ++x) {
        const uint32_t v = (uint32_t(y / 2) * 2654435761u) ^ (uint32_t(x / 2) * 2246822519u) ^ (uint32_t(picture) * 3266489917u);
        const bool plain = ((x / 8 + y / 8 + picture) & 1) == 0;
        for (int c = 0; c < 3; ++c) p.px[size_t(y * w + x) * 4 + c] = plain ? 255 : uint8_t(20 + picture % 3 * 70 + ((v * 2654435761u) >> (26 - c)) % 64);
      }
    return p;
  };
  for (const bool tip : {false, true}) {
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    Buf shown;
    int picture = 0;
    const auto show = [&](int at) {
      shown = cropFrame(film(picture), at, h);
      if (tip && picture > 8)
        for (int y = h - 120; y < h - 60; ++y) std::memset(&shown.px[size_t(y) * w * 4], y % 12 < 6 ? 40 : 90, 140 * 4);
      tracker.addFrame(shown.view(), {}, 17 * picture++);
    };
    for (int at = 0; at <= last; at += step) show(at);
    for (int i = 0; i < 12; ++i) show(last);
    const FrameView screen = shown.view();
    const TrackTotals totals = tracker.finish(&screen);
    check(tip ? "a tooltip over a video at the page's end stays out" : "a video at the page's end is whole",
          canvas.image(totals.top, totals.bottom) == film(last / step).px);
  }
}

// What else may be on the screen at the end. A page's last rows are taken from
// it only if it shows the same page there and nothing new.
void testScreenAtPageEnd() {
  constexpr int w = 320, step = 160, end = 4 * step;
  int h = 480, bar = 30, status = 0;
  bool up = false;  // the way up instead of down
  enum class Over { Nothing, Label, Bar, Highlight, ScrollBar, Gone, Button, Glow };
  Buf page = whitePage(w, end + 2 * step + h);
  const auto capture = [&](Over over, int tail, bool withScreen, bool moves = false, bool glow = true, bool asked = false) {
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    Buf f;
    long long ms = 0;
    TrackerHint hint;
    const auto show = [&] { tracker.addFrame(f.view(), hint, ms += 17); };
    const auto scrolled = [&](int at, double left) {  // a status bar of the window's own is below the glow
      f = cropFrame(page, up ? end + tail - at : at, h - status);
      if (left > 0) drawGlow(f, left);
      f.px.insert(f.px.end(), page.px.begin() + 20 * w * 4, page.px.begin() + (20 + status) * w * 4);
      f.h = h;
    };
    for (int at = 0; at <= end; at += step) {
      scrolled(at, 0);
      show();
      show();
    }
    for (int left = 12; left >= 0; --left) {
      scrolled(end + tail, glow ? left / 12. : 0);
      show();
      if (asked) hint.known = true, hint.offset = 3 * h / 4;  // auto-scroll asks for more than there is
    }
    const auto fill = [&](int x0, int x1, int y0, int y1, uint8_t v) {
      for (int y = y0; y < y1; ++y) std::fill(&f.px[size_t(y * w + x0) * 4], &f.px[size_t(y * w + x1 - 1) * 4] + 3, v);
    };
    if (over == Over::Label) {  // a link's address
      fill(0, 150, h - 24, h, 210);
      for (int x = 8; x < 140; x += 6) fill(x, x + 2, h - 17, h - 7, 40);
    }
    if (over == Over::Bar) fill(0, w, up ? 0 : h - bar, up ? bar : h, 210);
    if (over == Over::Highlight) fill(20, 300, h - 24, h - 20, 170);
    if (over == Over::ScrollBar) fill(w - 7, w - 2, h - 90, h, 120);
    if (over == Over::Gone) fill(0, w, h - 24, h, 255);
    if (over == Over::Button) fill(w - 7, w - 2, h - 7, h - 1, 160);
    if (over == Over::Glow) drawGlow(f, 1, true);
    for (int i = 0; i < 30; ++i) {
      if (moves) fill(100, 140, h - 20, h - 12, uint8_t(i * 8));
      show();
    }
    if (asked) {  // and drops what it asked for before it looks at the screen
      tracker.forgetHints();
      hint.offset = 0;
      show();
    }
    const FrameView screen = f.view();
    const TrackTotals totals = tracker.finish(withScreen ? &screen : nullptr);
    check("screen at the end: extent", totals.top == (up ? -end - tail : 0) && totals.bottom - totals.top == end + tail + h);
    return canvas.image(totals.top, totals.bottom);
  };
  {  // a capture of one frame
    const Buf f = cropFrame(page, 0, h);
    const FrameView screen = f.view();
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(screen, {}, 0);
    const TrackTotals totals = tracker.finish(&screen);
    check("screen at the end: the only one", canvas.image(totals.top, totals.bottom) == f.px);
  }
  status = 24;
  check("a status bar below them", capture(Over::Nothing, step, true) == capture(Over::Nothing, step, true, false, false));
  status = 0;
  up = true;
  check("a bar over the first lines: left as they were", capture(Over::Bar, 16, true, false, false) == capture(Over::Bar, 16, false, false, false));
  up = false;
  for (const int tail : {16, 40, 2 * step, 41, 24, 60}) {
    h = tail == 41 ? 481 : 480;  // not always whole blocks of eight rows
    bar = tail == 24 ? 84 : 30;  // the tall one starts in the blank rows
    if (tail == 24) std::fill(page.px.begin() + (end + h - 40) * w * 4, page.px.begin() + (end + h) * w * 4, uint8_t(255));  // blank rows just above
    if (tail == 60) std::fill(page.px.begin() + (end + h) * w * 4, page.px.end(), uint8_t(255));  // a page that ends in blank rows
    const std::vector<uint8_t> want(page.px.begin(), page.px.begin() + (end + tail + h) * w * 4);
    check("the screen at the end takes it out", capture(Over::Nothing, tail, true) == want);
    if (tail != 41 && tail != 24) continue;
    const auto kept = [&](const char* name, Over over, bool moves = false, bool glow = true) {
      check(name, capture(over, tail, true, moves, glow) == capture(over, tail, false, moves, glow));
    };
    kept("a bar over them: left as they were", Over::Bar);
    // A scroll bar that comes up at the side is not taken in, and keeps nothing else back.
    const auto image = capture(Over::ScrollBar, tail, true), before = capture(Over::ScrollBar, tail, false);
    bool clean = true, taken = false, tinted = false;
    for (size_t i = 0; i < want.size(); ++i) {
      if (i / 4 % w < w - 8) clean = clean && image[i] == want[i], tinted = tinted || before[i] != want[i];
      else taken |= image[i] != before[i] && image[i] != want[i];
    }
    check("the glow is in the rows as they were placed", tinted);
    check("a scroll bar beside them", clean && !taken);
    if (tail != 24) continue;
    check("also after auto-scroll asked for more", capture(Over::Nothing, tail, true, false, true, true) == want);
    kept("a label over them: left as they were", Over::Label);
    kept("a highlight in them: left as they were", Over::Highlight);
    kept("a glow that is still there: left as they were", Over::Glow, false, false);
    kept("an animation in them: left as they were", Over::Nothing, true);
    std::vector<uint8_t> less = want;  // the last lines go
    std::fill(less.end() - 24 * w * 4, less.end(), uint8_t(255));
    check("blank rows where lines were: as the screen shows them", capture(Over::Gone, tail, true) == less);
  }
  // Without a glow nothing is taken from the screen, not even what changes beside the page.
  for (int y = 0; y < page.h; ++y) std::fill(&page.px[size_t(y * w + w - 8) * 4], &page.px[size_t(y * w + w - 1) * 4] + 3, uint8_t(235));
  check("a scroll bar's button, and no glow", capture(Over::Button, 40, true, false, false) == capture(Over::Button, 40, false, false, false));
}

void testExcludedBarAndStickyHeader() {
  const int w = 307, h = 240;  // odd non-cell-multiple width exercises tail handling
  const Buf page = makePage(w, 900);
  MemoryCanvas canvas(w);
  ScrollTracker tracker(canvas);
  tracker.setExcluded({w - 80, h - 36, 72, 28});

  for (int i = 0; i < 6; ++i) {
    Buf f = cropFrame(page, i * 64, h, /*stickyH=*/24);
    const TrackResult r = tracker.addFrame(f.view(), {}, i * 33);
    check("sticky+excluded frame placed", r.status == TrackStatus::Placed);
  }
  tracker.setExcluded({});
  const TrackTotals totals = tracker.finish();
  check("odd-width extent positive", totals.bottom - totals.top >= h);
  const auto img = canvas.image(totals.top, totals.bottom);
  check("odd-width canvas size", img.size() == size_t(w) * size_t(totals.bottom - totals.top) * 4);
}

// A chat pane with short, aligned labels in its topic and input bars.
// The first few rows of each wheel notch move slowly enough for the
// edge of a bar to be seen repeatedly over the same part of the page.
void testChatBars(int topicY, const std::vector<int>& steps) {
  constexpr int w = 640, h = 400, top = 44, bottom = 348, end = 800;
  constexpr int left = 96, right = w - 96;
  constexpr uint32_t paper = 0x1F2228, bar = 0x262A30;
  std::vector<uint32_t> frame(w * h, bar), page(w * (h + end), paper);
  for (int y = 0; y < h; ++y) {
    std::fill_n(&frame[y * w], left, 0x222833);
    std::fill_n(&frame[y * w + right], w - right, 0x303348);
  }
  const Buf texture = makePage(w, h + end);
  for (int y = top + 12; y < end + bottom; ++y) {
    if (y % 62 < 28)
      std::fill_n(&page[y * w + left + 16], 28, 0x6CC070);
    if (y % 20 < 11)
      std::memcpy(&page[y * w + left + 56], &texture.px[(y * w + left + 56) * 4], (right - left - 112) * 4);
  }
  std::fill_n(&frame[(top - 1) * w + left], right - left, 0x34383E);
  for (int start : {topicY, bottom + 16})
    for (int y = start; y < start + 11; ++y)
      std::memcpy(&frame[y * w + left + 24], &texture.px[(y * w + left + 24) * 4], 72 * 4);
  MemoryCanvas canvas(w);
  ScrollTracker tracker(canvas);
  int pos = 0;
  for (int i = 0;; ++i) {
    for (int y = top; y < bottom; ++y)
      std::copy_n(&page[(pos + y) * w + left], right - left, &frame[y * w + left]);
    const auto result = tracker.addFrame({reinterpret_cast<const uint8_t*>(frame.data()), w, h, w * 4});
    check("chat frame placed at its scroll position", result.status == TrackStatus::Placed && result.position == pos);
    if (pos == end) break;
    pos += pos >= end - 100 ? 2 : steps[size_t(i) % steps.size()];
  }
  const auto totals = tracker.finish();
  check("chat image has the full height", totals.top == 0 && totals.bottom == end + h);
  if (totals.top != 0 || totals.bottom != end + h) return;
  const auto image = canvas.image(0, totals.bottom);
  const auto exact = [&](int first, int past, const uint32_t* expected) {
    for (int y = first; y < past; ++y)
      for (int x = left + 8; x < right - 8; ++x)
        if (std::memcmp(&image[(y * w + x) * 4], &expected[(y - first) * w + x], 3)) return false;
    return true;
  };
  check("topic edge leaves the first page rows clear", exact(top, top + 16, &page[top * w]));
  check("no input field over the first join", exact(bottom, h, &page[bottom * w]));
  check("flat squares intact after a crawl", exact(end + bottom - 100, end + bottom, &page[(end + bottom - 100) * w]));
  check("whole input field at the end", exact(end + bottom, end + h, &frame[bottom * w]));
}

// A highlighted message starts in the cell shared with the side pane.
// The first whole cell is also blank up to the square beside the text.
void testChatHighlight(bool early) {
  constexpr int w = 640, h = 903, left = 99, right = 544, end = 1792;
  const auto ground = [=](int row) {
    // Across both bar overlaps, between the screens and in the upper
    // half of the last screen, also without a highlight on the first.
    for (int start : {319, 860, 1008, 1800})
      if ((early || start >= h) && row >= start && row < start + 65) return 0x282C33u;
    return 0x1F2228u;
  };
  const Buf texture = makePage(w, h + end);
  std::vector<uint32_t> frame(w * h, 0x3A3F46);
  MemoryCanvas canvas(w);
  ScrollTracker tracker(canvas);
  for (int pos = 0; pos <= end; pos += 112) {
    for (int y = 0; y < h; ++y) {
      const int row = y + pos;
      auto* line = &frame[y * w];
      if (y % 31 < 14) std::memcpy(line + 12, &texture.px[(y * w + 12) * 4], 76 * 4);
      line[left - 1] = 0x30343A;
      if (y < 35 || y >= h - 58) {
        std::fill(line + left, line + right, 0x262A30);
        if (y % 22 < 14) std::memcpy(line + 125, &texture.px[(y * w + 125) * 4], 160 * 4);
        continue;
      }
      std::fill(line + left, line + right, ground(row));
      if (row % 62 < 28) std::fill_n(line + left + 14, 30, 0x6CC070);
      if (row >= 960 && row < 970) line[left + 13] = 0xDD8877;
      if (row % 20 < 11)
        std::memcpy(line + 160, &texture.px[(row * w + 160) * 4], 320 * 4);
    }
    const auto result = tracker.addFrame({reinterpret_cast<const uint8_t*>(frame.data()), w, h, w * 4});
    check("highlight frame placed", result.status == TrackStatus::Placed && result.position == pos);
  }
  const auto totals = tracker.finish();
  check("highlight capture height", totals.top == 0 && totals.bottom == end + h);
  if (totals.top != 0 || totals.bottom != end + h) return;
  const auto image = canvas.image(0, totals.bottom);
  for (int y = 35; y < end + h - 58; ++y) {
    for (int x = left - 1; x <= left + 14; ++x) {
      uint32_t expected = ground(y);
      if (x == left - 1) expected = 0x30343A;
      if (x == left + 13 && y >= 960 && y < 970) expected = 0xDD8877;
      if (x == left + 14 && y % 62 < 28) expected = 0x6CC070;
      if (std::memcmp(&image[(y * w + x) * 4], &expected, 3)) {
        check("message background reaches the pane without changing its border or the square", false);
        return;
      }
    }
  }
}

// Deterministic text page on a uniform flat background (so pageColour_ picks
// the page ground rather than a solid sidebar, matching real web pages).
std::vector<uint32_t> flatTextPage(int w, int h, uint32_t bg = 0xFFFFFFu, uint32_t ink = 0x172242u) {
  std::vector<uint32_t> p(size_t(w) * size_t(h), bg);
  for (int y = 0; y < h; ++y) {
    const uint32_t rh = uint32_t(y / 6) * 2654435761u;
    for (int x = 0; x < w; ++x) {
      const uint32_t hh = rh ^ (uint32_t(x / 3) * 2246822519u) ^ (uint32_t(y) * 3266489917u);
      if ((y % 18) < 10 && ((hh >> 17) & 3) == 0) p[size_t(y) * w + size_t(x)] = ink;
    }
  }
  return p;
}

// #2722: fixed chat sidebar + header must not clip the 13 px (or 8 px when
// cell-aligned) at the scrolling pane's left edge (red marker + barcode bit 0).
void testSidebarMarkerAndBarcodeBoundary() {
  for (const auto& [left, step] : std::vector<std::pair<int, int>>{{179, 100}, {179, 57}, {176, 120}}) {
      constexpr int w = 640, h = 440, headerH = 44, rowH = 40, numRows = 40;
      const int totalPageH = numRows * rowH;
      const int end = totalPageH - (h - headerH);
      constexpr uint32_t kChrome = 0x19284Au, kWhite = 0xFFFFFFu, kAlt = 0xEEF3FBu;
      constexpr uint32_t kRed = 0xCC2233u, kBit = 0x101010u;
      const auto txt = flatTextPage(w, totalPageH + h, kWhite, 0x172242u);
      std::vector<uint32_t> page(size_t(w) * size_t(totalPageH), kWhite);
      for (int i = 0; i < numRows; ++i) {
        const uint32_t bg = (i % 2 == 0) ? kAlt : kWhite;
        for (int ry = 0; ry < rowH; ++ry) {
          const int py = i * rowH + ry;
          uint32_t* line = &page[size_t(py) * w];
          std::fill(line + left, line + w, bg);
          std::fill(line + left, line + left + 100, kWhite);
          for (int b = 0; b < 11; ++b)
            if ((i >> b) & 1) std::fill(line + left + 8 + b * 8, line + left + 16 + b * 8, kBit);
          if (ry < 2) std::fill(line + left, line + left + 100, kRed);
          if (ry >= 10 && ry < 28)
            for (int x = left + 112; x < w - 16; ++x)
              if (txt[size_t(py) * w + size_t(x)] != kWhite) line[x] = txt[size_t(py) * w + size_t(x)];
        }
      }
      std::vector<uint32_t> frame(size_t(w) * h, kChrome);
      for (int y = 14; y < 28; ++y)
        for (int x = 16; x < 220; ++x)
          if (txt[size_t(y) * w + size_t(x)] != kWhite) frame[size_t(y) * w + size_t(x)] = kWhite;
      for (int item = 0; item < 5; ++item)
        for (int y = headerH + 12 + item * 42; y < headerH + 24 + item * 42; ++y)
          for (int x = 12; x < 120; ++x)
            if (((x + y + item * 7) % 5) < 2) frame[size_t(y) * w + size_t(x)] = kWhite;
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      for (int pos = 0;; pos = std::min(end, pos + step)) {
        for (int y = headerH; y < h; ++y)
          std::copy_n(&page[size_t(pos + y - headerH) * w + left], w - left, &frame[size_t(y) * w + left]);
        const auto res = tracker.addFrame({reinterpret_cast<const uint8_t*>(frame.data()), w, h, w * 4});
        check("sidebar marker frame placed", res.status == TrackStatus::Placed && res.position == pos);
        if (pos == end) break;
      }
      const auto totals = tracker.finish();
      check("sidebar marker image height", totals.top == 0 && totals.bottom == end + h);
      if (totals.top != 0 || totals.bottom != end + h) return;
      const auto image = canvas.image(0, totals.bottom);
      int markerBad = 0, bit0Bad = 0, sidebarBad = 0, headerBad = 0;
      for (int y = 0; y < headerH; ++y)
        for (int x = left; x < left + 120; ++x)
          headerBad += std::memcmp(&image[(size_t(y) * w + size_t(x)) * 4], &frame[size_t(y) * w + size_t(x)], 3) != 0;
      for (int i = 0; i < numRows; ++i) {
        const int y0 = headerH + i * rowH;
        for (int ry = 0; ry < 2; ++ry)
          for (int x = left; x < left + 100; ++x)
            markerBad += std::memcmp(&image[(size_t(y0 + ry) * w + size_t(x)) * 4], &kRed, 3) != 0;
        const uint32_t expectedBit0 = (i & 1) ? kBit : kWhite;
        for (int ry = 4; ry < 36; ry += 4)
          for (int x = left + 8; x < left + 16; ++x)
            bit0Bad += std::memcmp(&image[(size_t(y0 + ry) * w + size_t(x)) * 4], &expectedBit0, 3) != 0;
        if (y0 >= 320)
          for (int x = 0; x < left; ++x)
            sidebarBad += std::memcmp(&image[(size_t(y0 + 10) * w + size_t(x)) * 4], &kChrome, 3) != 0;
      }
      check("sidebar header preserved without bleed", headerBad == 0);
      check("sidebar column preserved without page bleed", sidebarBad == 0);
      check("all 100 red marker pixels preserved flush with sidebar", markerBad == 0);
      check("barcode bit 0 preserved beside sidebar", bit0Bad == 0);
  }
}

// #2722 & #2700: real non-uniform scrolling text flush with a left or right
// fixed sidebar (including fast flicks) and sparse 1 px dividers beside a pane.
void testSidebarFlushTextAndDividerBoundary() {
  // Part A: real text starting flush at x = 179 (left) and ending flush at
  // x = 461 (right), including a fast flick (d > h / 2).
  {
    constexpr int w = 640, h = 440, left = 179, right = 461, end = 1600;
    constexpr uint32_t kLeftBg = 0x19284Au, kLeftBorder = 0x304060u;
    constexpr uint32_t kRightBg = 0x222833u, kRightBorder = 0x404858u;
    const auto page = flatTextPage(w, h + end, 0xFFFFFFu, 0x172242u);
    std::vector<uint32_t> frame(size_t(w) * h, kLeftBg);
    for (int y = 0; y < h; ++y) {
      std::fill_n(frame.data() + size_t(y) * w, left - 1, kLeftBg);
      frame[size_t(y) * w + left - 1] = kLeftBorder;
      frame[size_t(y) * w + right] = kRightBorder;
      std::fill_n(frame.data() + size_t(y) * w + right + 1, w - (right + 1), kRightBg);
      if (y % 32 < 12) {
        for (int x = 16; x < 112; ++x)
          if (page[size_t(y) * w + size_t(x)] != 0xFFFFFFu) frame[size_t(y) * w + size_t(x)] = 0xFFFFFFu;
        for (int x = right + 16; x < right + 112; ++x)
          if (page[size_t(y) * w + size_t(x)] != 0xFFFFFFu) frame[size_t(y) * w + size_t(x)] = 0xFFFFFFu;
      }
    }
    const std::vector<int> steps = {88, 88, 88, 88, 88, 260, 88, 88, 260, 88, 88, 88, 88, 88, 44};
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    int pos = 0;
    for (size_t i = 0;; ++i) {
      for (int y = 0; y < h; ++y)
        std::copy_n(&page[size_t(pos + y) * w + left], right - left, &frame[size_t(y) * w + left]);
      const auto res = tracker.addFrame({reinterpret_cast<const uint8_t*>(frame.data()), w, h, w * 4});
      check("flush text frame placed", res.status == TrackStatus::Placed && res.position == pos);
      if (pos == end) break;
      pos = std::min(end, pos + steps[i % steps.size()]);
    }
    const auto totals = tracker.finish();
    check("flush text capture height", totals.top == 0 && totals.bottom == end + h);
    if (totals.top == 0 && totals.bottom == end + h) {
      const auto image = canvas.image(0, totals.bottom);
      int leftTextBad = 0, rightTextBad = 0, borderBad = 0;
      for (int y = 0; y < end + h; ++y) {
        borderBad += std::memcmp(&image[(size_t(y) * w + left - 1) * 4], &kLeftBorder, 3) != 0;
        borderBad += std::memcmp(&image[(size_t(y) * w + right) * 4], &kRightBorder, 3) != 0;
        for (int x = left; x < left + 24; ++x)
          leftTextBad += std::memcmp(&image[(size_t(y) * w + size_t(x)) * 4], &page[size_t(y) * w + size_t(x)], 3) != 0;
        for (int x = right - 24; x < right; ++x)
          rightTextBad += std::memcmp(&image[(size_t(y) * w + size_t(x)) * 4], &page[size_t(y) * w + size_t(x)], 3) != 0;
      }
      check("sidebar 1px borders preserved", borderBad == 0);
      check("real scrolling text flush with left sidebar preserved", leftTextBad == 0);
      check("real scrolling text flush with right sidebar preserved", rightTextBad == 0);
    }
  }

  // Part B (#2700): sparse 1 px horizontal dividers flush with a dark chat
  // sidebar at x = 219 (x = 219..231 is the exact 13 px span missed in #2700).
  {
    constexpr int w = 640, h = 480, left = 219, right = 608, end = 1664;
    constexpr uint32_t kSide = 0x3A3F46u, kBorder = 0x30343Au, kBar = 0x262A30u;
    constexpr uint32_t kGround = 0x1F2228u, kDivider = 0x3A3F46u;
    const std::vector<int> dividers = {1008, 1544};
    std::vector<uint32_t> frame(size_t(w) * h, kSide);
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    for (int pos = 0; pos <= end; pos += 128) {
      for (int y = 0; y < h; ++y) {
        const int row = pos + y;
        uint32_t* line = &frame[size_t(y) * w];
        std::fill(line, line + left - 1, kSide);
        if (y % 31 < 14)
          for (int x = 16; x < 160; ++x)
            if (((x * 3 + y * 5) % 7) < 2) line[x] = 0xD0D4DCu;
        line[left - 1] = kBorder;
        std::fill(line + right, line + w, kSide);
        if (y < 35 || y >= h - 58) {
          std::fill(line + left, line + right, kBar);
          if (y % 22 < 14)
            for (int x = left + 26; x < left + 186; ++x)
              if (((x + y * 3) % 5) < 2) line[x] = 0xD0D4DCu;
          continue;
        }
        const bool isDiv = std::find(dividers.begin(), dividers.end(), row) != dividers.end();
        std::fill(line + left, line + right, isDiv ? kDivider : kGround);
        if (!isDiv) {
          if (row % 62 < 28) std::fill_n(line + left + 14, 30, 0x6CC070u);
          if (row % 20 < 11)
            for (int x = left + 60; x < right - 40; ++x)
              if ((((row / 6) * 2654435761u ^ (uint32_t(x / 3) * 2246822519u) ^ uint32_t(row * 17)) >> 17) % 4 == 0)
                line[x] = 0xDCE0E8u;
        }
      }
      const auto res = tracker.addFrame({reinterpret_cast<const uint8_t*>(frame.data()), w, h, w * 4});
      check("divider frame placed", res.status == TrackStatus::Placed && res.position == pos);
    }
    const auto totals = tracker.finish();
    check("divider capture height", totals.top == 0 && totals.bottom == end + h);
    if (totals.top == 0 && totals.bottom == end + h) {
      const auto image = canvas.image(0, totals.bottom);
      int divBad = 0, borderBad = 0;
      for (int y : dividers) {
        borderBad += std::memcmp(&image[(size_t(y) * w + left - 1) * 4], &kBorder, 3) != 0;
        for (int x = left; x <= left + 16; ++x)
          divBad += std::memcmp(&image[(size_t(y) * w + size_t(x)) * 4], &kDivider, 3) != 0;
      }
      check("divider sidebar border preserved", borderBad == 0);
      check("1px divider preserved across all 13px beside sidebar (#2700)", divBad == 0);
    }
  }
}

// Sticky top header and bottom composer beside a fixed sidebar must stay
// anchored at the ends without leaking into scrolling rows flush with the pane.
void testSidebarStickyHeaderFooterEdges() {
  constexpr int w = 640, h = 480, left = 179, topH = 44, footH = 56, end = 1200;
  constexpr uint32_t kSide = 0x19284Au, kBar = 0x262A30u;
  const auto page = flatTextPage(w, h + end, 0xFFFFFFu, 0x172242u);
  std::vector<uint32_t> frame(size_t(w) * h, kSide);
  for (int y = 0; y < h; ++y) {
    if (y % 30 < 12)
      for (int x = 16; x < 112; ++x)
        if (page[size_t(y) * w + size_t(x)] != 0xFFFFFFu) frame[size_t(y) * w + size_t(x)] = 0xFFFFFFu;
    if (y < topH || y >= h - footH) {
      std::fill_n(frame.data() + size_t(y) * w + left, w - left, kBar);
      if ((y >= 14 && y < 26) || (y >= h - footH + 16 && y < h - footH + 28))
        for (int x = left + 20; x < left + 160; ++x)
          if (page[size_t(y) * w + size_t(x)] != 0xFFFFFFu) frame[size_t(y) * w + size_t(x)] = 0xE8ECF2u;
    }
  }
  MemoryCanvas canvas(w);
  ScrollTracker tracker(canvas);
  for (int pos = 0; pos <= end; pos += 100) {
    for (int y = topH; y < h - footH; ++y)
      std::copy_n(&page[size_t(pos + y) * w + left], w - left, &frame[size_t(y) * w + left]);
    const auto res = tracker.addFrame({reinterpret_cast<const uint8_t*>(frame.data()), w, h, w * 4});
    check("sticky header/footer frame placed", res.status == TrackStatus::Placed && res.position == pos);
  }
  const auto totals = tracker.finish();
  check("sticky header/footer height", totals.top == 0 && totals.bottom == end + h);
  if (totals.top != 0 || totals.bottom != end + h) return;
  const auto image = canvas.image(0, totals.bottom);
  int topBad = 0, footBad = 0, bodyBad = 0;
  for (int y = 0; y < topH; ++y)
    for (int x = left; x < left + 64; ++x)
      topBad += std::memcmp(&image[(size_t(y) * w + size_t(x)) * 4], &frame[size_t(y) * w + size_t(x)], 3) != 0;
  for (int y = h - footH; y < h; ++y)
    for (int x = left; x < left + 64; ++x)
      footBad += std::memcmp(&image[(size_t(end + y) * w + size_t(x)) * 4], &frame[size_t(y) * w + size_t(x)], 3) != 0;
  for (int y = topH; y < end + h - footH; ++y)
    for (int x = left; x < left + 24; ++x)
      bodyBad += std::memcmp(&image[(size_t(y) * w + size_t(x)) * 4], &page[size_t(y) * w + size_t(x)], 3) != 0;
  check("sticky top header preserved beside sidebar", topBad == 0);
  check("sticky bottom composer preserved beside sidebar", footBad == 0);
  check("flush scrolling rows kept clear of sticky header/footer", bodyBad == 0);
}

// Genuine fixed columns (with 1 px border) stay intact and floating sticky
// boxes still hold back their unmoving vertical borders without smearing.
void testGenuineFixedColumnAndFloatingBoxBorders() {
  // Part A: narrow 43 px fixed icon rail with 1 px orange border at x = 42.
  {
    constexpr int w = 640, h = 440, left = 43, end = 1100;
    constexpr uint32_t kRail = 0x202632u, kIcon = 0x88CCFFu, kBorder = 0xFF8800u;
    const auto page = flatTextPage(w, h + end, 0xFFFFFFu, 0x172242u);
    std::vector<uint32_t> frame(size_t(w) * h, kRail);
    for (int y = 0; y < h; ++y) {
      if (y % 48 >= 12 && y % 48 < 32) std::fill_n(frame.data() + size_t(y) * w + 10, 20, kIcon);
      frame[size_t(y) * w + left - 1] = kBorder;
    }
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    for (int pos = 0; pos <= end; pos += 100) {
      for (int y = 0; y < h; ++y)
        std::copy_n(&page[size_t(pos + y) * w + left], w - left, &frame[size_t(y) * w + left]);
      const auto res = tracker.addFrame({reinterpret_cast<const uint8_t*>(frame.data()), w, h, w * 4});
      check("fixed rail frame placed", res.status == TrackStatus::Placed && res.position == pos);
    }
    const auto totals = tracker.finish();
    check("fixed rail capture height", totals.top == 0 && totals.bottom == end + h);
    if (totals.top == 0 && totals.bottom == end + h) {
      const auto image = canvas.image(0, totals.bottom);
      int borderBad = 0, contentBad = 0;
      for (int y = 0; y < end + h; ++y) {
        borderBad += std::memcmp(&image[(size_t(y) * w + left - 1) * 4], &kBorder, 3) != 0;
        for (int x = left; x < left + 20; ++x)
          contentBad += std::memcmp(&image[(size_t(y) * w + size_t(x)) * 4], &page[size_t(y) * w + size_t(x)], 3) != 0;
      }
      check("narrow fixed column 1px border preserved", borderBad == 0);
      check("scrolling content beside narrow fixed column preserved", contentBad == 0);
    }
  }

  // Part B: floating sticky box over scrolling content keeps its 1 px vertical
  // border out of the middle of the scrolled page.
  {
    constexpr int w = 640, h = 480, end = 1200;
    constexpr int bx0 = 200, bx1 = 364, by0 = 120, by1 = 260;  // x = 363 inside cell 45 (360..367)
    constexpr uint32_t kBox = 0x2A3040u, kBoxBorder = 0x111111u;
    const auto page = flatTextPage(w, h + end, 0xFFFFFFu, 0x172242u);
    std::vector<uint32_t> frame(size_t(w) * h);
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    for (int pos = 0; pos <= end; pos += 100) {
      std::copy_n(&page[size_t(pos) * w], size_t(w) * h, frame.data());
      for (int y = by0; y < by1; ++y) {
        std::fill_n(frame.data() + size_t(y) * w + bx0, bx1 - bx0, kBox);
        if (y >= by0 + 16 && y < by1 - 16 && (y % 20 < 10))
          for (int x = bx0 + 16; x < bx0 + 128; ++x)
            if (page[size_t(y) * w + size_t(x)] != 0xFFFFFFu) frame[size_t(y) * w + size_t(x)] = 0xE8ECF2u;
        frame[size_t(y) * w + bx0] = kBoxBorder;
        frame[size_t(y) * w + bx1 - 1] = kBoxBorder;
      }
      std::fill_n(frame.data() + size_t(by0) * w + bx0, bx1 - bx0, kBoxBorder);
      std::fill_n(frame.data() + size_t(by1 - 1) * w + bx0, bx1 - bx0, kBoxBorder);
      const auto res = tracker.addFrame({reinterpret_cast<const uint8_t*>(frame.data()), w, h, w * 4});
      check("floating box frame placed", res.status == TrackStatus::Placed && res.position == pos);
    }
    const auto totals = tracker.finish();
    check("floating box capture height", totals.top == 0 && totals.bottom == end + h);
    if (totals.top == 0 && totals.bottom == end + h) {
      const auto image = canvas.image(0, totals.bottom);
      int leakedBorder = 0;
      for (int y = 320; y < end + 80; ++y)
        for (int x : {bx0, bx1 - 1})
          leakedBorder += std::memcmp(&image[(size_t(y) * w + size_t(x)) * 4], &kBoxBorder, 3) == 0 &&
                          std::memcmp(&page[size_t(y) * w + size_t(x)], &kBoxBorder, 3) != 0;
      check("floating sticky box vertical border does not smear into scrolled page", leakedBorder == 0);
    }
  }

  // Part C: floating sticky box pinned over a blank page-coloured margin and
  // protruding into scrolling text must not leak its border or fill.
  {
    constexpr int w = 640, h = 480, marginX = 200, end = 1200;
    constexpr int bx0 = 40, bx1 = 212, by0 = 140, by1 = 260;
    constexpr uint32_t kBox = 0x2A3040u, kBoxBorder = 0x111111u;
    auto page = flatTextPage(w, h + end, 0xFFFFFFu, 0x172242u);
    for (int y = 0; y < h + end; ++y) std::fill_n(page.data() + size_t(y) * w, marginX, 0xFFFFFFu);
    std::vector<uint32_t> frame(size_t(w) * h);
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    for (int pos = 0; pos <= end; pos += 60) {
      std::copy_n(page.data() + size_t(pos) * w, size_t(w) * h, frame.data());
      for (int y = by0; y < by1; ++y) {
        std::fill_n(frame.data() + size_t(y) * w + bx0, bx1 - bx0, kBox);
        if (y >= by0 + 16 && y < by1 - 16 && (y % 20 < 10))
          for (int x = bx0 + 16; x < bx1 - 24; ++x)
            if (((x + y) % 5) < 2) frame[size_t(y) * w + size_t(x)] = 0xE8ECF2u;
        frame[size_t(y) * w + bx0] = kBoxBorder;
        frame[size_t(y) * w + bx1 - 1] = kBoxBorder;
      }
      std::fill_n(frame.data() + size_t(by0) * w + bx0, bx1 - bx0, kBoxBorder);
      std::fill_n(frame.data() + size_t(by1 - 1) * w + bx0, bx1 - bx0, kBoxBorder);
      const auto res = tracker.addFrame({reinterpret_cast<const uint8_t*>(frame.data()), w, h, w * 4});
      check("margin floating box frame placed", res.status == TrackStatus::Placed && res.position == pos);
    }
    const auto totals = tracker.finish();
    check("margin floating box capture height", totals.top == 0 && totals.bottom == end + h);
    if (totals.top == 0 && totals.bottom == end + h) {
      const auto image = canvas.image(0, totals.bottom);
      int leaked = 0;
      for (int y = 320; y < end + 80; ++y)
        for (int x = marginX - 8; x < bx1 + 8; ++x) {
          const uint8_t* p = &image[(size_t(y) * w + size_t(x)) * 4];
          leaked += std::memcmp(p, &kBox, 3) == 0 || std::memcmp(p, &kBoxBorder, 3) == 0;
        }
      check("floating box over blank margin does not leak into scrolled rows", leaked == 0);
    }
  }

  // Part D: plain floating box with 1 px border and drop shadow in the middle
  // of a scrolling text page (60 px steps, non-cell-aligned x = 203..363).
  {
    constexpr int w = 640, h = 480, end = 1200;
    constexpr int bx0 = 203, bx1 = 363, by0 = 120, by1 = 260;
    constexpr uint32_t kBox = 0x2A3040u, kBoxBorder = 0x111111u, kShadow = 0xC0C4CCu;
    const auto page = flatTextPage(w, h + end, 0xFFFFFFu, 0x172242u);
    std::vector<uint32_t> frame(size_t(w) * h);
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    for (int pos = 0; pos <= end; pos += 60) {
      std::copy_n(page.data() + size_t(pos) * w, size_t(w) * h, frame.data());
      for (int y = by0; y < by1; ++y) {
        std::fill_n(frame.data() + size_t(y) * w + bx0, bx1 - bx0, kBox);
        if (y >= by0 + 16 && y < by1 - 16 && (y % 20 < 10))
          for (int x = bx0 + 16; x < bx1 - 16; ++x)
            if (page[size_t(y) * w + size_t(x)] != 0xFFFFFFu) frame[size_t(y) * w + size_t(x)] = 0xE8ECF2u;
        frame[size_t(y) * w + bx0] = kBoxBorder;
        frame[size_t(y) * w + bx1 - 1] = kBoxBorder;
        frame[size_t(y) * w + bx0 - 1] = kShadow;
        frame[size_t(y) * w + bx1] = kShadow;
      }
      std::fill_n(frame.data() + size_t(by0) * w + bx0, bx1 - bx0, kBoxBorder);
      std::fill_n(frame.data() + size_t(by1 - 1) * w + bx0, bx1 - bx0, kBoxBorder);
      const auto res = tracker.addFrame({reinterpret_cast<const uint8_t*>(frame.data()), w, h, w * 4});
      check("mid-page floating box frame placed", res.status == TrackStatus::Placed && res.position == pos);
    }
    const auto totals = tracker.finish();
    check("mid-page floating box capture height", totals.top == 0 && totals.bottom == end + h);
    if (totals.top == 0 && totals.bottom == end + h) {
      const auto image = canvas.image(0, totals.bottom);
      int leaked = 0;
      for (int y = 320; y < end + 80; ++y)
        for (int x = bx0 - 4; x < bx1 + 4; ++x) {
          const uint8_t* p = &image[(size_t(y) * w + size_t(x)) * 4];
          leaked += std::memcmp(p, &kBox, 3) == 0 || std::memcmp(p, &kBoxBorder, 3) == 0 ||
                    std::memcmp(p, &kShadow, 3) == 0;
        }
      check("mid-page floating box border and shadow do not leak on 60px steps", leaked == 0);
    }
  }
}

// Exclusions overlapping the sidebar boundary, scroll reversal (including
// negative page offsets and provisional->verified upgrades), and height cap.
void testSidebarEdgeExclusionsReversalAndCap() {
  // Part A: setExcluded bar overlapping c_shared + c_next, plus scroll down
  // and scroll back up past origin (pos < 0) and fast-flick provisional upgrade.
  {
    constexpr int w = 640, h = 440, left = 179;
    constexpr int baseOff = 240;
    constexpr uint32_t kSide = 0x19284Au, kBorder = 0x304060u, kExcl = 0xFF00FFu;
    const auto page = flatTextPage(w, 1800, 0xFFFFFFu, 0x172242u);
    const TrackerRect excl{150, h - 72, 160, 48};
    std::vector<uint32_t> frame(size_t(w) * h, kSide);
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    tracker.setExcluded(excl);
    const std::vector<int> positions = {0, 100, 200, 300, 400, 660, 560, 460, 360, 260, 160, 60, -40, -140};
    for (int pos : positions) {
      for (int y = 0; y < h; ++y) {
        std::fill_n(frame.data() + size_t(y) * w, left - 1, kSide);
        if (y % 30 < 12)
          for (int x = 16; x < 112; ++x)
            if (page[size_t(y) * w + size_t(x)] != 0xFFFFFFu) frame[size_t(y) * w + size_t(x)] = 0xFFFFFFu;
        frame[size_t(y) * w + left - 1] = kBorder;
        std::copy_n(page.data() + size_t(baseOff + pos + y) * w + left, w - left, frame.data() + size_t(y) * w + left);
        if (y >= excl.y && y < excl.y + excl.h)
          std::fill_n(frame.data() + size_t(y) * w + excl.x, excl.w, kExcl);
      }
      const auto res = tracker.addFrame({reinterpret_cast<const uint8_t*>(frame.data()), w, h, w * 4});
      check("exclusion/reversal frame placed", res.status == TrackStatus::Placed && res.position == pos);
    }
    const auto totals = tracker.finish();
    check("reversal extent covers negative top and full bottom", totals.top == -140 && totals.bottom == 660 + h);
    if (totals.top == -140 && totals.bottom == 660 + h) {
      const auto image = canvas.image(totals.top, totals.bottom);
      int exclLeak = 0, edgeBad = 0, borderBad = 0;
      for (long long p = totals.top; p < totals.bottom; ++p) {
        const size_t iy = size_t(p - totals.top);
        const size_t py = size_t(baseOff + p);
        borderBad += std::memcmp(&image[(iy * w + left - 1) * 4], &kBorder, 3) != 0;
        if (p < 660 + excl.y) {
          for (int x = left; x < left + 24; ++x) {
            exclLeak += std::memcmp(&image[(iy * w + size_t(x)) * 4], &kExcl, 3) == 0;
            edgeBad += std::memcmp(&image[(iy * w + size_t(x)) * 4], &page[py * w + size_t(x)], 3) != 0;
          }
        }
      }
      check("excluded bar pixels never leak into sidebar boundary", exclLeak == 0);
      check("sidebar boundary intact across reversal, negative offset, and exclusions", edgeBad == 0);
      check("sidebar border intact across reversal and exclusions", borderBad == 0);
    }
  }

  // Part B: maxOutputRows height cap bounds EdgeStrip and preserves flush edge.
  {
    constexpr int w = 640, h = 400, left = 179;
    constexpr uint32_t kSide = 0x19284Au, kBorder = 0x304060u;
    const auto page = flatTextPage(w, 2000, 0xFFFFFFu, 0x172242u);
    std::vector<uint32_t> frame(size_t(w) * h, kSide);
    MemoryCanvas canvas(w);
    TrackerOptions opts;
    opts.maxOutputRows = 720;
    ScrollTracker tracker(canvas, opts);
    bool hitCap = false;
    for (int pos = 0; pos <= 800; pos += 100) {
      for (int y = 0; y < h; ++y) {
        std::fill_n(frame.data() + size_t(y) * w, left - 1, kSide);
        if (y % 30 < 12)
          for (int x = 16; x < 112; ++x)
            if (page[size_t(y) * w + size_t(x)] != 0xFFFFFFu) frame[size_t(y) * w + size_t(x)] = 0xFFFFFFu;
        frame[size_t(y) * w + left - 1] = kBorder;
        std::copy_n(page.data() + size_t(pos + y) * w + left, w - left, frame.data() + size_t(y) * w + left);
      }
      const auto res = tracker.addFrame({reinterpret_cast<const uint8_t*>(frame.data()), w, h, w * 4});
      if (res.status == TrackStatus::CapReached || tracker.state() == TrackState::Capped) {
        hitCap = true;
        break;
      }
    }
    const auto totals = tracker.finish();
    check("capped sidebar capture hits height cap", hitCap && totals.capReached);
    check("capped sidebar output bounded", totals.bottom - totals.top <= opts.maxOutputRows);
    if (totals.bottom > totals.top) {
      const auto image = canvas.image(totals.top, totals.bottom);
      int bad = 0;
      for (long long p = totals.top; p < totals.bottom; ++p)
        for (int x = left; x < left + 20; ++x)
          bad += std::memcmp(&image[(size_t(p - totals.top) * w + size_t(x)) * 4], &page[size_t(p) * w + size_t(x)], 3) != 0;
      check("capped sidebar capture keeps flush boundary pixels intact", bad == 0);
    }
  }

  // Part C: consecutive fast flicks (H = 440, positions 400 -> 660 -> 920 so
  // rows 840..919 are visible only at pos = 660, covered by neither top nor
  // bottom screen). Verifies exact boundary pixel provenance (neither zeroed
  // first-use bytes nor recycled spare_ sentinel bytes, nor neighbour smear),
  // capture-time exclusion when toggled off before flush, and reversal safety.
  {
    constexpr int w = 640, h = 440, left = 179;
    constexpr uint32_t kSide = 0x19284Au, kBorder = 0x304060u;
    constexpr uint32_t kSentinel = 0x00FF00u, kZero = 0x000000u;
    constexpr uint32_t kEdgeA = 0x2090D8u, kEdgeB = 0xD87020u, kExcl = 0xFF00FFu;
    auto makeFlickPage = [&](bool withSentinel) {
      auto p = flatTextPage(w, 1600, 0xFFFFFFu, 0x172242u);
      // When withSentinel is true, populate early frames (0..739) with bright
      // textured sentinel stripes inside the shared cell so recycled spare_
      // buffers carry non-zero sentinel bytes in pend.pixels.
      if (withSentinel)
        for (int y = 0; y < 740; ++y)
          std::fill_n(p.data() + size_t(y) * w + left, 5, (y % 4 < 2) ? kSentinel : 0x172242u);
      // Distinct non-zero boundary pixels on single-observation rows 840..919
      // (distinct from adjacent cell c_next = 184..191 so smearing cannot pass).
      for (int y = 840; y < 920; ++y) {
        std::fill_n(p.data() + size_t(y) * w + left, 5, (y & 1) ? kEdgeB : kEdgeA);
        std::fill_n(p.data() + size_t(y) * w + left + 5, 8, 0xFFFFFFu);
      }
      return p;
    };
    auto renderFrame = [&](const std::vector<uint32_t>& page, std::vector<uint32_t>& frame, int pos,
                           const TrackerRect& excl) {
      for (int y = 0; y < h; ++y) {
        std::fill_n(frame.data() + size_t(y) * w, left - 1, kSide);
        if (y % 30 < 12)
          for (int x = 16; x < 112; ++x)
            if (page[size_t(y) * w + size_t(x)] != 0xFFFFFFu) frame[size_t(y) * w + size_t(x)] = 0xFFFFFFu;
        frame[size_t(y) * w + left - 1] = kBorder;
        std::copy_n(page.data() + size_t(pos + y) * w + left, w - left, frame.data() + size_t(y) * w + left);
        if (excl.w > 0 && y >= excl.y && y < excl.y + excl.h)
          std::fill_n(frame.data() + size_t(y) * w + excl.x, excl.w, kExcl);
      }
    };

    // C1: pure single-observation rows 840..919 (both first-use zero and reused spare_ sentinel).
    for (bool withSentinel : {false, true}) {
      const auto page = makeFlickPage(withSentinel);
      std::vector<uint32_t> frame(size_t(w) * h, kSide);
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      const std::vector<int> positions = {0, 100, 200, 300, 400, 660, 920, 1020};
      for (int pos : positions) {
        renderFrame(page, frame, pos, {});
        const auto res = tracker.addFrame({reinterpret_cast<const uint8_t*>(frame.data()), w, h, w * 4});
        check("single-observation fast flick frame placed", res.status == TrackStatus::Placed && res.position == pos);
      }
      const auto totals = tracker.finish();
      check("single-observation fast flick height", totals.top == 0 && totals.bottom == 1020 + h);
      if (totals.top == 0 && totals.bottom == 1020 + h) {
        const auto image = canvas.image(0, totals.bottom);
        int zeroLeak = 0, sentinelLeak = 0, provenanceBad = 0;
        for (int y = 840; y < 920; ++y)
          for (int x = left; x < left + 5; ++x) {
            const uint8_t* p = &image[(size_t(y) * w + size_t(x)) * 4];
            zeroLeak += std::memcmp(p, &kZero, 3) == 0;
            sentinelLeak += std::memcmp(p, &kSentinel, 3) == 0;
            provenanceBad += std::memcmp(p, &page[size_t(y) * w + size_t(x)], 3) != 0;
          }
        check(withSentinel ? "reused spare_ fast flick has no zero-filled shared-cell pixels"
                           : "first-use fast flick has no zero-filled shared-cell pixels",
              zeroLeak == 0);
        check(withSentinel ? "reused spare_ fast flick has no recycled sentinel leakage"
                           : "first-use fast flick has no sentinel pixels",
              sentinelLeak == 0);
        check(withSentinel ? "reused spare_ fast flick preserves exact boundary pixel provenance"
                           : "first-use fast flick preserves exact boundary pixel provenance",
              provenanceBad == 0);
      }
    }

    // C2a: non-reversing capture-time exclusion (active only at pos = 660 on
    // y = 200..239 -> rows 860..899, cleared before flush at pos = 920).
    {
      const auto page = makeFlickPage(true);
      std::vector<uint32_t> frame(size_t(w) * h, kSide);
      // Covers sidebar + shared cell c = 22 (x = 150..183) without covering
      // pageCell c = 23 (x = 184..191), isolating compose()'s shared-cell excl_ guard.
      const TrackerRect flickExcl{150, 200, 34, 40};
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      const std::vector<int> positions = {0, 100, 200, 300, 400, 660, 920, 1020};
      for (int pos : positions) {
        const bool maskNow = (pos == 660);
        tracker.setExcluded(maskNow ? flickExcl : TrackerRect{});
        renderFrame(page, frame, pos, maskNow ? flickExcl : TrackerRect{});
        const auto res = tracker.addFrame({reinterpret_cast<const uint8_t*>(frame.data()), w, h, w * 4});
        check("capture-time exclusion flick frame placed", res.status == TrackStatus::Placed && res.position == pos);
      }
      const auto totals = tracker.finish();
      check("capture-time exclusion flick height", totals.top == 0 && totals.bottom == 1020 + h);
      if (totals.top == 0 && totals.bottom == 1020 + h) {
        const auto image = canvas.image(0, totals.bottom);
        int exclLeak = 0, unmaskedBad = 0;
        for (int y = 840; y < 920; ++y)
          for (int x = left; x < left + 5; ++x) {
            const uint8_t* p = &image[(size_t(y) * w + size_t(x)) * 4];
            exclLeak += std::memcmp(p, &kExcl, 3) == 0;
            if (y < 860 || y >= 900)
              unmaskedBad += std::memcmp(p, &page[size_t(y) * w + size_t(x)], 3) != 0;
          }
        check("capture-time excluded pixels cleared before flush never leak", exclLeak == 0);
        check("unmasked single-observation rows beside exclusion keep exact provenance", unmaskedBad == 0);
      }
    }

    // C2b: reversal after capture-time excluded flick upgrades rows 840..919.
    {
      const auto page = makeFlickPage(true);
      std::vector<uint32_t> frame(size_t(w) * h, kSide);
      // Covers sidebar + shared cell c = 22 (x = 150..183) without covering
      // pageCell c = 23 (x = 184..191), isolating compose()'s shared-cell excl_ guard.
      const TrackerRect flickExcl{150, 200, 34, 40};
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      const std::vector<int> positions = {0, 100, 200, 300, 400, 660, 920, 780, 640};
      for (int pos : positions) {
        const bool maskNow = (pos == 660);
        tracker.setExcluded(maskNow ? flickExcl : TrackerRect{});
        renderFrame(page, frame, pos, maskNow ? flickExcl : TrackerRect{});
        const auto res = tracker.addFrame({reinterpret_cast<const uint8_t*>(frame.data()), w, h, w * 4});
        check("reversal after excluded flick frame placed", res.status == TrackStatus::Placed && res.position == pos);
      }
      const auto totals = tracker.finish();
      check("reversal after excluded flick height", totals.top == 0 && totals.bottom == 920 + h);
      if (totals.top == 0 && totals.bottom == 920 + h) {
        const auto image = canvas.image(0, totals.bottom);
        int exclLeak = 0, provenanceBad = 0;
        for (int y = 840; y < 920; ++y)
          for (int x = left; x < left + 5; ++x) {
            const uint8_t* p = &image[(size_t(y) * w + size_t(x)) * 4];
            exclLeak += std::memcmp(p, &kExcl, 3) == 0;
            provenanceBad += std::memcmp(p, &page[size_t(y) * w + size_t(x)], 3) != 0;
          }
        check("reversal after capture-time excluded flick leaks no excluded pixels", exclLeak == 0);
        check("reversal after capture-time excluded flick restores exact boundary provenance", provenanceBad == 0);
      }
    }
  }
}

void testInvalidInputsAndHeightCap() {
  const int w = 240, h = 200;
  const Buf page = makePage(w, 900);
  MemoryCanvas canvas(w);
  TrackerOptions opts;
  opts.maxOutputRows = 320;
  ScrollTracker tracker(canvas, opts);

  check("null frame rejected", tracker.addFrame(FrameView{}).status == TrackStatus::Invalid);
  Buf tiny{8, 8, std::vector<uint8_t>(8 * 8 * 4, 0)};
  check("undersized frame rejected", tracker.addFrame(tiny.view()).status == TrackStatus::Invalid);

  Buf first = cropFrame(page, 0, h);
  check("first valid frame placed", tracker.addFrame(first.view()).status == TrackStatus::Placed);

  Buf wrongSize = makePage(w + 16, h);
  check("mismatched width rejected", tracker.addFrame(wrongSize.view()).status == TrackStatus::Invalid);

  bool hitCap = false;
  for (int y = 60; y <= 360; y += 60) {
    Buf f = cropFrame(page, y, h);
    const TrackResult r = tracker.addFrame(f.view());
    if (r.status == TrackStatus::CapReached || tracker.state() == TrackState::Capped) {
      hitCap = true;
      break;
    }
  }
  const TrackTotals totals = tracker.finish();
  check("height cap reached", hitCap && totals.capReached);
  check("output bounded by maxOutputRows", totals.bottom - totals.top <= opts.maxOutputRows);
}

Buf repeatedPage(int period, int height) {
  Buf page = makePage(640, height);
  const int stride = page.w * 4;
  for (int y = period; y < height; ++y)
    std::memcpy(page.px.data() + y * stride, page.px.data() + (y % period) * stride, stride);
  return page;
}

// #1547: a page may look still in over 99.5% of its textured cells.
// The small mark must actually travel with the repeating background.
void testSmallMark() {
  Buf page = repeatedPage(68, 600);
  for (int y = 240; y < 252; ++y)
    std::memset(page.px.data() + (y * page.w + 320) * 4, 0, 16 * 4);
  for (int step : {68, -68, 0}) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    const Buf before = cropFrame(page, 68, 400);
    tracker.addFrame(before.view());
    Buf after = cropFrame(page, 68 + step, 400);
    if (!step) std::memset(after.px.data() + (172 * page.w + 320) * 4, 255, 16 * 4);
    const auto result = tracker.addFrame(after.view());
    check("tiny mark follows a full period only when it moves", result.position == step);
    check("same picture stays put", tracker.addFrame(after.view()).status == TrackStatus::NoMovement);
  }
  for (TrackerHint hint : {TrackerHint{true, 68, 4}, TrackerHint{true, 0, 4, 68, 1}, TrackerHint{true, 0, 4}}) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(page, 0, 400).view());
    const auto moved = tracker.addFrame(cropFrame(page, 68, 400).view(), hint);
    check("mark needs a matching estimate or a sent notch", moved.position == (hint.offset || hint.sentNotches ? 68 : 0));
  }
  // Either direction fits when the two halves exchange places.
  Buf halves = repeatedPage(200, 600);
  for (int y = 240; y < 252; ++y)
    std::memset(halves.px.data() + (y * halves.w + 320) * 4, 0, 16 * 4);
  MemoryCanvas canvas(halves.w);
  ScrollTracker tracker(canvas);
  tracker.addFrame(cropFrame(halves, 0, 400).view());
  check("ambiguous direction stays put", tracker.addFrame(cropFrame(halves, 200, 400).view()).position == 0);
}

void testRepeatWithChrome() {
  Buf frame = repeatedPage(160, 400);
  for (int y = 96; y < 144; ++y) {
    auto* row = frame.px.data() + 4 * y * frame.w;
    std::memset(row + (frame.w - 12) * 4, 0, 12 * 4);  // scrollbar thumb
    std::memset(row + 240 * 4, 0, 160 * 4);  // inside capture bar
  }
  MemoryCanvas canvas(frame.w);
  ScrollTracker tracker(canvas);
  tracker.setExcluded({240, 96, 160, 48});
  tracker.addFrame(frame.view());
  check("fixed chrome cannot break the page period", tracker.repeatsAt(160) && !tracker.repeatsAt(40));
  tracker.setExcluded({0, 0, frame.w, 392});
  check("hidden overlap cannot prove a repeat", !tracker.repeatsAt(160));
}

// #1847: the first plausible overlap after losing the page may belong
// to another copy of the same table. It must not extend the canvas.
void testLostOverlap() {
  const Buf page = makePage(640, 3200);
  MemoryCanvas canvas(page.w);
  ScrollTracker tracker(canvas);
  auto feed = [&](int y) { return tracker.addFrame(cropFrame(page, y, 400).view()); };
  feed(0);
  feed(1200);
  check("lost after missing the overlap", feed(1800).state == TrackState::Lost);
  Buf lookalike = cropFrame(page, 2500, 400);
  std::memcpy(lookalike.px.data(), page.px.data(), 224 * page.w * 4);
  check("partial stillness cannot reset loss", tracker.addFrame(lookalike.view()).state == TrackState::Lost);
  std::memcpy(lookalike.px.data(), page.px.data() + 240 * page.w * 4, 160 * page.w * 4);
  const auto first = tracker.addFrame(lookalike.view());
  check("one plausible edge stays provisional", first.state == TrackState::Lost && tracker.height() == 400);
  check("a duplicate does not confirm", tracker.addFrame(lookalike.view()).state == TrackState::Lost);
  check("unrelated frame breaks confirmation", feed(1800).state == TrackState::Lost);
  check("old candidate expired", feed(220).state == TrackState::Lost && tracker.height() == 400);
  const auto confirmed = feed(180);
  check("second independent overlap recovers", confirmed.recovered && confirmed.position == 180 && tracker.height() == 580);
  feed(200);
  feed(220);
  feed(240);
  feed(320);
  check("large step has a pending tail", feed(580).position == 580 && tracker.height() == 980);
  feed(1800);
  check("lost after a large step", feed(1800).state == TrackState::Lost);
  // The last step extended the image to 980, but the last 260 rows
  // still await another observation. Only the written rows match.
  Buf tail = cropFrame(page, 2500, 400);
  std::memcpy(tail.px.data(), page.px.data() + 560 * page.w * 4, 160 * page.w * 4);
  check("unwritten tail needs confirmation", tracker.addFrame(tail.view()).state == TrackState::Lost);
  check("return inside the written image", feed(60).position == 60 && tracker.state() == TrackState::Following);
}

// A picture repeats below the saved page. Only the label distinguishes
// the two copies. Test both a place inside the canvas and a partial
// overlap that relative motion alone would confirm (#1847).
enum class Label { Different, Added, Removed };
void testLostRepeatedPicture(int first, Label labelKind = Label::Different) {
  Buf page = makePage(640, 3200);
  constexpr int second = 1600, height = 400;
  for (int y = 0; y < height + 24; ++y) {
    const int label = y >= 126 && y < 162 ? 192 : 0;
    std::memcpy(page.px.data() + ((second + y) * page.w + label) * 4,
                page.px.data() + ((first + y) * page.w + label) * 4, (page.w - label) * 4);
  }
  if (labelKind != Label::Different) {
    const int blank = labelKind == Label::Added ? first : second;
    for (int y = 126; y < 162; ++y) {
      std::memset(page.px.data() + (blank + y) * page.w * 4, 235, 192 * 4);
      // The last reference also has a plain background at these screen rows.
      std::memset(page.px.data() + (700 + y) * page.w * 4, 235, 192 * 4);
    }
  }
  MemoryCanvas canvas(page.w);
  ScrollTracker tracker(canvas);
  auto feed = [&](int y) { return tracker.addFrame(cropFrame(page, y, height).view()); };
  for (int y = 0; y <= 700; y += 100) feed(y);
  feed(2400);
  check("gap before repeated picture", feed(2400).state == TrackState::Lost);
  for (int y : {second, second + 2, second + 24}) {
    const auto r = feed(y);
    check("different label vetoes repeated picture", r.status == TrackStatus::Skipped && r.reason == SkipReason::Ambiguous &&
                                                    r.state == TrackState::Lost && !r.recovered);
  }
  const auto back = feed(440);
  check("known picture still recovers", back.recovered && back.position == 440 && tracker.height() == 1100);
}

// Returning to the last position, agreeing textured cells still count.
// Ten of 72 voting cells disagree, above the width floor but below 20%.
void testLostMostlyMatchingRows() {
  Buf page = makePage(640, 3200);
  for (int y = 120; y < 140; ++y)
    std::memset(page.px.data() + (700 + y) * page.w * 4, y % 2 ? 200 : 40, page.w * 4);
  MemoryCanvas canvas(page.w);
  ScrollTracker tracker(canvas);
  auto feed = [&](int y) { return tracker.addFrame(cropFrame(page, y, 400).view()); };
  for (int y = 0; y <= 700; y += 100) feed(y);
  feed(2400);
  check("gap before mostly matching rows", feed(2400).state == TrackState::Lost);
  auto back = cropFrame(page, 700, 400);
  for (int y = 122; y < 138; ++y)
    std::memset(back.px.data() + (y * page.w + 128) * 4, y % 2 ? 40 : 200, 80 * 4);
  const auto r = tracker.addFrame(back.view());
  check("matching cells count on return", r.state == TrackState::Following && r.position == 700);
}

// A new strip that stays on screen or repaints independently does not
// identify a different copy of the page. A second moving frame proves it.
void testLostOverlay() {
  const Buf page = makePage(640, 3200);
  enum class Strip { Fixed, Solid, Changing, Excluded };
  for (const bool reverse : {false, true}) {
    for (Strip kind : {Strip::Fixed, Strip::Solid, Strip::Changing, Strip::Excluded}) {
      MemoryCanvas canvas(page.w);
      ScrollTracker tracker(canvas);
      auto feed = [&](int y) { return tracker.addFrame(cropFrame(page, y, 400).view()); };
      for (int y = 0; y <= 700; y += 100) feed(y);
      feed(2400);
      check("gap before overlay", feed(2400).state == TrackState::Lost);
      if (kind == Strip::Excluded) tracker.setExcluded({0, 0, 240, 48});
      const int start = reverse ? 464 : 440;
      const int finish = reverse ? 440 : 464;
      for (int y : {start, finish}) {
        auto frame = cropFrame(page, y, 400);
        for (int row = 0; row < 40; ++row) {
          auto* dst = frame.px.data() + row * page.w * 4;
          if (kind == Strip::Solid) std::memset(dst, 64, 224 * 4);
          else {
            const int source = 1800 + row + (kind == Strip::Changing ? 2 * (y - 440) : 0);
            std::memcpy(dst, page.px.data() + source * page.w * 4, 224 * 4);
          }
        }
        const auto r = tracker.addFrame(frame.view());
        if (y == start && kind != Strip::Excluded)
          check("unseen overlay needs another frame", r.state == TrackState::Lost && !r.recovered);
        else
          check("overlay allows recovery", r.state == TrackState::Following && r.position == y);
      }
    }
  }
}

// The top edge of a moving patch disappears behind the excluded bar.
// That hidden edge cannot prove it is a stationary overlay (#1847).
void testLostBarEdge() {
  const Buf page = makePage(640, 3200);
  for (bool fixed : {false, true}) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    auto feed = [&](int y) { return tracker.addFrame(cropFrame(page, y, 400).view()); };
    for (int y = 0; y <= 700; y += 100) feed(y);
    feed(2400);
    check("gap before bar edge", feed(2400).state == TrackState::Lost);
    tracker.setExcluded({0, 0, page.w, 40});
    for (int step : {0, 24}) {
      auto frame = cropFrame(page, 440 + step, 400);
      std::memset(frame.px.data(), 64, 40 * page.w * 4);
      for (int row = 40; row < 80 - (fixed ? 0 : step); ++row)
        std::memset(frame.px.data() + row * page.w * 4, 180, 192 * 4);
      const auto r = tracker.addFrame(frame.view());
      if (fixed && step)
        check("visible lower edge proves fixed strip", r.recovered && r.position == 464);
      else
        check("bar cannot hide moving conflict", r.state == TrackState::Lost && !r.recovered);
    }
  }
}

// #2699: while still following without a wheel hint, a direction reversal onto
// a repeated picture must not jump past the page and add extra rows.
void testFollowingRepeatedPictureReversal() {
  constexpr int w = 640, h = 400;

  // 1. Large reversal (> h/2) where the reference's top overlap was redrawn so
  //    the pair only accepts the weaker opposite-direction match on copy 2,
  //    while the saved image holds copy 1 cleanly.
  {
    Buf page = makePage(w, 2000);
    // Copy 1 at 400..520, copy 2 at 1040..1160 (640 rows apart). Give copy 2 a
    // different 24-row label strip inside the 80-row overlap (1040..1120) so
    // the pair still matches copy 2 weakly while store lookup distinguishes
    // copy 1 cleanly.
    for (int y = 0; y < 120; ++y) {
      const int label = y >= 24 && y < 48 ? 224 : 0;
      std::memcpy(page.px.data() + ((1040 + y) * w + label) * 4,
                  page.px.data() + ((400 + y) * w + label) * 4, size_t(w - label) * 4);
    }
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    auto feed = [&](int y) { return tracker.addFrame(cropFrame(page, y, h).view()); };
    for (int y = 0; y <= 700; y += 100) feed(y);
    feed(727);
    // Step -7 to 720 with the top 80 rows shifted by 1 row (emulating a redraw
    // on the reference frame), so pair matching to 400 (-320) fails while +320
    // (1040) still matches copy 2 weakly.
    Buf refFrame = cropFrame(page, 720, h);
    for (int y = 0; y < 80; ++y)
      std::memcpy(refFrame.px.data() + y * w * 4, page.px.data() + (720 + y + 1) * w * 4, size_t(w) * 4);
    const auto stepBack = tracker.addFrame(refFrame.view());
    check("small redraw reversal placed before jump", stepBack.status == TrackStatus::Placed && stepBack.position == 720);
    const auto jump = feed(400);
    check("following reversal recovers true copy from store",
          jump.status == TrackStatus::Placed && jump.state == TrackState::Following && jump.position == 400 &&
              tracker.height() == 1127);
    const auto totals = tracker.finish();
    check("reversal keeps exact saved extent", totals.top == 0 && totals.bottom == 1127);
    const auto saved = canvas.image(totals.top, totals.bottom);
    bool pixelsMatch = saved.size() == size_t(1127) * w * 4;
    for (int y = 0; pixelsMatch && y < 1100; ++y)
      for (int x = 0; x < w; ++x) {
        const uint8_t* got = &saved[size_t(y * w + x) * 4];
        const bool fromPage = std::memcmp(got, &page.px[size_t(y * w + x) * 4], 3) == 0;
        const bool fromRef = y >= 720 && y < 800 &&
                             std::memcmp(got, &refFrame.px[size_t((y - 720) * w + x) * 4], 3) == 0;
        if (!fromPage && !fromRef) {
          pixelsMatch = false;
          break;
        }
      }
    check("reversal keeps saved page pixels", pixelsMatch);
  }

  // 2. Identical repeated picture in both directions: refuse safely as
  //    ambiguous instead of adding fake rows, then follow once unique content
  //    appears.
  {
    Buf page = makePage(w, 2000);
    // Make rows 720..800 narrower horizontally than the full-width picture so
    // decide() prefers the +320 picture layer over the -320 text layer.
    for (int y = 720; y < 800; ++y) {
      std::memset(page.px.data() + y * w * 4, 235, 160 * 4);
      std::memset(page.px.data() + (y * w + w - 160) * 4, 235, 160 * 4);
    }
    for (int y = 0; y < 120; ++y)
      std::memcpy(page.px.data() + (1040 + y) * w * 4, page.px.data() + (400 + y) * w * 4, size_t(w) * 4);
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    auto feed = [&](int y) { return tracker.addFrame(cropFrame(page, y, h).view()); };
    for (int y = 0; y <= 700; y += 100) feed(y);
    feed(727);
    check("step back before identical repeat", feed(720).position == 720);
    const auto amb = feed(400);
    check("identical repeated picture reversal refused safely",
          amb.status == TrackStatus::Skipped && amb.reason == SkipReason::Ambiguous && tracker.height() == 1127);
    const auto clear = feed(360);
    check("unique rows after ambiguous reversal follow cleanly",
          clear.status == TrackStatus::Placed && clear.position == 360 && tracker.height() == 1127);
  }

  // 3. Medium reversal (<= h/2) that would extend the canvas onto a repeated
  //    picture with a differing label 360 rows away.
  {
    Buf page = makePage(w, 1800);
    // Copy 1 at 400..620, copy 2 at 760..980 (360 rows apart), with a 48-row
    // differing label in copy 2 so +180 matches copy 2 weakly while store
    // lookup distinguishes copy 1 cleanly.
    for (int y = 0; y < 220; ++y) {
      const int label = y >= 40 && y < 88 ? 224 : 0;
      std::memcpy(page.px.data() + ((760 + y) * w + label) * 4,
                  page.px.data() + ((400 + y) * w + label) * 4, size_t(w - label) * 4);
    }
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    auto feed = [&](int y) { return tracker.addFrame(cropFrame(page, y, h).view()); };
    for (int y = 0; y <= 560; y += 80) feed(y);
    feed(587);
    Buf refFrame = cropFrame(page, 580, h);
    for (int y = 0; y < 64; ++y)
      std::memcpy(refFrame.px.data() + y * w * 4, page.px.data() + (580 + y + 1) * w * 4, size_t(w) * 4);
    const auto stepBack = tracker.addFrame(refFrame.view());
    check("step back before medium repeat", stepBack.status == TrackStatus::Placed && stepBack.position == 580);
    const auto med = feed(400);
    check("medium reversal does not extend onto repeated copy",
          med.status == TrackStatus::Placed && med.position == 400 && tracker.height() == 987);
  }

  // 4. Genuine reversal controls: large reversal inside the saved image,
  //    large reversal extending above top, and reversal back forward past
  //    bottom must all stay Following at exact coordinates.
  {
    const Buf page = makePage(w, 2000);
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    auto feed = [&](int y) { return tracker.addFrame(cropFrame(page, y, h).view()); };
    for (int y = 0; y <= 700; y += 100) feed(y);
    const auto revIn = feed(380);
    check("genuine large reversal inside image placed",
          revIn.status == TrackStatus::Placed && revIn.state == TrackState::Following && revIn.position == 380);
    const auto revFwd = feed(700);
    check("genuine large reversal forward placed",
          revFwd.status == TrackStatus::Placed && revFwd.state == TrackState::Following && revFwd.position == 700);
    const auto revExt = feed(780);
    check("genuine forward extension after reversal",
          revExt.status == TrackStatus::Placed && revExt.position == 780 && tracker.height() == 1180);

    // Extending above top_ on a genuine large reversal from mid-page.
    MemoryCanvas topCanvas(w);
    ScrollTracker topTracker(topCanvas);
    topTracker.addFrame(cropFrame(page, 500, h).view());
    check("mid-page step down", topTracker.addFrame(cropFrame(page, 580, h).view()).position == 80);
    const auto up = topTracker.addFrame(cropFrame(page, 260, h).view());
    check("genuine large reversal extending above top",
          up.status == TrackStatus::Placed && up.state == TrackState::Following && up.position == -240);
    const auto totals = topTracker.finish();
    check("upward reversal extent", totals.top == -240 && totals.bottom == 480);
    const auto img = topCanvas.image(totals.top, totals.bottom);
    check("upward reversal pixels",
          std::equal(img.begin(), img.end(), page.px.begin() + 260 * w * 4));
  }

  // 5. Unique-page reversal controls with a sticky header appearing, a header
  //    present across a skipped frame, and a playing video in view: none has a
  //    competing rival or look-alike, so genuine reversals stay Following.
  {
    const Buf page = makePage(w, 2200);
    auto paintHeader = [](Buf& f, int rows, uint8_t shade) {
      for (int y = 0; y < rows; ++y)
        for (int x = 0; x < f.w; ++x) {
          uint8_t* p = &f.px[size_t(y * f.w + x) * 4];
          const uint8_t v = uint8_t(shade + (((x / 16) + (y / 8)) % 3) * 8);
          p[0] = v;
          p[1] = v;
          p[2] = v;
          p[3] = 255;
        }
    };

    // 5a. Sticky header appearing during a large reversal (-360) and resting,
    //     and during a small reversal passing top_ of a mid-page capture.
    {
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      for (int y = 0; y <= 1000; y += 100) tracker.addFrame(cropFrame(page, y, h).view());
      Buf rev = cropFrame(page, 640, h);
      paintHeader(rev, 40, 28);
      const auto r1 = tracker.addFrame(rev.view());
      check("large reversal with appearing sticky header placed",
            r1.status == TrackStatus::Placed && r1.state == TrackState::Following && r1.position == 640);
      const auto r2 = tracker.addFrame(rev.view());
      check("rest after appearing sticky header stays following", r2.state == TrackState::Following);

      MemoryCanvas midCanvas(w);
      ScrollTracker midTracker(midCanvas);
      midTracker.addFrame(cropFrame(page, 500, h).view());
      midTracker.addFrame(cropFrame(page, 560, h).view());
      Buf up = cropFrame(page, 440, h);
      paintHeader(up, 56, 28);
      const auto r3 = midTracker.addFrame(up.view());
      check("small reversal past top with appearing header placed",
            r3.status == TrackStatus::Placed && r3.state == TrackState::Following && r3.position == -60);
    }

    // 5b. Plain dark header present from frame 1 across a large reversal and a
    //     skipped frame.
    {
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      auto headerFrame = [&](int y) {
        Buf f = cropFrame(page, y, h);
        for (int r = 0; r < 72; ++r) std::memset(&f.px[size_t(r * w) * 4], 24, size_t(w) * 4);
        return f;
      };
      for (int y = 0; y <= 1000; y += 100) tracker.addFrame(headerFrame(y).view());
      const auto rev = tracker.addFrame(headerFrame(640).view());
      check("large reversal with existing dark header placed",
            rev.status == TrackStatus::Placed && rev.state == TrackState::Following && rev.position == 640);
      for (int y = 740; y <= 1000; y += 130) tracker.addFrame(headerFrame(y).view());
      // Miss one frame (foreign textured content), then return to 800 with the same header.
      tracker.addFrame(headerFrame(1700).view());
      const auto back = tracker.addFrame(headerFrame(800).view());
      check("return after skipped frame with header recovers",
            back.status == TrackStatus::Placed && back.state == TrackState::Following && back.position == 800);
    }

    // 5c. Playing video in view during a large reversal and continued scroll up.
    {
      constexpr int vw = 1200, vh = 900;
      const Buf bigPage = makePage(vw, 3200);
      MemoryCanvas canvas(vw);
      ScrollTracker tracker(canvas);
      int tick = 0;
      auto videoFrame = [&](int y, bool playing) {
        Buf f = cropFrame(bigPage, y, vh);
        if (!playing) return f;
        ++tick;
        const int vy0 = std::max(0, 1550 - y), vy1 = std::min(vh, 1730 - y);
        for (int r = vy0; r < vy1; ++r)
          for (int x = 250; x < 950; ++x) {
            uint8_t* p = &f.px[size_t(r * vw + x) * 4];
            p[0] = uint8_t((x * 3 + r * 5 + tick * 67) & 255);
            p[1] = uint8_t((x * 7 + r * 2 + tick * 101) & 255);
            p[2] = uint8_t((x * 11 + r * 13 + tick * 37) & 255);
            p[3] = 255;
          }
        return f;
      };
      for (int y = 0; y <= 1500; y += 150) tracker.addFrame(videoFrame(y, false).view());
      const auto rev = tracker.addFrame(videoFrame(1040, true).view());
      check("large reversal with playing video stays following",
            rev.status == TrackStatus::Placed && rev.state == TrackState::Following && rev.position == 1040);
      bool allPlaced = true;
      for (int y = 1000; y >= 840; y -= 40) {
        const auto step = tracker.addFrame(videoFrame(y, true).view());
        if (step.status != TrackStatus::Placed || step.state != TrackState::Following || step.position != y) {
          allPlaced = false;
          break;
        }
      }
      check("continued scroll up after video reversal stays following", allPlaced);
    }
  }
}

// #2703: manual scrolling (without a wheel hint) on a repeating table with
// unique section headers must follow 80/160 px steps cleanly instead of
// jumping to a self-repeating period-shifted overlap (-720 or +560), while
// rejecting genuinely ambiguous matches and preserving genuine long jumps,
// reversals, numbered rows and overlays.
void testFollowingRepeatingTable() {
  constexpr int w = 760, h = 800, rowH = 40;
  auto makeTable = [&](int numRows, bool withHeaders, bool allBandsVary, int extraHeaderRow = -1,
                       bool uniqueRowNumbers = false) {
    Buf page{w, numRows * rowH, std::vector<uint8_t>(size_t(w) * size_t(numRows * rowH) * 4, 255)};
    auto fillRect = [&](int x0, int y0, int x1, int y1, uint8_t r, uint8_t g, uint8_t b) {
      x0 = std::max(0, x0);
      x1 = std::min(w, x1);
      y0 = std::max(0, y0);
      y1 = std::min(page.h, y1);
      for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
          uint8_t* p = &page.px[size_t(y * w + x) * 4];
          p[0] = b;
          p[1] = g;
          p[2] = r;
          p[3] = 255;
        }
    };
    auto drawGlyphs = [&](int x0, int y0, int count, uint32_t seed, uint8_t r, uint8_t g, uint8_t b) {
      for (int i = 0; i < count; ++i) {
        uint32_t v = (seed + uint32_t(i) * 2654435761u) ^ (uint32_t(i) * 2246822519u);
        v = (v ^ (v >> 16)) * 3266489917u;
        for (int dy = 0; dy < 14; ++dy)
          for (int dx = 0; dx < 6; ++dx)
            if ((v >> ((dx + dy * 3) & 31)) & 1u) {
              const int x = x0 + i * 9 + dx, y = y0 + dy;
              if (x >= 0 && x < w && y >= 0 && y < page.h) {
                uint8_t* p = &page.px[size_t(y * w + x) * 4];
                p[0] = b;
                p[1] = g;
                p[2] = r;
                p[3] = 255;
              }
            }
      }
    };
    for (int r = 0; r < numRows; ++r) {
      const int y = r * rowH;
      const bool sep = (withHeaders && ((r <= 55 && r % 10 == 0) || (r > 55 && (r - 55) % 35 == 0))) ||
                       r == extraHeaderRow;
      if (sep) {
        const uint8_t cr = uint8_t(28 + (r * 7) % 60);
        const uint8_t cg = uint8_t(52 + (r * 5) % 50);
        const uint8_t cb = uint8_t(84 + (r * 3) % 60);
        fillRect(0, y, w, y + rowH, cr, cg, cb);
        drawGlyphs(24, y + 12, 48, uint32_t(r + 1) * 7919u, 255, 255, 255);
        for (int bit = 0; bit < 12; ++bit)
          if (((r + 1) >> bit) & 1) fillRect(w - 160 + bit * 12, y + 8, w - 152 + bit * 12, y + 30, 245, 205, 60);
      } else {
        const uint8_t br = (r % 2 == 0) ? 244 : 255;
        const uint8_t bg = (r % 2 == 0) ? 247 : 255;
        const uint8_t bb = (r % 2 == 0) ? 251 : 255;
        fillRect(0, y, w, y + rowH, br, bg, bb);
        fillRect(0, y + rowH - 1, w, y + rowH, 212, 220, 230);
        for (int x : {276, 396, 526}) fillRect(x, y, x + 1, y + rowH, 224, 230, 238);
        const int tpl = r % 5;
        if (allBandsVary) {
          drawGlyphs(20, y + 12, 76, uint32_t(tpl + 11) * 2654435761u, 24, 32, 44);
        } else {
          // Matches sparse_1847_v2: shared row structure + 5-row repeating text
          // across columns, combined with 2-row alternating shading (400 px period).
          drawGlyphs(20, y + 12, 10, 0x51A7u, 24, 32, 44);
          drawGlyphs(110, y + 12, 12, uint32_t(tpl + 1) * 9973u, 24, 32, 44);
          drawGlyphs(290, y + 12, 6, tpl == 1 ? 0x201u : 0x200u, 24, 32, 44);
          drawGlyphs(410, y + 12, 3, uint32_t(tpl + 7) * 3571u, 24, 32, 44);
          drawGlyphs(440, y + 12, 4, 0x4B69u, 24, 32, 44);
          drawGlyphs(540, y + 12, 3, uint32_t(tpl + 19) * 1999u, 24, 32, 44);
          drawGlyphs(570, y + 12, 3, 0x6D73u, 24, 32, 44);
        }
        if (uniqueRowNumbers) {
          for (int bit = 0; bit < 8; ++bit)
            if (((r + 1) >> bit) & 1) fillRect(620 + bit * 8, y + 10, 626 + bit * 8, y + 28, 24, 32, 44);
        }
      }
    }
    return page;
  };
  auto exactImage = [&](const MemoryCanvas& canvas, const Buf& page, long long top, long long bottom) {
    const auto img = canvas.image(top, bottom);
    if (img.size() != size_t(bottom - top) * size_t(w) * 4) return false;
    for (long long y = top; y < bottom; ++y)
      for (int x = 0; x < w; ++x)
        if (std::memcmp(&img[size_t((y - top) * w + x) * 4], &page.px[size_t(y * w + x) * 4], 3) != 0) return false;
    return true;
  };
  auto runExact = [&](const char* label, const Buf& page, const std::vector<int>& ys, long long expectedH, int unsure = 0) {
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    bool ok = true;
    for (int y : ys) {
      const auto r = tracker.addFrame(cropFrame(page, y, h).view());
      if (r.status != TrackStatus::Placed || r.state != TrackState::Following || r.position != y) {
        ok = false;
        break;
      }
    }
    const auto totals = tracker.finish();
    check(label, ok && totals.skipped == 0 && totals.top == 0 && totals.bottom == expectedH &&
                     exactImage(canvas, page, totals.top, totals.bottom));
    check((std::string(label) + ": the warning about the order").c_str(), totals.orderUnsure == unsure);
  };

  const Buf tablePage = makeTable(280, true, false);
  // 1. Minimal reproducers min3 [0, 80, 160], min2 [0, 160], and small-first-step
  //    sequences [0, 10, 170] / [0, 30, 110] where a partial header strip colours
  //    the wrong overlap differently from its repeating match (R2 S7).
  runExact("min3 [0,80,160] places exact 960 px page", tablePage, {0, 80, 160}, 960);
  runExact("min2 [0,160] places exact 960 px page", tablePage, {0, 160}, 960);
  runExact("small first step [0,10,170] places exact 970 px page", tablePage, {0, 10, 170}, 970);
  runExact("small first step [0,30,110] places exact 910 px page", tablePage, {0, 30, 110}, 910);

  // 2. Full stride 20, 80 and 160 across unique intro headers.
  {
    std::vector<int> s20, s80, s160;
    for (int y = 0; y <= 400; y += 20) s20.push_back(y);
    for (int y = 0; y <= 2000; y += 80) s80.push_back(y);
    for (int y = 0; y <= 1920; y += 160) s160.push_back(y);
    runExact("repeating table stride 20 stays exact", tablePage, s20, 1200);
    runExact("repeating table stride 80 stays exact", tablePage, s80, 2800);
    runExact("repeating table stride 160 stays exact", tablePage, s160, 2720);
  }

  // 3. All-bands-varying 5-row table where both +160 and +560 are accepted by searchPair.
  const Buf variedTable = makeTable(60, true, true);
  runExact("tied accepted +160/+560 resolves to unique +160", variedTable, {0, 160}, 960);

  // 4. Negative controls: pure repeating table (no headers) must stay ambiguous,
  //    including 900/1000 px viewports where shorter shifted overlaps fall below
  //    two 400 px periods (R3 S12).
  {
    const Buf pureTable = makeTable(60, false, false);
    for (int step : {80, 160}) {
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      tracker.addFrame(cropFrame(pureTable, 0, h).view());
      const auto r = tracker.addFrame(cropFrame(pureTable, step, h).view());
      check("pure repeating table rejects ambiguous step",
            r.status == TrackStatus::Skipped && r.reason == SkipReason::Ambiguous && tracker.height() == h);
    }
    const Buf pureVaried = makeTable(60, false, true);
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(pureVaried, 0, h).view());
    const auto r = tracker.addFrame(cropFrame(pureVaried, 160, h).view());
    check("pure repeating varied table stays ambiguous",
          r.status == TrackStatus::Skipped && r.reason == SkipReason::Ambiguous && tracker.height() == h);

    auto checkAllAmbiguous = [&](const char* label, const Buf& src, int vh, const std::vector<int>& ys) {
      MemoryCanvas c(w);
      ScrollTracker t(c);
      bool ok = true;
      for (size_t i = 0; i < ys.size(); ++i) {
        const auto res = t.addFrame(cropFrame(src, ys[i], vh).view());
        if (i == 0) {
          if (res.status != TrackStatus::Placed || res.position != 0) ok = false;
        } else if (res.status != TrackStatus::Skipped || res.reason != SkipReason::Ambiguous) {
          ok = false;
        }
      }
      check(label, ok && t.height() == vh);
    };
    checkAllAmbiguous("pure repeating table h=900 [0,20] stays ambiguous", pureTable, 900, {0, 20});
    checkAllAmbiguous("pure repeating table h=1000 [0,20,40,60] stays ambiguous", pureTable, 1000, {0, 20, 40, 60});
    checkAllAmbiguous("pure repeating table h=1000 [0,80,160,240] stays ambiguous", pureTable, 1000, {0, 80, 160, 240});
    checkAllAmbiguous("pure repeating varied h=1000 [0,160,320] stays ambiguous", pureVaried, 1000, {0, 160, 320});
  }

  // 5. Negative control: true jump [0, 560] onto repeating-only overlap must stay
  //    ambiguous (neither self-repeating +560 nor weaker +160 may win).
  for (const Buf* pg : {&tablePage, &variedTable}) {
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(*pg, 0, h).view());
    const auto r = tracker.addFrame(cropFrame(*pg, 560, h).view());
    check("repeating-only +560 overlap rejected as ambiguous",
          r.status == TrackStatus::Skipped && r.reason == SkipReason::Ambiguous && tracker.height() == h);
  }

  // 6. Negative control: narrow-overlap repeating trap (-720) with no true +80
  //    match must not be accepted by searchNarrowOverlap.
  {
    Buf foreign = makePage(w, h);
    // Copy repeating table rows 22..23 (matching ref[0..80] = rows 2..3) to bottom 80 rows.
    std::memcpy(foreign.px.data() + size_t(720 * w) * 4, tablePage.px.data() + size_t(880 * w) * 4,
                size_t(80 * w) * 4);
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(tablePage, 80, h).view());
    const auto r = tracker.addFrame(foreign.view());
    check("narrow-overlap repeating -720 trap refused", r.status == TrackStatus::Skipped && tracker.height() == h);
  }

  // 7. Distinct from #1847: clean 80 px following -> jump past canvas enters Lost
  //    without false following placements -> genuine return 1000/1080/1160/1240
  //    (matching sparse_8fps): 1000 and 1080 have 200/120 leading repeating rows
  //    that tie with the canvas bottom edge 2600/2680 in baseline searchStore
  //    and may skip without wrong placement (exact early placement is also
  //    allowed); 1160 (40 rows < 64 sliver before Header 30) recovers cleanly
  //    and 1240 continues following.
  {
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    bool followOk = true;
    for (int y = 0; y <= 2000; y += 80) {
      const auto r = tracker.addFrame(cropFrame(tablePage, y, h).view());
      if (r.status != TrackStatus::Placed || r.position != y) followOk = false;
    }
    check("80 px intro builds 2800 px canvas before loss", followOk && tracker.height() == 2800);
    bool jumpSafe = true;
    for (int y : {3300, 4900, 6200, 6200}) {
      const auto r = tracker.addFrame(cropFrame(tablePage, y, h).view());
      if (r.status != TrackStatus::Skipped) jumpSafe = false;
    }
    check("jump past repeating table enters Lost without false placement",
          jumpSafe && tracker.state() == TrackState::Lost && tracker.height() == 2800);
    bool returnNoWrong = true;
    TrackResult rec1160, rec1240;
    for (int y : {1000, 1080, 1160, 1240}) {
      const auto r = tracker.addFrame(cropFrame(tablePage, y, h).view());
      if (r.status != TrackStatus::Skipped && r.position != y) returnNoWrong = false;
      if (y == 1160) rec1160 = r;
      if (y == 1240) rec1240 = r;
    }
    check("genuine return after loss recovers at exact coordinate",
          returnNoWrong && rec1160.status == TrackStatus::Placed && rec1160.position == 1160 &&
              rec1240.status == TrackStatus::Placed && rec1240.position == 1240 &&
              tracker.state() == TrackState::Following && tracker.height() == 2800);
  }

  // 8. Positive controls: genuine long jumps on unique content (+560, +720 and
  //    +744 strictly inside searchNarrowOverlap's 48..63 px overlap range).
  {
    const Buf uniquePage = makePage(w, 2000);
    runExact("genuine +560 jump on unique page placed", uniquePage, {0, 560}, 1360);
    runExact("genuine +720 jump on unique page placed", uniquePage, {0, 720}, 1520);
    runExact("genuine +744 narrow-overlap jump on unique page placed", uniquePage, {0, 744}, 1544);
  }

  // 9. Positive controls: genuine long jumps on repeating table when a unique
  //    header lies inside the overlap (+360 and +700 narrow overlap).
  runExact("repeating table +360 jump anchored by unique header placed", tablePage, {0, 360}, 1160);
  {
    const Buf anchoredNarrow = makeTable(50, true, false, /*extraHeaderRow=*/18);
    // The step is right, and yet the order is called unsure (#2804): +300 fits every
    // row outside these 100, as the page's own step does where a strip appears again.
    runExact("repeating table +700 narrow jump anchored by unique header placed", anchoredNarrow, {0, 700}, 1500, 1);
  }

  // 10. Positive control: near-periodic numbered rows (unique narrow row-number
  //     column on repeating 40 px rows) still place cleanly.
  {
    const Buf numberedTable = makeTable(40, false, false, -1, /*uniqueRowNumbers=*/true);
    runExact("near-periodic numbered rows place [0,80,160] cleanly", numberedTable, {0, 80, 160}, 960);
  }

  // 11. Positive controls: reversal on repeating table with unique headers,
  //     sticky header overlay, and excluded capture bar.
  {
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    bool ok = true;
    for (int y : {0, 80, 160, 80, 0}) {
      const auto r = tracker.addFrame(cropFrame(tablePage, y, h).view());
      if (r.status != TrackStatus::Placed || r.state != TrackState::Following || r.position != y) ok = false;
    }
    check("forward and reverse on repeating table with headers stay following", ok && tracker.height() == 960);
  }
  {
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    bool ok = true;
    for (int y : {0, 80, 160}) {
      Buf f = cropFrame(tablePage, y, h, /*stickyH=*/40);
      const auto r = tracker.addFrame(f.view());
      if (r.status != TrackStatus::Placed || r.state != TrackState::Following || r.position != y) ok = false;
    }
    check("repeating table with sticky header follows [0,80,160]", ok && tracker.height() == 960);
  }
  {
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    tracker.setExcluded({w - 140, h - 44, 132, 36});
    bool ok = true;
    for (int y : {0, 80, 160}) {
      const auto r = tracker.addFrame(cropFrame(tablePage, y, h).view());
      if (r.status != TrackStatus::Placed || r.state != TrackState::Following || r.position != y) ok = false;
    }
    check("repeating table with excluded bar follows [0,80,160]", ok && tracker.height() == 960);
  }

  // 12. R1 S1 control: steady unhinted scrolling (byExp) across a wide (1280 px)
  //     page entering 80 px repeating rows after one screen of unique content
  //     must stay Following with exact placements (0 skips).
  {
    constexpr int ww = 1280, wh = 800, totalH = 2000;
    Buf widePage = makePage(ww, totalH);
    for (int y = wh; y < totalH; ++y) {
      const int r = (y - wh) / 40, dy = (y - wh) % 40;
      const uint8_t bg = (r % 2 == 0) ? 245 : 255;
      uint8_t* row = &widePage.px[size_t(y * ww) * 4];
      for (int x = 0; x < ww; ++x) {
        row[x * 4 + 0] = bg;
        row[x * 4 + 1] = bg;
        row[x * 4 + 2] = bg;
        row[x * 4 + 3] = 255;
      }
      if (dy == 39) std::memset(row, 210, size_t(ww) * 4);
      if (dy >= 12 && dy < 26) {
        for (int x = 64; x < ww - 128; x += 24)
          if (((x / 24 + dy) & 3) == 0) std::memset(row + x * 4, 32, 12 * 4);
        // Tiny per-row number at the right edge (< 0.2% of row width).
        for (int bit = 0; bit < 6; ++bit)
          if (((r + 1) >> bit) & 1) std::memset(row + (ww - 112 + bit * 6) * 4, 24, 4 * 4);
      }
    }
    MemoryCanvas canvas(ww);
    ScrollTracker tracker(canvas);
    bool ok = true;
    for (int y = 0; y <= totalH - wh; y += 20) {
      const auto r = tracker.addFrame(cropFrame(widePage, y, wh).view());
      if (r.status != TrackStatus::Placed || r.state != TrackState::Following || r.position != y) {
        ok = false;
        break;
      }
    }
    const auto totals = tracker.finish();
    check("wide steady byExp scroll across repeating rows stays exact",
          ok && totals.skipped == 0 && totals.top == 0 && totals.bottom == totalH);
  }

  // 13. R1 S2 control: stationary hover highlight over repeating rows (h = 600,
  //     y = 121 -> 177, true +56) makes -344 look unique while +456 repeats;
  //     pruning +456 must not promote the wrong -344 match.
  {
    constexpr int hh = 600;
    bool ok = true;
    for (const Buf* src : {&tablePage, &variedTable}) {
      Buf f0 = cropFrame(*src, 121, hh);
      Buf f1 = cropFrame(*src, 177, hh);
      // Stationary hover tint across screen rows 220..260 (present in both frames).
      for (Buf* f : {&f0, &f1})
        for (int y = 220; y < 260; ++y)
          for (int x = 0; x < w; ++x) {
            uint8_t* p = &f->px[size_t(y * w + x) * 4];
            p[0] = uint8_t(p[0] > 30 ? p[0] - 30 : 0);
            p[1] = uint8_t(p[1] > 20 ? p[1] - 20 : 0);
          }
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      tracker.addFrame(f0.view());
      const auto r = tracker.addFrame(f1.view());
      if (!((r.status == TrackStatus::Skipped && r.reason == SkipReason::Ambiguous) ||
            (r.status == TrackStatus::Placed && r.position == 56)))
        ok = false;
    }
    check("stationary hover on repeating table does not place wrong -344 jump", ok);
  }

  // 14. CodeRabbit 4958532881 + R1 S5 + R2 S9 control: mostly unique frames
  //     where only the 56-row narrow overlap (d = +744) repeats inside b, so
  //     searchPair finds no match and searchNarrowOverlap handles the frame;
  //     hinted snap stays placed while unhinted is refused as Ambiguous.
  {
    const Buf page2 = makePage(w, 2 * h);
    Buf a = cropFrame(page2, 0, h);
    Buf b = cropFrame(page2, h, h);
    std::memcpy(a.px.data() + size_t(744 * w) * 4, page2.px.data() + size_t(200 * w) * 4, size_t(56 * w) * 4);
    std::memcpy(b.px.data(), page2.px.data() + size_t(200 * w) * 4, size_t(56 * w) * 4);
    std::memcpy(b.px.data() + size_t(344 * w) * 4, page2.px.data() + size_t(200 * w) * 4, size_t(56 * w) * 4);
    {
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      tracker.addFrame(a.view());
      const auto r = tracker.addFrame(b.view(), {true, 744, 16});
      check("hinted narrow snap onto repeating overlap stays placed",
            r.status == TrackStatus::Placed && r.position == 744 && tracker.height() == 1544);
    }
    {
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      tracker.addFrame(a.view());
      const auto r = tracker.addFrame(b.view());
      check("unhinted narrow snap onto repeating overlap is refused",
            r.status == TrackStatus::Skipped && r.reason == SkipReason::Ambiguous && tracker.height() == h);
    }
  }

  // 15. CodeRabbit 4958532893 control: unhinted narrow search must not promote
  //     a weaker non-repeating peak when a stronger repeating peak was vetoed.
  {
    const Buf page2 = makePage(w, 2 * h);
    Buf a = cropFrame(page2, 0, h);
    Buf b = cropFrame(page2, h, h);
    // Top 56 rows of b repeat verbatim at b[344..400) and match a[744..800)
    // exactly (d = +744, cells = 1.00, repeating).
    std::memcpy(a.px.data() + size_t(744 * w) * 4, page2.px.data() + size_t(200 * w) * 4, size_t(56 * w) * 4);
    std::memcpy(b.px.data(), page2.px.data() + size_t(200 * w) * 4, size_t(56 * w) * 4);
    std::memcpy(b.px.data() + size_t(344 * w) * 4, page2.px.data() + size_t(200 * w) * 4, size_t(56 * w) * 4);
    // Bottom 56 rows of b match unique a[0..56) except a 32 px inverted strip
    // (d = -744, non-repeating ~0.95 peak below 1.00 - tieCells).
    std::memcpy(b.px.data() + size_t(744 * w) * 4, a.px.data(), size_t(56 * w) * 4);
    for (int y = 744; y < 800; ++y)
      for (int x = 120; x < 152; ++x)
        for (int ch = 0; ch < 3; ++ch) b.px[size_t(y * w + x) * 4 + size_t(ch)] ^= 0xFFu;
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(a.view());
    const auto r = tracker.addFrame(b.view());
    check("vetoed stronger repeating narrow peak blocks weaker narrow survivor",
          r.status == TrackStatus::Skipped && r.reason == SkipReason::Ambiguous && tracker.height() == h);
  }

  // 16. CodeRabbit 4958532899 control: moving setExcluded between ref and cur
  //     preserves exclRef_ so a ref-only repeat masked in ref is still caught.
  {
    const Buf page2 = makePage(w, 2 * h);
    Buf f0 = cropFrame(page2, 0, h);
    Buf f1 = cropFrame(page2, h, h);
    // 240-row slice appears once in f1 ([0..240)) and twice in f0 ([160..400)
    // and [560..800)), with an excluded capture bar painted over f0[200..260).
    std::memcpy(f0.px.data() + size_t(160 * w) * 4, page2.px.data(), size_t(240 * w) * 4);
    std::memcpy(f0.px.data() + size_t(560 * w) * 4, page2.px.data(), size_t(240 * w) * 4);
    std::memcpy(f1.px.data(), page2.px.data(), size_t(240 * w) * 4);
    for (int y = 200; y < 260; ++y) std::memset(f0.px.data() + size_t(y * w + 80) * 4, 16, 600 * 4);
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    tracker.setExcluded({80, 200, 600, 60});
    tracker.addFrame(f0.view());
    tracker.setExcluded({0, 0, 0, 0});
    const auto r = tracker.addFrame(f1.view());
    check("moved excluded rect still masks ref copy during overlapRepeats",
          r.status == TrackStatus::Skipped && r.reason == SkipReason::Ambiguous && tracker.height() == h);
  }

  // 17. R1 S4 wide periodic control: 1900x950 wide periodic table with unique
  //     headers stays exact at 80 px steps without pathological frame cost.
  {
    constexpr int ww = 1900, wh = 950;
    Buf wide = makePage(ww, 2000);
    for (int r = 0; r < 50; ++r) {
      const int y = r * 40;
      if (r % 10 == 0) continue;  // Keep unique makePage headers every 400 px.
      const uint8_t bg = (r % 2 == 0) ? 244 : 255;
      for (int dy = 0; dy < 40; ++dy) {
        uint8_t* row = &wide.px[size_t((y + dy) * ww) * 4];
        std::memset(row, bg, size_t(ww) * 4);
        if (dy == 39) std::memset(row, 212, size_t(ww) * 4);
        if (dy >= 12 && dy < 26)
          for (int x = 80; x < ww - 80; x += 32)
            if (((x / 32 + (r % 5) + dy) & 3) == 0) std::memset(row + x * 4, 28, 16 * 4);
      }
    }
    MemoryCanvas canvas(ww);
    ScrollTracker tracker(canvas);
    bool ok = true;
    for (int y = 0; y <= 800; y += 80) {
      const auto r = tracker.addFrame(cropFrame(wide, y, wh).view());
      if (r.status != TrackStatus::Placed || r.state != TrackState::Following || r.position != y) ok = false;
    }
    check("wide 1900x950 periodic table with headers places exact 80 px steps", ok && tracker.height() == 1750);
  }

  // 18. CodeRabbit 4958532906 control: an ambiguous whole-overlap rescue must
  //     override a weaker accepted pair pick (pick >= 0) instead of placing it.
  {
    // Build a 200 px-period repeating table (uniform bg, 5-row text cycle) so
    // d = -200 and -400 fail judge coverage (stillRows > movedRows) yet have
    // 1.00 whole-overlap agreement and repeat, while d = +704 is a weaker
    // (~0.93) accepted unique match on the disjoint 96-row slice.
    Buf rep200{w, h, std::vector<uint8_t>(size_t(w) * size_t(h) * 4, 250)};
    for (int r = 0; r < h / 40; ++r) {
      const int tpl = r % 5;
      for (int dy = 0; dy < 40; ++dy) {
        uint8_t* row = &rep200.px[size_t((r * 40 + dy) * w) * 4];
        std::memset(row, 250, size_t(w) * 4);
        if (dy == 39) std::memset(row, 210, size_t(w) * 4);
        if (dy >= 10 && dy < 28)
          for (int x = 40; x < w - 40; x += 24)
            if (((x / 24 + tpl + dy) % 5) == 0) std::memset(row + x * 4, 28, 12 * 4);
      }
    }
    const Buf uniq = makePage(w, 96);
    Buf f0 = rep200;
    Buf f1 = rep200;
    std::memcpy(f0.px.data() + size_t(704 * w) * 4, uniq.px.data(), size_t(96 * w) * 4);
    std::memcpy(f1.px.data(), uniq.px.data(), size_t(96 * w) * 4);
    for (int y = 0; y < 96; ++y)
      for (int x = 120; x < 168; ++x)
        for (int ch = 0; ch < 3; ++ch) f1.px[size_t(y * w + x) * 4 + size_t(ch)] ^= 0xFFu;
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(f0.view());
    const auto r = tracker.addFrame(f1.view());
    check("wholeAmbiguous overrides weaker accepted pick instead of placing it",
          r.status == TrackStatus::Skipped && r.reason == SkipReason::Ambiguous && tracker.height() == h);
  }

  // 19. R2 S8 control: variable-speed unhinted scroll [0, 100, 120] on 40 px
  //     numbered rows (80 px alternating shading, 1 text template). The prior
  //     +100 speed must not let byExp pick repeating +100 (~0.99) over exact
  //     non-repeating +20 (1.00).
  {
    constexpr int rowsN = 25;
    Buf numPage{w, rowsN * 40, std::vector<uint8_t>(size_t(w) * size_t(rowsN * 40) * 4, 255)};
    for (int r = 0; r < rowsN; ++r) {
      const uint8_t bg = (r % 2 == 0) ? 244 : 255;
      const int b0 = 8 + (r % 5) * 4;
      const int b1 = 8 + ((r / 5) % 5) * 4;
      for (int dy = 0; dy < 40; ++dy) {
        uint8_t* row = &numPage.px[size_t((r * 40 + dy) * w) * 4];
        std::memset(row, bg, size_t(w) * 4);
        if (dy == 39) std::memset(row, 210, size_t(w) * 4);
        if (dy >= 8 && dy < 32) {
          for (int x = 40; x < 688; x += 8)
            if (((x / 8 + dy) & 1) == 0) std::memset(row + x * 4, 32, 8 * 4);
          // Unique per-row 2-column marker (x = 704..712 and 712..720):
          // deterministic 0.41%..0.82% difference between any two distinct rows
          // so +100 ties +20 and repeats while +20 stays non-repeating.
          if (dy >= b0 && dy < b0 + 4) std::memset(row + 704 * 4, 24, 8 * 4);
          if (dy >= b1 && dy < b1 + 4) std::memset(row + 712 * 4, 24, 8 * 4);
        }
      }
    }
    runExact("variable speed [0,100,120] on numbered rows places exact 920 px page", numPage, {0, 100, 120}, 920);
  }

  // 20. R3 S11 controls: constant-speed unhinted scrolling (byExp) must not be
  //     overruled by a tied rival that does not clearly beat the pick in
  //     colour-aware overlap agreement (both 3-template table with no sticky
  //     header and numbered rows under a 48 px sticky header).
  {
    constexpr int sw = 1024, rowH = 40;
    auto fillRectW = [&](Buf& buf, int x0, int y0, int x1, int y1, uint8_t r, uint8_t g, uint8_t b) {
      x0 = std::max(0, x0);
      x1 = std::min(buf.w, x1);
      y0 = std::max(0, y0);
      y1 = std::min(buf.h, y1);
      for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
          uint8_t* p = &buf.px[size_t(y * buf.w + x) * 4];
          p[0] = b;
          p[1] = g;
          p[2] = r;
          p[3] = 255;
        }
    };
    auto drawGlyphsW = [&](Buf& buf, int x0, int y0, int count, uint32_t seed, uint8_t ink = 30) {
      for (int i = 0; i < count; ++i) {
        uint32_t v = (seed + uint32_t(i) * 2654435761u) ^ (uint32_t(i) * 2246822519u);
        v = (v ^ (v >> 16)) * 3266489917u;
        v ^= v >> 13;
        for (int dy = 0; dy < 14; ++dy)
          for (int dx = 0; dx < 6; ++dx)
            if ((v >> ((dx + dy * 3) & 31)) & 1u) {
              const int x = x0 + i * 9 + dx, y = y0 + dy;
              if (x >= 0 && x < buf.w && y >= 0 && y < buf.h) {
                uint8_t* p = &buf.px[size_t(y * buf.w + x) * 4];
                p[0] = p[1] = p[2] = ink;
                p[3] = 255;
              }
            }
      }
    };
    auto makeSteadyPage = [&](int rows, int rh, int tplN, bool numbered, int hdrPeriod) {
      Buf p{sw, rows * rh, std::vector<uint8_t>(size_t(sw) * size_t(rows * rh) * 4, 255)};
      const int n = (sw - 120) / 9;
      for (int r = 0; r < rows; ++r) {
        const int y = r * rh, ty = y + std::max(1, (rh - 14) / 2);
        if (r < 9) {
          drawGlyphsW(p, 24, ty, n, uint32_t(r + 1) * 7919u * 31u + 5u);
        } else if (hdrPeriod > 0 && r % hdrPeriod == 0) {
          fillRectW(p, 0, y, sw, y + rh, uint8_t(28 + (r * 7) % 60), uint8_t(52 + (r * 5) % 50),
                    uint8_t(84 + (r * 3) % 60));
          drawGlyphsW(p, 24, ty, n, uint32_t(r + 1) * 7919u, 255);
        } else {
          fillRectW(p, 0, y, sw, y + rh, r % 2 ? 255 : 244, r % 2 ? 255 : 247, r % 2 ? 255 : 251);
          fillRectW(p, 0, y + rh - 1, sw, y + rh, 212, 220, 230);
          drawGlyphsW(p, 90, ty, n, uint32_t(r % tplN + 11) * 2654435761u);
          if (numbered) {
            int val = r;
            for (int k = 4; k >= 0; --k) {
              drawGlyphsW(p, 20 + k * 9, ty, 1, 1000u + uint32_t(val % 10) * 77773u);
              val /= 10;
            }
          }
        }
      }
      return p;
    };
    // 20a. No sticky header: 3 templates, 9 unique intro rows, header every 30
    //      rows, 640 px frame, steady 40 px steps.
    {
      const Buf p = makeSteadyPage(40, rowH, 3, false, 30);
      MemoryCanvas canvas(sw);
      ScrollTracker tracker(canvas);
      bool ok = true;
      for (int i = 0; i < 14; ++i) {
        const int y = i * 40;
        const auto res = tracker.addFrame(cropFrame(p, y, 640).view());
        if (res.status != TrackStatus::Placed || res.state != TrackState::Following || res.position != y) ok = false;
      }
      const auto totals = tracker.finish();
      check("steady 40 px scroll across 3-template table (h=640) stays exact",
            ok && totals.skipped == 0 && totals.top == 0 && totals.bottom == 1160);
    }
    // 20b. 48 px sticky header: numbered rows after 9-row unique intro, 500 px
    //      frame, steady 100 px steps.
    {
      const Buf p = makeSteadyPage(50, rowH, 1, true, 0);
      Buf sticky{sw, 48, std::vector<uint8_t>(size_t(sw) * 48 * 4, 255)};
      fillRectW(sticky, 0, 0, sw, 48, 20, 60, 120);
      drawGlyphsW(sticky, 24, 17, 40, 991u, 255);
      MemoryCanvas canvas(sw);
      ScrollTracker tracker(canvas);
      bool ok = true;
      for (int i = 0; i < 14; ++i) {
        const int y = i * 100;
        Buf f = cropFrame(p, y, 500);
        std::memcpy(f.px.data(), sticky.px.data(), sticky.px.size());
        const auto res = tracker.addFrame(f.view());
        if (res.status != TrackStatus::Placed || res.state != TrackState::Following || res.position != y) ok = false;
      }
      const auto totals = tracker.finish();
      check("steady 100 px scroll across numbered rows under 48 px sticky header stays exact",
            ok && totals.skipped == 0 && totals.top == 0 && totals.bottom == 1800);
    }
    // 20c. R4 S15 control: 24x24 changing spinner at frame centre must not let a
    //      shorter-overlap wrong rival overrule steady 75 px byExp scrolling.
    {
      const Buf p = makeSteadyPage(60, 25, 4, false, 21);
      MemoryCanvas canvas(sw);
      ScrollTracker tracker(canvas);
      bool ok = true;
      for (int i = 0; i < 14; ++i) {
        const int y = i * 75;
        Buf f = cropFrame(p, y, 420);
        fillRectW(f, sw / 2, 420 / 2, sw / 2 + 24, 420 / 2 + 24, uint8_t((i * 70) % 255), 90, 40);
        const auto res = tracker.addFrame(f.view());
        if (res.status != TrackStatus::Placed || res.state != TrackState::Following || res.position != y) ok = false;
      }
      const auto totals = tracker.finish();
      check("steady 75 px scroll with 24x24 centre spinner stays exact",
            ok && totals.skipped == 0 && totals.top == 0 && totals.bottom == 1395);
    }
    // 20d. R5 S15 control: near-still or opposite-sign rivals must not overrule
    //      steady 51 px byExp scrolling with a 24x24 centre spinner (h=480).
    {
      const Buf p = makeSteadyPage(60, 25, 2, false, 33);
      MemoryCanvas canvas(sw);
      ScrollTracker tracker(canvas);
      bool ok = true;
      for (int i = 0; i < 14; ++i) {
        const int y = i * 51;
        Buf f = cropFrame(p, y, 480);
        fillRectW(f, sw / 2, 480 / 2, sw / 2 + 24, 480 / 2 + 24, uint8_t((i * 70) % 255), 90, 40);
        const auto res = tracker.addFrame(f.view());
        if (res.status != TrackStatus::Placed || res.state != TrackState::Following || res.position != y) ok = false;
      }
      const auto totals = tracker.finish();
      check("steady 51 px scroll with 24x24 centre spinner stays exact",
            ok && totals.skipped == 0 && totals.top == 0 && totals.bottom == 1143);
    }
    // 21a. R5 S18 control: after rejecting a repeating pair match, searchStore
    //      must not place onto an identical section far back in the saved image
    //      (|d| > height - minOverlapRows).
    {
      const Buf p = makeSteadyPage(80, 40, 3, false, 15);
      MemoryCanvas canvas(sw);
      ScrollTracker tracker(canvas);
      bool setupOk = true;
      for (int i = 0; i < 10; ++i) {
        const int y = i * 246;
        const auto res = tracker.addFrame(cropFrame(p, y, 480).view());
        if (res.status != TrackStatus::Placed || res.state != TrackState::Following || res.position != y ||
            tracker.top() != 0 || tracker.bottom() != y + 480 || tracker.height() != y + 480)
          setupOk = false;
      }
      const auto probe = tracker.addFrame(cropFrame(p, 2460, 480).view());
      const bool probeOk = probe.status == TrackStatus::Skipped && probe.reason == SkipReason::Ambiguous &&
                           tracker.top() == 0 && tracker.bottom() == 2694 && tracker.height() == 2694;
      check("rejected repeating step does not jump far back in saved image", setupOk && probeOk);
    }
    // 21b. Genuine direction reversal control with S15/S18 active: steady
    //      forward scroll then genuine reverse across unique headers stays exact.
    {
      const Buf p = makeSteadyPage(40, 40, 3, false, 10);
      MemoryCanvas canvas(sw);
      ScrollTracker tracker(canvas);
      bool ok = true;
      for (int y : {0, 80, 160, 240, 320, 400, 320, 240, 160, 80, 0}) {
        const auto res = tracker.addFrame(cropFrame(p, y, 640).view());
        if (res.status != TrackStatus::Placed || res.state != TrackState::Following || res.position != y) ok = false;
      }
      const auto totals = tracker.finish();
      check("genuine direction reversal on header-anchored repeating table stays exact",
            ok && totals.skipped == 0 && totals.top == 0 && totals.bottom == 1040);
    }
    // 21c. Distant unique recovery control with S18 active: jumping back more
    //      than height - minOverlapRows onto unique saved content (both directly
    //      and after Lost) still recovers cleanly at the exact coordinate.
    {
      const Buf uniq = makePage(w, 3600);
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      bool ok = true;
      for (int y = 0; y <= 1600; y += 200) {
        const auto res = tracker.addFrame(cropFrame(uniq, y, h).view());
        if (res.status != TrackStatus::Placed || res.position != y) ok = false;
      }
      // Direct distant jump back (|d| = 1400 > 800 - 48) with no repeatRejected.
      const auto back = tracker.addFrame(cropFrame(uniq, 200, h).view());
      const auto cont = tracker.addFrame(cropFrame(uniq, 280, h).view());
      ok &= back.status == TrackStatus::Placed && back.position == 200 && cont.status == TrackStatus::Placed &&
            cont.position == 280;
      // Jump past canvas to enter Lost, then recover at distant unique saved place.
      tracker.addFrame(cropFrame(uniq, 2400, h).view());
      const auto lost = tracker.addFrame(cropFrame(uniq, 2800, h).view());
      const auto rec = tracker.addFrame(cropFrame(uniq, 1200, h).view());
      const auto rec2 = tracker.addFrame(cropFrame(uniq, 1280, h).view());
      ok &= lost.state == TrackState::Lost && rec.status == TrackStatus::Placed && rec.position == 1200 &&
            rec2.status == TrackStatus::Placed && rec2.position == 1280 && tracker.state() == TrackState::Following;
      check("distant unique saved-image recovery stays exact with S18 guard", ok && tracker.height() == 2400);
    }
    // 22. CodeRabbit PRRT_kwDOVAOkmM7FoQHU control: when pair-retry observeOnce
    //     marks the sole distinguishing animated banner dynamic, the repeat
    //     cache must be invalidated and the refreshed unhinted overlap rechecked
    //     so the newly self-repeating match is refused as Ambiguous.
    {
      constexpr int rw = 760, rh = 340;
      Buf repPage{rw, 800, std::vector<uint8_t>(size_t(rw) * 800 * 4, 250)};
      for (int r = 0; r < 800 / 40; ++r) {
        const uint32_t tpl = uint32_t(r % 4);
        for (int dy = 0; dy < 40; ++dy) {
          uint8_t* row = &repPage.px[size_t((r * 40 + dy) * rw) * 4];
          const uint8_t bg = (tpl & 1u) ? 242 : 255;
          for (int x = 0; x < rw; ++x) {
            row[4 * x + 0] = bg;
            row[4 * x + 1] = bg;
            row[4 * x + 2] = bg;
            row[4 * x + 3] = 255;
          }
          if (dy >= 6 && dy < 34) {
            for (int x = 32; x < rw - 32; x += 8) {
              uint32_t v =
                  (tpl + 1u) * 2654435761u ^ uint32_t(dy / 4) * 2246822519u ^ uint32_t(x / 8) * 3266489917u;
              v ^= v >> 16;
              if ((v & 3u) == 0u) {
                for (int dx = 0; dx < 6; ++dx) {
                  row[4 * (x + dx) + 0] = 30;
                  row[4 * (x + dx) + 1] = 30;
                  row[4 * (x + dx) + 2] = 30;
                }
              }
            }
          }
        }
      }
      auto paintBanner = [&](Buf& f, int viewY, uint32_t seed) {
        for (int py = 240; py < 280; ++py) {
          const int y = py - viewY;
          if (y < 0 || y >= f.h) continue;
          for (int x = 0; x < rw; ++x) {
            uint8_t v = 255;
            if (seed == 1) v = (py & 1) ? 10 : 50;
            else if (seed == 2) v = (py & 1) ? 90 : 130;
            else v = (py & 1) ? 160 : 200;
            uint8_t* q = &f.px[size_t(y * rw + x) * 4];
            q[0] = v;
            q[1] = v;
            q[2] = v;
            q[3] = 255;
          }
        }
      };
      MemoryCanvas canvas(rw);
      ScrollTracker tracker(canvas);
      bool setupOk = true;
      for (int i = 0; i < 4; ++i) {
        Buf f = cropFrame(repPage, i * 40, rh);
        paintBanner(f, i * 40, 1);
        const auto r = tracker.addFrame(f.view(), i ? TrackerHint{true, 40, 16} : TrackerHint{}, i * 33);
        if (r.status != TrackStatus::Placed || r.position != i * 40 || tracker.top() != 0 ||
            tracker.bottom() != i * 40 + rh)
          setupOk = false;
      }
      Buf stillF = cropFrame(repPage, 120, rh);
      paintBanner(stillF, 120, 2);
      const auto stillRes = tracker.addFrame(stillF.view(), {}, 4 * 33);
      setupOk &= stillRes.status == TrackStatus::NoMovement && stillRes.position == 120;
      Buf probeF = cropFrame(repPage, 100, rh);
      paintBanner(probeF, 100, 3);
      const auto probeRes = tracker.addFrame(probeF.view(), {}, 5 * 33);
      check("post-observeOnce pair retry rechecks unhinted repeat without stale cache",
            setupOk && probeRes.status == TrackStatus::Skipped && probeRes.reason == SkipReason::Ambiguous &&
                probeRes.position == 120 && tracker.top() == 0 && tracker.bottom() == 460);
    }
    // 23. #2703 consolidated stationary-hover 40 -> 152 control (h = 800,
    //     py = 400, r0 = ((y + 400) / 40) * 40 - y, R*85/100, G*93/100):
    //     stationary hover tints both single-frame repeating copies of the
    //     112-row -688 slice; joint-frame overlapRepeats must still refuse the
    //     false -688 placement across the full 10-frame sequence while keeping
    //     the no-hover sequence, stationary-hover anchored reversal/return,
    //     unique-header hover jump entering the joint loop, and numbered-row
    //     stationary-hover controls exact.
    {
      auto applyHover400 = [&](Buf& f, int y) {
        const int r0 = ((y + 400) / 40) * 40 - y;
        for (int yy = std::max(0, r0); yy < std::min(h, r0 + 40); ++yy)
          for (int x = 0; x < w; ++x) {
            uint8_t* q = &f.px[size_t(yy * w + x) * 4];
            q[2] = uint8_t(q[2] * 85 / 100);
            q[1] = uint8_t(q[1] * 93 / 100);
          }
      };
      // 23a. Exact 2-frame 40 -> 152 (true displacement +112, must not place -688).
      {
        Buf f0 = cropFrame(tablePage, 40, h);
        Buf f1 = cropFrame(tablePage, 152, h);
        applyHover400(f0, 40);
        applyHover400(f1, 152);
        MemoryCanvas canvas(w);
        ScrollTracker tracker(canvas);
        tracker.addFrame(f0.view(), {}, 0);
        const auto r = tracker.addFrame(f1.view(), {}, 33);
        const bool ok = (r.status == TrackStatus::Skipped && r.reason == SkipReason::Ambiguous && tracker.height() == h) ||
                        (r.status == TrackStatus::Placed && r.position == 112 && tracker.height() == h + 112);
        check("stationary hover 40->152 (h=800) does not place wrong -688 jump", ok);
      }
      // 23b. Full 10-frame sequence [40,152,187,306,361,392,464,522,600,620] with hover vs no-hover.
      const std::vector<int> hoverSeq = {40, 152, 187, 306, 361, 392, 464, 522, 600, 620};
      {
        MemoryCanvas canvas(w);
        ScrollTracker tracker(canvas);
        int wrong = 0;
        for (size_t i = 0; i < hoverSeq.size(); ++i) {
          Buf f = cropFrame(tablePage, hoverSeq[i], h);
          applyHover400(f, hoverSeq[i]);
          const auto r = tracker.addFrame(f.view(), {}, static_cast<long long>(i) * 33);
          if (r.status == TrackStatus::Placed && r.position != hoverSeq[i] - hoverSeq[0]) ++wrong;
        }
        check("stationary hover 10-frame sequence has zero silent wrong placements",
              wrong == 0 && tracker.top() >= 0 && tracker.height() <= hoverSeq.back() - hoverSeq.front() + h);
      }
      {
        MemoryCanvas canvas(w);
        ScrollTracker tracker(canvas);
        bool ok = true;
        for (size_t i = 0; i < hoverSeq.size(); ++i) {
          const Buf f = cropFrame(tablePage, hoverSeq[i], h);
          const auto r = tracker.addFrame(f.view(), {}, static_cast<long long>(i) * 33);
          if (r.status != TrackStatus::Placed || r.state != TrackState::Following ||
              r.position != hoverSeq[i] - hoverSeq[0])
            ok = false;
        }
        check("no-hover 10-frame sequence [40..620] stays exact",
              ok && tracker.top() == 0 && tracker.bottom() == hoverSeq.back() - hoverSeq.front() + h);
      }
      // 23c. Stationary-hover genuine reversal and anchored return on unique page.
      {
        const Buf uniq = makePage(w, 1600);
        MemoryCanvas canvas(w);
        ScrollTracker tracker(canvas);
        bool ok = true;
        for (int y : {0, 120, 240, 360, 240, 120, 0}) {
          Buf f = cropFrame(uniq, y, h);
          applyHover400(f, y);
          const auto r = tracker.addFrame(f.view());
          if (r.status != TrackStatus::Placed || r.state != TrackState::Following || r.position != y) ok = false;
        }
        check("stationary hover genuine reversal and return on unique page stays exact",
              ok && tracker.top() == 0 && tracker.bottom() == 1160);
      }
      // 23d. Stationary-hover anchored return after entering Lost recovers at exact coordinate.
      {
        const Buf uniq = makePage(w, 2800);
        MemoryCanvas canvas(w);
        ScrollTracker tracker(canvas);
        bool ok = true;
        for (int y : {0, 140, 280, 420, 560}) {
          Buf f = cropFrame(uniq, y, h);
          applyHover400(f, y);
          const auto r = tracker.addFrame(f.view());
          if (r.status != TrackStatus::Placed || r.state != TrackState::Following || r.position != y) ok = false;
        }
        for (int y : {1600, 1720, 1840}) {
          Buf f = cropFrame(uniq, y, h);
          applyHover400(f, y);
          const auto r = tracker.addFrame(f.view());
          if (r.status != TrackStatus::Skipped) ok = false;
        }
        if (tracker.state() != TrackState::Lost) ok = false;
        TrackResult lastRec;
        for (int y : {460, 520, 580}) {
          Buf f = cropFrame(uniq, y, h);
          applyHover400(f, y);
          lastRec = tracker.addFrame(f.view());
          if (lastRec.status != TrackStatus::Skipped && lastRec.position != y) ok = false;
        }
        check("stationary hover anchored return after loss recovers at exact coordinate",
              ok && lastRec.status == TrackStatus::Placed && lastRec.position == 580 &&
                  tracker.state() == TrackState::Following && tracker.top() == 0 && tracker.bottom() == 1380);
      }
      // 23e. Stationary-hover positive control that enters the joint-frame loop
      //      on a true near-exact candidate: 40 -> 600 on tablePage puts the
      //      240-row overlap [600..840) (containing unique header y=800) clear
      //      of py=400 in both frames while a smaller-offset period-shift peer
      //      (-240) is accepted, so joint overlapRepeats runs and must NOT
      //      falsely reject the true +560 placement.
      {
        Buf f0 = cropFrame(tablePage, 40, h);
        Buf f1 = cropFrame(tablePage, 600, h);
        applyHover400(f0, 40);
        applyHover400(f1, 600);
        MemoryCanvas canvas(w);
        ScrollTracker tracker(canvas);
        tracker.addFrame(f0.view(), {}, 0);
        const auto r = tracker.addFrame(f1.view(), {}, 33);
        check("stationary hover 40->600 unique-header jump enters joint check and stays exact",
              r.status == TrackStatus::Placed && r.state == TrackState::Following && r.position == 560 &&
                  tracker.top() == 0 && tracker.bottom() == 1360);
      }
      // 23f. Stationary-hover numbered-row table control (distinct per-row text
      //      across columns so row identities stay clear under a 40 px hover)
      //      tracks forward and reverse without false rejection.
      {
        const int numRows = 50, rowH = 40;
        Buf numPage{w, numRows * rowH, std::vector<uint8_t>(size_t(w * numRows * rowH) * 4, 255)};
        auto fillR = [&](int x0, int y0, int x1, int y1, uint8_t r, uint8_t g, uint8_t b) {
          for (int yy = std::max(0, y0); yy < std::min(numPage.h, y1); ++yy)
            for (int xx = std::max(0, x0); xx < std::min(w, x1); ++xx) {
              uint8_t* p = &numPage.px[size_t(yy * w + xx) * 4];
              p[0] = b; p[1] = g; p[2] = r; p[3] = 255;
            }
        };
        auto drawG = [&](int x0, int y0, int count, uint32_t seed) {
          for (int i = 0; i < count; ++i) {
            uint32_t v = (seed + uint32_t(i) * 2654435761u) ^ (uint32_t(i) * 2246822519u);
            v = (v ^ (v >> 16)) * 3266489917u;
            for (int dy = 0; dy < 14; ++dy)
              for (int dx = 0; dx < 6; ++dx)
                if ((v >> ((dx + dy * 3) & 31)) & 1u) {
                  const int xx = x0 + i * 9 + dx, yy = y0 + dy;
                  if (xx >= 0 && xx < w && yy >= 0 && yy < numPage.h) {
                    uint8_t* p = &numPage.px[size_t(yy * w + xx) * 4];
                    p[0] = 44; p[1] = 32; p[2] = 24; p[3] = 255;
                  }
                }
          }
        };
        for (int r = 0; r < numRows; ++r) {
          const int y = r * rowH;
          const uint8_t br = (r % 2 == 0) ? 244 : 255;
          const uint8_t bg = (r % 2 == 0) ? 247 : 255;
          const uint8_t bb = (r % 2 == 0) ? 251 : 255;
          fillR(0, y, w, y + rowH, br, bg, bb);
          fillR(0, y + rowH - 1, w, y + rowH, 212, 220, 230);
          drawG(24, y + 12, 68, uint32_t(r + 1) * 7919u);
        }
        MemoryCanvas canvas(w);
        ScrollTracker tracker(canvas);
        bool ok = true;
        for (int y : {0, 120, 240, 360, 240, 120, 0}) {
          Buf f = cropFrame(numPage, y, h);
          applyHover400(f, y);
          const auto r = tracker.addFrame(f.view());
          if (r.status != TrackStatus::Placed || r.state != TrackState::Following || r.position != y) ok = false;
        }
        check("stationary hover numbered-row table tracks forward and reverse",
              ok && tracker.top() == 0 && tracker.bottom() == 1160);
      }
    }
  }
}

// #2626: most of each 40 px row repeats after two rows. The changed
// marks alone cover little area, but the entire overlap agrees at +80.
Buf numberedRows(int first = 0, int height = 960, int markTop = 12) {
  Buf page{1280, height, std::vector<uint8_t>(1280 * height * 4, 255)};
  for (int y = 0; y < page.h; ++y) {
    const int j = first + y / 40, dy = y % 40;
    auto stripe = [&](int x, int width, int b, int g, int r) {
      auto* p = page.px.data() + 4 * (y * page.w + x);
      for (int i = 0; i < width; ++i) {
        *p++ = uint8_t(b);
        *p++ = uint8_t(g);
        *p++ = uint8_t(r);
        ++p;
      }
    };
    stripe(0, page.w, 248, 212, 194 + 41 * (j % 2));
    if (dy >= markTop && dy < 28)
      for (int i = 0; i < 16; ++i) stripe(24 + i * 12, 7, 20, 20, 20);
    if (dy >= 10 && dy < 30 && (dy - 10) % 3 == 0)
      for (int i = 0; i < 7; ++i)
        if (j & (1 << i)) stripe(212 + i * 8, 7, 20, 20, 20);
    if (dy >= 3 && dy < 37)
      for (int i = 0; i < 10; ++i) {
        const int v = j & (1 << i) ? 20 : 247;
        stripe(360 + i * 56, 52, v, v, v);
      }
    for (int i = 0; i < 19; ++i) {
      const int v = ((j * 571 + i * 941 + j * i * 47) % 997) * 255 / 997;
      stripe(965 + i * 16, 16, 79, 255 - v, v);
    }
  }
  return page;
}

// With this much repeated texture 98% of the cells agree in place.
// The same unique jump must win as the wheel estimate catches up.
void testHintedSnap() {
  Buf page = numberedRows();
  for (int y = 0; y < page.h; ++y) {
    auto* row = page.px.data() + y * page.w * 4;
    std::memset(row, y % 2 ? 240 : 40, 200 * 4);
    std::memset(row + 280 * 4, y % 2 ? 240 : 40, 420 * 4);
  }
  for (TrackerHint hint : {TrackerHint{true, 0, 4}, TrackerHint{true, 80, 32}}) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(page, 0, 800).view());
    const auto moved = tracker.addFrame(cropFrame(page, 80, 800).view(), hint);
    check("repeating rows placed despite wheel timing", moved.status == TrackStatus::Placed && moved.position == 80);
  }
}

// #2638: the last four notches clamp to six rows. +249 and +255
// tie on their moving tiles, but only +240 matches the entire overlap.
void testClampedSnap() {
  const Buf page = numberedRows(74, 1040, 9);
  const Buf before = cropFrame(page, 0, 800);
  const Buf after = cropFrame(page, 240, 800);
  const auto track = [&](const Buf& frame, TrackerHint hint) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(before.view());
    return tracker.addFrame(frame.view(), hint);
  };
  const TrackerHint wheel{true, 252, 109};
  for (const auto hint : {wheel, TrackerHint{true, 320, 132}}) {
    const auto r = track(after, hint);
    check("clamped snap beats weak ties", r.status == TrackStatus::Placed && r.position == 240);
  }
  check("no wheel evidence for tied matches", track(after, {}).reason == SkipReason::Ambiguous);
  check("step outside wheel estimate stays ambiguous", track(after, {true, 80, 32}).reason == SkipReason::Ambiguous);
  // The buffer arrived during the next approach, before the next send.
  check("three of four notches arrived early", track(after, {true, 64, 26, 80, 4}).position == 240);
  check("two notches cannot explain three", track(after, {true, 64, 26, 80, 2}).reason == SkipReason::Ambiguous);
  check("fractional notch stays ambiguous", track(after, {true, 64, 26, 81, 4}).reason == SkipReason::Ambiguous);
  check("late move stays ambiguous", track(after, {true, 400, 10, 80, 5}).reason == SkipReason::Ambiguous);
  Buf changed = after;
  changed.px[4 * (100 * page.w + 4)] ^= 1;
  check("scrollbar margin does not vote", track(changed, wheel).position == 240);
  changed.px[4 * (100 * page.w + 316)] ^= 1;
  check("changed plain cell preserves ambiguity", track(changed, wheel).reason == SkipReason::Ambiguous);
  for (int barTop : {96, 336}) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    tracker.setExcluded({312, barTop, 8, 8});
    tracker.addFrame(before.view());
    check("excluded bar does not vote", tracker.addFrame(changed.view(), wheel).position == 240);
  }
  Buf repeated = after;
  std::memcpy(repeated.px.data() + 720 * page.w * 4, before.px.data(), 80 * page.w * 4);
  check("second exact overlap preserves ambiguity", track(repeated, wheel).reason == SkipReason::Ambiguous);
}

// #2644: one weak match won outright at +255. The real +240 had too
// little moving area, but matches every cell after the first notch.
void testSplitSnap() {
  const Buf page = numberedRows(28, 1040, 7);
  const Buf before = cropFrame(page, 0, 800);
  const Buf after = cropFrame(page, 240, 800);
  MemoryCanvas canvas(page.w);
  ScrollTracker tracker(canvas);
  tracker.addFrame(before.view());
  const auto r = tracker.addFrame(after.view(), {true, 17, 10, 80, 3});
  check("exact split step beats a weak winner", r.status == TrackStatus::Placed && r.position == 240);
  const auto totals = tracker.finish();
  check("split step keeps every pixel across the seam", canvas.image(totals.top, totals.bottom) == page.px);

  MemoryCanvas stillCanvas(page.w);
  ScrollTracker still(stillCanvas);
  still.addFrame(before.view());
  check("sent notches alone cannot move the page",
        still.addFrame(before.view(), {true, 17, 10, 80, 3}).status == TrackStatus::NoMovement);
}

// #2649: a half-screen jump leaves only a few changing columns, but
// they span the page and every row of the overlap agrees.
void testBoxedSnap() {
  const Buf page = numberedRows(28, 1200);
  const Buf before = cropFrame(page, 0, 800);
  const Buf after = cropFrame(page, 400, 800);
  const TrackerHint wheel{true, 272, 143, 64, 5};
  const auto track = [&](const Buf& a, const Buf& b, TrackerHint hint) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(a.view());
    const auto r = tracker.addFrame(b.view(), hint);
    const auto totals = tracker.finish();
    if (r.position == 400)
      check("half-screen seam keeps all rows", canvas.image(totals.top, totals.bottom) == page.px);
    return r.position;
  };
  // The same page drawn late: the wheel is further on than the frame (#3036).
  // The tracker widens the hint to 480 +- 70, so 400 is behind it.
  const TrackerHint late{true, 480, 30};
  for (const TrackerHint& hint : {wheel, late}) {
    check("wheel jump spans both sides", track(before, after, hint) == 400);
    check("stationary ruler stays put", track(before, before, hint) == 0);
  }
  check("off-hint box stays put", track(before, after, {true, 80, 32}) == 0);
  Buf repeated = after;
  std::memcpy(repeated.px.data() + 720 * page.w * 4, before.px.data(), 80 * page.w * 4);
  for (const TrackerHint& hint : {wheel, late})
    check("second overlap stays put", track(before, repeated, hint) == 0);
  for (int x : {0, 316}) {
    Buf a = before, b = after;
    for (Buf* frame : {&a, &b})
      std::memset(frame->px.data() + 4 * (100 * page.w + x), 0, 32);
    for (const TrackerHint& hint : {wheel, late})
      check("fixed detail stays put", track(a, b, hint) == 0);
  }

  // Only the middle pane scrolls. Even margins repeating at the
  // wheel distance agree perfectly across the overlap.
  for (bool plain : {false, true}) {
    Buf a = before, b = after;
    for (int y = 0; y < 800; ++y) {
      auto* row = a.px.data() + y * page.w * 4;
      auto* next = b.px.data() + y * page.w * 4;
      if (plain) {
        // Both edge bands of this half-width pane reach the outer
        // quarters of the voting area.
        std::memmove(row + 320 * 4, row + 600 * 4, 640 * 4);
        std::memmove(next + 320 * 4, next + 600 * 4, 640 * 4);
      }
      const int side = plain ? 320 : 400;
      for (int x : {0, page.w - side}) {
        std::memset(row + x * 4, plain || y % 40 < 20 ? 240 : 40, side * 4);
        std::memcpy(next + x * 4, row + x * 4, side * 4);
      }
    }
    for (const TrackerHint& hint : {wheel, late})
      check("inner pane stays put", track(a, b, hint) == 0);
  }
}

// The columns are where the ruler page has them: closer together, fewer of
// them change, and a step looks boxed.
Buf rulerRows(int height) {
  Buf page = numberedRows(28, height);
  for (int y = 0; y < page.h; ++y) {
    auto* row = page.px.data() + y * page.w * 4;
    std::memmove(row + 324 * 4, row + 360 * 4, 560 * 4);
    std::memmove(row + 884 * 4, row + 965 * 4, 304 * 4);
    for (int x = 1188; x < page.w; ++x) std::memcpy(row + x * 4, row, 4);
  }
  return page;
}

// #3036: a loaded desktop drew 80 px of the 166 the wheel had asked for. The
// frame was taken as still and became the reference two rows from where it
// was placed, so the picture lost those rows.
void testLateStep() {
  const Buf page = rulerRows(1200);
  for (TrackerHint hint : {TrackerHint{true, 166, 62}, TrackerHint{true, 240, 90}}) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(page, 0, 800).view());
    for (int y : {80, 160, 240, 320, 400})
      check("late step placed", tracker.addFrame(cropFrame(page, y, 800).view(), hint).position == y);
    check("wheel past the page's end adds nothing",
          tracker.addFrame(cropFrame(page, 400, 800).view(), hint).status == TrackStatus::NoMovement);
    const auto totals = tracker.finish();
    check("late steps keep every row", canvas.image(totals.top, totals.bottom) == page.px);
  }

  // The page stands still while the wheel goes on. One page's rows differ
  // only in their numbers; the other's are the same again every 320 px, so
  // any number of repeats fits.
  Buf same = page;
  for (int y = 320; y < same.h; ++y)
    std::memcpy(same.px.data() + y * same.w * 4, same.px.data() + (y - 320) * same.w * 4, same.w * 4);
  for (const Buf* rows : std::initializer_list<const Buf*>{&page, &same}) {
    // What changes in place: nothing, a caret, and the top row's highlight,
    // whose end leaves that row like the ones below it.
    for (int change : {0, 1, 2}) {
      MemoryCanvas canvas(rows->w);
      ScrollTracker tracker(canvas);
      const auto shown = [&](bool on) {
        Buf frame = cropFrame(*rows, 200, 800);
        if (on && change == 1)
          for (int y = 410; y < 430; ++y) std::memset(frame.px.data() + 4 * (y * frame.w + 600), 0, 8);
        if (on && change == 2) std::memset(frame.px.data(), 180, 40 * frame.w * 4);
        return frame;
      };
      tracker.addFrame(shown(true).view());
      bool on = true;
      for (TrackerHint hint : {TrackerHint{true, 80, 31}, TrackerHint{true, 166, 62}, TrackerHint{true, 240, 90},
                               TrackerHint{true, 400, 150}, TrackerHint{true, 640, 240}}) {
        on = !on;
        const auto r = tracker.addFrame(shown(on).view(), hint);
        check("wheel alone moves no repeating page", r.position == 0 && r.status != TrackStatus::Placed);
      }
      const auto totals = tracker.finish();
      check("no row added while the page stands", totals.bottom - totals.top == 800);
    }
  }
  // It really moves, by 160, but 480 fits as well. The wheel is a little
  // ahead of the shorter step, then far ahead of it.
  for (TrackerHint hint : {TrackerHint{true, 240, 90}, TrackerHint{true, 480, 30}}) {
    MemoryCanvas canvas(same.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(same, 0, 800).view());
    check("step that could be another is not placed",
          tracker.addFrame(cropFrame(same, 160, 800).view(), hint).status != TrackStatus::Placed);
  }
}

// #3071: the frames of a loaded desktop came so far apart that the wheel step
// was called over. The page still moved, the hint said 0, and the frame was
// taken as still: the picture lost those rows.
void testStepAfterTheWheel() {
  const Buf page = rulerRows(2400);
  const TrackerHint over{true, 0, 4};
  // Where the page starts, how far it has come, and what is still to come. In
  // the last three a shorter wrong step is accepted as well; it agrees in only
  // a part of the picture.
  const int steps[][3] = {{0, 49, 80}, {161, 140, 80}, {46, 49, 240}, {690, 49, 240}, {897, 140, 240}, {943, 140, 240}};
  for (const auto& [start, moved, rest] : steps) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(page, start, 800).view());
    check("page is on its way", tracker.addFrame(cropFrame(page, start + moved, 800).view(), {true, moved, 20}).position == moved);
    check("step after the wheel placed",
          tracker.addFrame(cropFrame(page, start + moved + rest, 800).view(), over).position == moved + rest);
    check("page at rest adds nothing",
          tracker.addFrame(cropFrame(page, start + moved + rest, 800).view(), over).status == TrackStatus::NoMovement);
    const auto totals = tracker.finish();
    check("step after the wheel keeps every row",
          canvas.image(totals.top, totals.bottom) == cropFrame(page, start, 800 + moved + rest).px);
  }

  // Not once the page has been seen at rest, not after a frame that couldn't be
  // placed, not against a wheel that turned back, and not further than a wheel
  // step of auto-scroll goes (40% of the frame).
  const auto next = [&](const Buf* between, int step, TrackerHint hint) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(page, 0, 800).view());
    tracker.addFrame(cropFrame(page, 49, 800).view(), {true, 49, 20});
    if (between) tracker.addFrame(between->view(), over);
    return tracker.addFrame(cropFrame(page, 49 + step, 800).view(), hint).position;
  };
  const Buf rest = cropFrame(page, 49, 800), other = makePage(page.w, 800);
  check("moving page goes on", next(nullptr, 80, over) == 129);
  check("no step from rest without the wheel", next(&rest, 80, over) == 49);
  check("no step after a frame that was not placed", next(&other, 80, over) == 49);
  check("no step against the wheel", next(nullptr, 80, {true, -40, 4}) == 49);
  check("no jump past a wheel step", next(nullptr, 400, over) == 49);

  // A box in the page scrolls on by itself right after the page moved, with
  // the page above it, below it, or on both sides of it.
  struct Box { int left, right, top, bottom; };
  for (const Box& box : {Box{40, 1240, 340, 2400}, Box{40, 1240, 0, 700}, Box{320, 960, 0, 2400}}) {
    const auto shown = [&](int y, int scrolled) {
      Buf frame = cropFrame(page, y, 800);
      for (int r = std::max(0, box.top - y); r < std::min(800, box.bottom - y); ++r)
        std::memcpy(frame.px.data() + 4 * (r * frame.w + box.left),
                    page.px.data() + 4 * ((r + y + 600 + scrolled) * page.w + box.left), size_t(box.right - box.left) * 4);
      return frame;
    };
    for (int scrolled : {80, 160, 240}) {
      MemoryCanvas canvas(page.w);
      ScrollTracker tracker(canvas);
      tracker.addFrame(shown(0, 0).view());
      check("page moves with its box", tracker.addFrame(shown(140, 0).view(), {true, 140, 50}).position == 140);
      check("box that scrolls on is not the page", tracker.addFrame(shown(140, scrolled).view(), over).position == 140);
    }
  }

  // Rows that are the same again every 160 px, and a short step while something
  // changes in place. The longer step that fits by the repeat is never taken.
  Buf same = page;
  for (int y = 160; y < same.h; ++y)
    std::memcpy(same.px.data() + y * same.w * 4, same.px.data() + (y - 160) * same.w * 4, same.w * 4);
  const int places[][4] = {{600, 410, 2, 20}, {900, 700, 60, 24}, {40, 760, 48, 40}, {324, 0, 560, 40}, {700, 600, 300, 160}};
  for (const auto& [x, y, width, height] : places)
    for (int rest : {40, 80, 120}) {
      const auto shown = [&](int at, int value) {
        Buf frame = cropFrame(same, at, 800);
        for (int r = y; r < y + height; ++r) std::memset(frame.px.data() + 4 * (r * frame.w + x), value, size_t(width) * 4);
        return frame;
      };
      MemoryCanvas canvas(same.w);
      ScrollTracker tracker(canvas);
      tracker.addFrame(shown(0, 20).view());
      const long long before = tracker.addFrame(shown(49, 120).view(), {true, 49, 20}).position;
      const auto r = tracker.addFrame(shown(49 + rest, 230).view(), over);
      check("a change in place does not free a longer step",
            before == 49 && (r.position == 49 || r.position == 49 + rest));
    }
}

// #3063: the page moved exactly as far as the wheel asked, but the frame was
// taken as still. The search listed only a step a row beside the exact one, or
// a wrong step that agrees with the tiles that moved was picked over it.
void testExactStepAmongLookAlikes() {
  const Buf page = rulerRows(2400);
  // Where the page starts and how far it goes: three times the exact step isn't
  // listed, twice the wrong pick agrees in 0.90 of its own tiles, and once a
  // wrong shorter step is accepted as well.
  const int steps[][2] = {{100, 240}, {140, 240}, {100, 320}, {658, 160}, {980, 160}, {413, 240}};
  for (const auto& [start, step] : steps) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(page, start, 800).view());
    check("exact step placed",
          tracker.addFrame(cropFrame(page, start + step, 800).view(), {true, step, step * 3 / 8}).position == step);
    const auto totals = tracker.finish();
    check("exact step keeps every row", canvas.image(totals.top, totals.bottom) == cropFrame(page, start, 800 + step).px);
  }

  // The wheel moves only a box: the page above it, below it or on both sides
  // of it stands still.
  for (const auto& [left, right, top, bottom] :
       std::initializer_list<std::array<int, 4>>{{40, 1240, 340, 800}, {40, 1240, 0, 700}, {320, 960, 0, 800}})
    for (int step : {160, 240, 320}) {
      Buf before = cropFrame(page, 0, 800), after = before;
      for (int y = top; y < bottom; ++y)
        for (Buf* frame : {&before, &after})
          std::memcpy(frame->px.data() + 4 * (y * page.w + left),
                      page.px.data() + 4 * ((y + 600 + (frame == &after ? step : 0)) * page.w + left),
                      size_t(right - left) * 4);
      MemoryCanvas canvas(page.w);
      ScrollTracker tracker(canvas);
      tracker.addFrame(before.view());
      check("box moved by the wheel is not the page",
            tracker.addFrame(after.view(), {true, step, step * 3 / 8}).position == 0);
    }

  // A pane half as wide as the page, between plain margins. The look-up finds
  // its step too, and turns it down. Left in the list it was taken after all:
  // the search had picked a longer step because it was nearer to the estimate.
  const auto pane = [&](int scrolled) {
    Buf frame{page.w, 800, std::vector<uint8_t>(size_t(page.w) * 800 * 4, 240)};
    for (int y = 0; y < frame.h; ++y)
      for (int x = 0; x < 608; ++x) {
        const int row = 944 + (y + scrolled) / 32, dy = (y + scrolled) % 32, bar = (x - 16) / 77, tile = (x - 413) / 16;
        uint8_t* p = &frame.px[size_t(y * frame.w + 672 + x) * 4];
        std::memset(p, 246, 3);
        if (x >= 16 && bar < 5 && (x - 16) % 77 < 73 && dy >= 4 && dy < 28 && (row >> bar & 1)) std::memset(p, 25, 3);
        if (x >= 413 && tile < 2) {
          const int v = (row * 571 + tile * 941 + row * tile * 47) % 997 * 255 / 997;
          p[0] = 80, p[1] = uint8_t(255 - v), p[2] = uint8_t(v);
        }
      }
    return frame;
  };
  const Buf before = pane(0), after = pane(256);
  for (int estimate : {256, 281, 300}) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(before.view());
    check("step of a narrow pane is not the page's",
          tracker.addFrame(after.view(), {true, estimate, estimate * 3 / 8}).position == 0);
  }
}

// #2652: a repeating inner pane won at +426 or +393. Even a +400
// match in the voting area can duplicate a fixed mark in the margin.
void testPaneMargins() {
  const Buf rows = numberedRows(28, 1200);
  const auto trial = [&](int left, int width, int start, int markX, TrackerHint hint, bool moves, int markY = 100) {
    Buf page = rows;
    for (int y = 0; y < page.h; ++y) {
      auto* row = page.px.data() + y * page.w * 4;
      std::memset(row, 240, page.w * 4);
      std::memcpy(row + left * 4, rows.px.data() + (y * page.w + start) * 4, width * 4);
    }
    Buf a = cropFrame(page, 0, 800), b = cropFrame(page, 400, 800);
    if (markX >= 0)
      for (Buf* frame : {&a, &b}) std::memset(frame->px.data() + 4 * (markY * page.w + markX), 0, 32);
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(a.view());
    const auto result = tracker.addFrame(b.view(), hint);
    const auto totals = tracker.finish();
    if (moves)
      check("plain margins allow a proved jump", result.position == 400);
    else
      check("uncertain pane cannot prove the end", result.status == TrackStatus::NoMovement && result.hintsKept);
    check("pane capture keeps exact pixels", canvas.image(totals.top, totals.bottom) == (moves ? page.px : a.px));
  };
  for (TrackerHint hint : {TrackerHint{}, TrackerHint{true, 272, 143, 64, 5}}) {
    for (int start : {0, 128, 640}) {
      trial(320, 640, start, 0, hint, false);
      trial(320, 640, start, -1, hint, start == 640);
    }
    trial(48, 992, 0, -1, hint, true);
  }
  // The search doesn't list +400 here and picks +425 (#3063). The rows are
  // numbered, so the frame's first rows are found at +400 only. A fixed mark
  // in the margin shows that a pane moved and not the page.
  trial(48, 1088, 192, -1, {true, 272, 143, 64, 5}, true);
  for (int x : {16, 1240}) trial(48, 1088, 192, x, {true, 272, 143, 64, 5}, false);
  for (int x : {128, 316, 1104}) trial(320, 640, 640, x, {}, false);
  trial(320, 640, 640, 0, {}, false, 0);

  // A stationary scrollbar or header must allow the first move and
  // subsequent moves once the tracker has learned the pinned blocks.
  for (bool header : {false, true}) {
    MemoryCanvas canvas(rows.w);
    ScrollTracker tracker(canvas);
    for (int y = 0; y <= 400; y += 80) {
      Buf frame = cropFrame(rows, y, 800);
      for (int r = 0; r < frame.h; ++r) {
        auto* row = frame.px.data() + r * rows.w * 4;
        if (header) {
          for (int x : {0, 1232}) std::memset(row + x * 4, r < 40 ? 40 : 240, 48 * 4);
        } else {
          std::memset(row, r >= 100 && r < 180 ? 40 : 240, 16 * 4);
        }
      }
      const auto jump = tracker.addFrame(frame.view(), {true, 80, 40, 80, 1});
      check("fixed chrome permits a proved move", jump.position == y);
    }
    check("stationary chrome was pinned", tracker.finish().pinnedRegions > 0);
  }
}

// #2657: the panel stays put and a narrow stripe can redraw independently.
// Neither should let a look-alike row extend the image by an extra 15–23 px.
void testPanelOverlap() {
  const Buf rows = numberedRows(28, 1200);
  const auto trial = [&](int side, int width, int step, int stripe, bool hinted) {
    const int left = side + 8;
    MemoryCanvas canvas(rows.w);
    ScrollTracker tracker(canvas);
    const auto view = [&](int y) {
      Buf frame = cropFrame(rows, y, 800);
      for (int r = 0; r < frame.h; ++r) {
        auto* row = frame.px.data() + r * frame.w * 4;
        std::memmove(row + left * 4, row + (frame.w - width) * 4, width * 4);
        std::memset(row, 240, left * 4);
        std::memset(row + (left + width) * 4, 240, (frame.w - left - width) * 4);
        if (stripe ? r >= 100 && r < 180 : r % 27 >= 11) std::memset(row, 40, side * 4);
        if (y && stripe) std::memset(row + (left + width - 80) * 4, r % 6 < 3 ? 200 : 60, stripe * 4);
      }
      return frame;
    };
    const Buf first = view(0), second = view(step);
    tracker.addFrame(first.view());
    const TrackerHint hint{true, step, step / 2, 80, step / 80};
    const auto result = tracker.addFrame(second.view(), hinted ? hint : TrackerHint{});
    check("uncertain panel overlap keeps the previous position",
          result.status == TrackStatus::NoMovement && result.hintsKept && result.position == 0);
    const auto totals = tracker.finish();
    check("panel cannot add a false seam", canvas.image(totals.top, totals.bottom) == first.px);
  };
  for (bool hinted : {false, true}) {
    trial(144, 1088, 400, 0, hinted);
    trial(144, 992, 240, 16, hinted);
    trial(248, 992, 80, 4, hinted);
    trial(0, 992, 240, 16, hinted);
  }
}

// The plain gutter next to a stationary control is not enough to
// veto a move, even with a weak score or a thin tip on the control.
void testPaneGutters() {
  for (bool inset : {false, true}) {
    const Buf page = inset ? numberedRows(28, 880) : makePage(1280, 880);
    const int left = inset ? 56 : 488, width = inset ? 640 : 320;
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    for (int y : {0, 80}) {
      Buf frame = cropFrame(page, y, 800);
      for (int r = 0; r < frame.h; ++r) {
        auto* row = frame.px.data() + r * page.w * 4;
        std::memmove(row + left * 4, row + (page.w - width) * 4, width * 4);
        std::memset(row, 240, left * 4);
        std::memset(row + (left + width) * 4, 240, (page.w - left - width) * 4);
        if (inset) {
          if (r >= 100 && r < 180) std::memset(row + 16 * 4, 40, 40 * 4);
          if (r >= 136 && r < 144) std::memset(row + 8 * 4, 40, 8 * 4);
        } else {
          std::memset(row, r % 3 == 0 ? 240 : 40, (left - 8) * 4);
          // A strip in the page changed independently of the scroll.
          if (y) std::memset(row + (left + width - 80) * 4, r % 6 < 3 ? 200 : 60, 32 * 4);
        }
      }
      const auto jump = tracker.addFrame(frame.view(), {true, 80, 40, 80, 1});
      check("gutter beside fixed control permits scrolling", jump.position == y);
    }
  }
}

enum class Split { None, Whole, Partial, Reverse, Takeover };

void testSnapScroll(bool uncertainEnd, bool clamped = false, Split split = Split::None, bool periodic = false) {
  using namespace putgd::record;
  struct Page : RunInjector, RunFrames, RunClock, SessionCanvas {
    Buf page = numberedRows();
    MemoryCanvas canvas{page.w};
    int steps = 0, delivered = -1;
    int64_t time = 0, sentAt = 0;
    bool delayed = false, approaching = false;
    bool uncertain = false;
    bool periodic = false;
    int second = 0;
    int repeatStep = 0;
    Buf foreign;
    Split split = Split::None;
    int part = 0;
    int offset = 0;
    bool scroll(int n) override {
      ++steps;
      if (steps == 2) second = n;
      if (periodic && steps == 6) repeatStep = n;
      sentAt = time;
      offset = std::clamp(offset + 80 * n, 0, page.h - 800);
      return true;
    }
    bool movePointer(int, int) override {
      approaching = steps == 1;
      return true;
    }
    int64_t nowMs() override { return time; }
    void sleepMs(int ms) override { time += ms; }
    std::optional<RunFrame> nextFrame(int ms) override {
      time += ms;
      // A late frame during the second pointer approach starts the rest
      // timer before the wheel is sent. Its own frame arrives 120 ms
      // later, in the gap after 100 ms of quiet and before the next visit.
      if (delayed && steps == 1 && approaching) {
        approaching = false;
        offset += 80;
        return freshFrame(0);
      }
      if (delayed && steps == 2 && time - sentAt < 120) return {};
      if (split != Split::None && steps == 2) {
        if (part == 3) return {};
        ++part;
        if (part == 1) offset = 160;
        if (part == 2) offset = split == Split::Partial ? 213 : split == Split::Reverse ? 80 : 400;
        return freshFrame(0);
      }
      // The wheel paint arrives after the entire distance has been
      // attributed. No intermediate frame gives away the period.
      if (periodic && steps >= 2 && time - sentAt < 400) return {};
      // On the sixth send the whole view repeats. A foreign frame
      // consumes the hint before the real paint arrives.
      if (periodic && steps == 6 && foreign.px.empty()) {
        foreign = cropFrame(makePage(page.w, 4200), 3400, 800);
        return RunFrame{foreign.view(), time};
      }
      if ((!periodic && steps > 2) || steps == delivered) return {};
      delivered = steps;
      return freshFrame(0);
    }
    std::optional<RunFrame> freshFrame(int) override {
      auto* pixels = page.px.data() + 4 * page.w * offset;
      // The stream went quiet. Only the final fresh frame shows a
      // changed patch that cannot be placed against the last frame.
      if (uncertain && steps > 2) std::memset(pixels, 0, 4 * page.w * 160);
      return RunFrame{{pixels, page.w, 800, page.w * 4}, time};
    }
    void clear() override { canvas = MemoryCanvas(page.w); }
    long long top() const override { return canvas.top(); }
    long long bottom() const override { return canvas.bottom(); }
    bool readRow(long long y, uint8_t* p) const override { return canvas.readRow(y, p); }
    void writeSpan(long long y, int a, int b, const uint8_t* p) override { canvas.writeSpan(y, a, b, p); }
  } page;
  page.uncertain = uncertainEnd;
  page.split = split;
  if (periodic) {
    page.periodic = true;
    page.page = repeatedPage(320, 2640);
    page.canvas = MemoryCanvas(page.page.w);
    // A distinct lead-in lets the wheel learn 80 pixels per notch.
    const auto prefix = cropFrame(makePage(page.page.w, 2060), 1160, 900);
    std::copy(prefix.px.begin(), prefix.px.end(), page.page.px.begin());
  }
  if (split != Split::None) page.page = makePage(page.page.w, 1200);
  if (clamped) {
    page.delayed = true;
    page.page = numberedRows(70, 1200, 9);
    // The two leading strips leave the page at row 74 for the clamp.
    const auto strip = makePage(page.page.w, 160);
    std::copy(strip.px.begin(), strip.px.end(), page.page.px.begin());
  }
  std::atomic<bool> stop{false}, discard{false};
  SessionOptions opts;
  opts.autoScroll = true;
  opts.maxNotches = periodic || clamped || split != Split::None ? 4 : 1;
  opts.pointer = clamped;
  bool early = false, remainder = false, cleared = false;
  opts.paused = [&] { return split == Split::Takeover && page.part >= 1; };
  opts.onFrame = [&](const TrackResult& r, const TrackerHint& hint, int64_t) {
    if (page.part == 2) {
      const bool evidence = split == Split::Takeover ? !hint.known : hint.notchPixels == 80 && hint.sentNotches == 3;
      remainder = r.status == TrackStatus::Placed && r.position == page.offset && evidence;
    }
    if (page.part == 3) {
      cleared = hint.sentNotches == 0;
      stop = true;
    }
    if (clamped && page.steps == 2 && r.offset == 240)
      early = hint.notchPixels == 80 && hint.sentNotches == 4 && r.expected == 0;
  };
  opts.idleLimitMs = 10000;
  opts.onProgress = [&](const SessionProgress& p) {
    if (p.state == SessionState::Paused && p.pausedBy == HandBack::NoMovement) stop = true;
  };
  ScrollSession session(page, page, page, page, opts);
  const auto end = session.run(stop, discard);
  if (periodic) {
    check("one period is not sent as a single step", page.repeatStep == 1);
    check("late wheel paints preserve every period", end == SessionEnd::PageEnd && session.tracker().height() == page.page.h);
    return;
  }

  if (split != Split::None) {
    check("unique page retains four notches", page.second == 4);
    check("split step accounts only for observed notches", remainder && cleared && page.steps == 2);
    check("pointer takeover stops auto-scroll", (session.stats().handBacks != 0) == (split == Split::Takeover));
    return;
  }
  check("both snap steps placed", session.tracker().height() == page.page.h);
  if (clamped) check("frame in the step gap received the sent step", early);
  if (uncertainEnd) {
    check("unproved frame hands back the wheel", stop && end == SessionEnd::Finished && !session.stats().reachedEnd);
  } else {
    check("fresh still frame proves end", end == SessionEnd::PageEnd && session.stats().reachedEnd);
  }
}

// #3110: a busy desktop says late where the pointer is. That is no reason to
// stop, and the page's own times must not suffer from it.
void testLatePointerAnswers() {
  using namespace putgd::record;
  struct Page : RunFrames, RunClock, RunInjector, SessionCanvas {
    Buf page;
    MemoryCanvas canvas{560};
    int64_t time = 0, wheeled = 0, answerAt = -1;
    int from = 0, to = 0, respondMs = 0, animateMs = 0;
    std::atomic<bool> stop{false};
    std::shared_ptr<std::atomic<PointerCheck>> reply;
    int64_t nowMs() override { return time; }
    void sleepMs(int ms) override { time += ms; }
    bool movePointer(int, int) override { return true; }
    int offset() const {
      const double share = std::clamp((time - wheeled - respondMs) / double(animateMs), 0.0, 1.0);
      return from + int(std::lround((to - from) * share));
    }
    bool scroll(int n) override {
      from = offset();
      to = std::clamp(to + 100 * n, 0, page.h - 800);
      wheeled = time;
      return true;
    }
    RunFrame frame() { return {{page.px.data() + offset() * page.w * 4, page.w, 800, page.w * 4}, time}; }
    std::optional<RunFrame> nextFrame(int ms) override {
      // A frame every 40 ms, and the answer when it is due.
      const int64_t end = time + ms, paint = (time / 40 + 1) * 40;
      time = std::min(end, paint);
      if (reply && time >= answerAt) std::exchange(reply, nullptr)->store(PointerCheck::Clear);
      if (time < paint) return {};
      return frame();
    }
    std::optional<RunFrame> freshFrame(int) override { time += 20; return frame(); }
    void clear() override { canvas = MemoryCanvas(page.w); }
    long long top() const override { return canvas.top(); }
    long long bottom() const override { return canvas.bottom(); }
    bool readRow(long long y, uint8_t* p) const override { return canvas.readRow(y, p); }
    void writeSpan(long long y, int a, int b, const uint8_t* p) override { canvas.writeSpan(y, a, b, p); }
  };
  // answer: how long each check waits. Every third check is the one after the wheel.
  const auto run = [](const Buf& rows, int respondMs, int animateMs, const std::function<int(int)>& answer) {
    Page page;
    page.page = rows;
    page.respondMs = respondMs;
    page.animateMs = animateMs;
    std::atomic<bool> discard{false};
    SessionOptions opts;
    opts.autoScroll = opts.pointer = opts.blindVisits = true;
    opts.away = RunPoint{16, -34};
    HandBack reason = HandBack::None;
    opts.onProgress = [&](const SessionProgress& p) {
      if (p.pausedBy != HandBack::None) reason = p.pausedBy;
      if (p.pausedBy != HandBack::None || page.time > 120000) page.stop = true;
    };
    int checks = 0;
    opts.checkPointer = [&](std::shared_ptr<std::atomic<PointerCheck>> reply) {
      page.answerAt = page.time + answer(checks++);
      page.reply = std::move(reply);
    };
    ScrollSession session(page, page, page, page, opts);
    const auto end = session.run(page.stop, discard);
    check("a late answer does not stop auto-scroll", end == SessionEnd::PageEnd && session.stats().reachedEnd && reason == HandBack::None);
    check("a late answer loses no row", page.bottom() - page.top() == rows.h && page.canvas.image(page.top(), page.bottom()) == rows.px);
    return session.stats();
  };
  // The middle of the page comes again every `period` rows.
  const auto pageOf = [wide = rulerRows(2000)](int period) {
    Buf rows{560, wide.h, {}};
    for (int y = 0; y < rows.h; ++y) {
      const int from = period && y >= 400 && y < 1600 ? 400 + (y - 400) % period : y;
      const auto* row = wide.px.data() + from * wide.w * 4;
      rows.px.insert(rows.px.end(), row, row + rows.w * 4);
    }
    return rows;
  };
  check("an answer within 250 ms counts as the page's time, as before",
        run(pageOf(0), 0, 160, [](int) { return 250; }).maxResponseMs >= 250);
  const auto quick = run(pageOf(0), 400, 600, [](int) { return 250; });
  std::minstd_rand random(3110);
  for (int ms : {1900, 0}) {
    const auto late = run(pageOf(0), 400, 600, [&](int) { return ms ? ms : 100 + int(random() % 801); });
    check("a late answer takes no wheel step more", late.steps == quick.steps);
    check("a late answer is not the page's slowness", late.maxResponseMs <= quick.maxResponseMs + 40);
  }
  // Where rows repeat, the wheel's timing decides which step it was.
  run(pageOf(120), 0, 600, [](int n) { return n % 3 == 2 ? 400 : 0; });
  // Late after the first step only: that step has not shown how long one takes.
  for (int period : {120, 320})
    run(pageOf(period), 0, 600, [](int n) { return n == 2 ? 1900 : n % 3 == 2 ? 20 : 0; });
}

// #1554: a fresh cursor reply is required between approach and placement.
// The frame source advances a virtual clock while the request is outstanding.
void testWheelPointerCheck() {
  using namespace putgd::record;
  const auto clear = [](double x, double y) { return paintedPointerClear(x, y, 640, 480); };
  check("painted arrow overhangs the top or left", !clear(20, -33.5) && !clear(-25.5, 20));
  check("painted arrow clears the top or left", clear(20, -34) && clear(-26, 20));
  check("painted arrow needs room below and right", !clear(643, 20) && !clear(20, 483) &&
        clear(644, 20) && clear(20, 484));
  enum class Trial { Clear, LastClear, LastNudge, Nudge, Disconnect, Timeout, Stop, Cancel, Takeover, Restart,
                     BeforeWheel, AfterWheel, LostAtReturn, StopAtReturn, StopOnPage, StopOnWayUp, Reenter, CancelAtReturn, RestartAtReturn };
  for (auto trial : {Trial::Clear, Trial::LastClear, Trial::LastNudge, Trial::Nudge, Trial::Disconnect, Trial::Timeout,
                     Trial::Stop, Trial::Cancel, Trial::Takeover, Trial::Restart,
                     Trial::BeforeWheel, Trial::AfterWheel, Trial::LostAtReturn, Trial::StopAtReturn,
                     Trial::StopOnPage, Trial::StopOnWayUp, Trial::Reenter, Trial::CancelAtReturn, Trial::RestartAtReturn}) {
    struct Page : RunFrames, RunClock, RunInjector, SessionCanvas {
      Buf page = numberedRows();
      MemoryCanvas canvas{page.w};
      int64_t time = 0, asked = -1, wheeled = -1;
      int moves = 0, fresh = 0;
      std::atomic<bool> stop{false}, discard{false};
      bool paused = false, paintVisit = false;
      unsigned serial = 0;
      std::function<void()> tick;
      int64_t nowMs() override { return time; }
      void sleepMs(int ms) override { time += ms; }
      bool movePointer(int, int) override { ++moves; return true; }
      bool scroll(int) override { wheeled = time; return true; }
      // The stream repeats the pre-wheel picture. Only a fresh grab
      // taken for Done contains the last 80 rows.
      std::optional<RunFrame> freshFrame(int) override {
        ++fresh;
        if (wheeled < 0) return {};
        return RunFrame{{page.px.data() + 80 * page.w * 4, page.w, 800, page.w * 4}, time};
      }
      std::optional<RunFrame> nextFrame(int ms) override {
        time += ms;
        if (tick) tick();
        if (time > 6000) stop = true;
        // During the upward visit, use distinct pixels for every queued
        // frame, including the one that arrives after Stop.
        const int row = paintVisit && moves >= 2 ? 40 : 0;
        return RunFrame{{page.px.data() + row * page.w * 4, page.w, 800, page.w * 4}, time};
      }
      void clear() override { canvas = MemoryCanvas(page.w); }
      long long top() const override { return canvas.top(); }
      long long bottom() const override { return canvas.bottom(); }
      bool readRow(long long y, uint8_t* p) const override { return canvas.readRow(y, p); }
      void writeSpan(long long y, int a, int b, const uint8_t* p) override { canvas.writeSpan(y, a, b, p); }
    } page;
    SessionOptions opts;
    opts.pointer = opts.blindVisits = true;
    opts.away = RunPoint{16, -34};
    page.paintVisit = trial == Trial::StopOnWayUp;
    opts.fromTop = trial == Trial::Stop || page.paintVisit;
    opts.responseMs = 600;
    opts.request = [&] { return std::pair{page.serial, true}; };
    opts.paused = [&] { return page.paused; };
    HandBack reason = HandBack::None;
    opts.onProgress = [&](const SessionProgress& p) {
      if (p.pausedBy != HandBack::None) { reason = p.pausedBy; page.stop = true; }
    };
    int checks = 0;
    // The answer, Done, Cancel or the hand comes late in the wait (#3110).
    constexpr int at = 1500;
    const bool doneAtReturn = page.paintVisit || trial == Trial::StopAtReturn || trial == Trial::StopOnPage || trial == Trial::Reenter;
    int samples = 0;
    if (doneAtReturn) opts.pointerOffPage = [&] {
      ++samples;
      return !page.paintVisit && trial != Trial::StopOnPage && (trial != Trial::Reenter || samples == 1);
    };
    const bool afterWheel = trial == Trial::AfterWheel || trial == Trial::LostAtReturn ||
                            doneAtReturn || trial == Trial::CancelAtReturn ||
                            trial == Trial::RestartAtReturn;
    const bool late = afterWheel || trial == Trial::BeforeWheel;
    opts.checkPointer = [&](std::shared_ptr<std::atomic<PointerCheck>> reply) {
      ++checks;
      if (checks > 1) {
        check("check at wheel point before wheel and before return", page.moves == 3 && checks <= 3);
        check("only the return check follows a send", (page.wheeled >= 0) == (checks == 3));
        if (checks == 3) check("sample after delivery delay", page.time - page.wheeled >= opts.leaveDelayMs);
        if (!late || (checks == 2 && afterWheel)) {
          reply->store(PointerCheck::Clear);
          return;
        }
        // No surface event in the opening. The new observation is the
        // only one that sees the nudge. A previous Clear must not carry over.
        page.tick = [&, reply, since = page.time] {
          const auto elapsed = page.time - since;
          if (elapsed < at) return;
          if (doneAtReturn) page.stop = true;
          if (trial == Trial::CancelAtReturn) page.discard = true;
          if (trial == Trial::RestartAtReturn) {
            page.serial = 2;
            if (elapsed > at) page.stop = true;
          }
          if (trial == Trial::LostAtReturn) reply->store(PointerCheck::Unavailable);
          else if (trial == Trial::BeforeWheel || trial == Trial::AfterWheel) reply->store(PointerCheck::Moved);
          else reply->store(PointerCheck::Clear);
        };
        return;
      }
      check("one check per approach", page.asked < 0 && page.moves == 2);
      page.asked = page.time;
      if (late) {
        reply->store(PointerCheck::Clear);
        return;
      }
      page.tick = [&, reply] {
        // The 60 ms approach counts against the 600 ms page response
        // budget. Waiting for a reply must not consume any of the rest.
        if (page.wheeled >= 0 && page.time - page.wheeled >= 500) page.stop = true;
        const auto delay = page.time - page.asked;
        if (delay < at) return;
        if (trial == Trial::Cancel) page.discard = true;
        if (trial == Trial::Stop) page.stop = true;
        if (trial == Trial::Takeover) page.paused = true;
        if (trial == Trial::Disconnect || trial == Trial::Takeover || trial == Trial::Stop || trial == Trial::Cancel)
          reply->store(PointerCheck::Unavailable);
        if (delay == opts.pointerAnswerMs && trial == Trial::LastClear) reply->store(PointerCheck::Clear);
        if (delay == opts.pointerAnswerMs && trial == Trial::LastNudge) reply->store(PointerCheck::Moved);
        if (trial == Trial::Restart) {
          page.serial = 2;
          reply->store(PointerCheck::Clear);
          if (delay > at) page.stop = true;
        }
        if (trial == Trial::Nudge) reply->store(PointerCheck::Moved);
        if (trial == Trial::Clear) reply->store(PointerCheck::Clear);
      };
    };
    ScrollSession session(page, page, page, page, opts);
    const auto end = session.run(page.stop, page.discard);
    check("check after approach", page.asked >= 0);
    if (late) {
      check("no warp after a late interruption", page.moves == 3 && checks == (afterWheel ? 3 : 2));
      check("count only an already sent wheel", (page.wheeled >= 0) == afterWheel &&
            session.stats().steps == int(afterWheel) && session.stats().notches == (opts.fromTop ? opts.toTopNotches : int(afterWheel)));
      if (trial == Trial::BeforeWheel || trial == Trial::AfterWheel)
        check("late motion hands back", reason == HandBack::Pointer);
      if (trial == Trial::LostAtReturn) check("return needs a position", reason == HandBack::PointerUnavailable);
      if (trial == Trial::StopOnWayUp) {
        std::vector<uint8_t> row(page.page.w * 4);
        check("Done on the way up keeps the clean screen", samples == 1 && page.fresh == 0 &&
              session.stats().toTopSteps == 1 && page.readRow(page.top(), row.data()) &&
              std::equal(row.begin(), row.end(), page.page.px.begin()));
      }
      if (trial == Trial::StopAtReturn)
        check("Done during return keeps the final 80 rows", page.fresh == 1 && session.stats().rowsAtDone == 80 && session.tracker().height() == 880);
      if (trial == Trial::StopOnPage || trial == Trial::Reenter)
        check("exclude an obscured final grab", session.tracker().height() == 800 &&
              samples == (trial == Trial::Reenter ? 2 : 1));
      if (doneAtReturn || trial == Trial::CancelAtReturn || trial == Trial::RestartAtReturn)
        check("interrupting the return does not invent motion", session.stats().handBacks == 0 &&
              end == (trial == Trial::CancelAtReturn ? SessionEnd::Discarded : SessionEnd::Finished));
      continue;
    }
    if (trial == Trial::Clear || trial == Trial::LastClear) {
      check("wait for delayed clear", page.wheeled - page.asked == (trial == Trial::Clear ? at : 2000));
      check("rest, approach, placement, return and no early retry", checks == 3 && page.moves == 4 && page.time - page.wheeled >= 500);
    } else {
      check("no placement, wheel or return on uncertainty", page.moves == 2 && page.wheeled < 0);
    }
    if (trial == Trial::Nudge || trial == Trial::LastNudge || trial == Trial::Takeover) check("hand wins", reason == HandBack::Pointer);
    if (trial == Trial::Disconnect || trial == Trial::Timeout)
      check("no invented motion", reason == HandBack::PointerUnavailable &&
            page.time - page.asked >= (trial == Trial::Disconnect ? at : 2000) &&
            page.time - page.asked < (trial == Trial::Disconnect ? at : 2000) + 100);
    if (trial == Trial::Stop) check("Done still requests the final screen on the way up", page.fresh == 1);
    if (trial == Trial::Cancel || trial == Trial::Stop || trial == Trial::Restart)
      check("interruption is not a handback", session.stats().handBacks == 0);
    if (trial == Trial::Cancel || trial == Trial::Stop)
      check("interrupt pending check", end == (trial == Trial::Cancel ? SessionEnd::Discarded : SessionEnd::Finished)
            && page.time - page.asked < at + 100);
  }
}

// #2820: a page that redraws once per wheel step, where the desktop paints the
// pointer into the frames. The one frame of a step comes during the visit.
void testOneRedrawPerStep() {
  using namespace putgd::record;
  struct Page : RunFrames, RunClock, RunInjector, SessionCanvas {
    Buf page = makePage(1280, 2400), shot;
    MemoryCanvas canvas{page.w};
    int64_t time = 0, paintAt = 0, paintAgain = -1;
    int offset = 0, notch = 0, looks = 0, stopAt = 0;  // stopAt: Done comes during that look at the page's end
    bool redraws = true, caret = false;
    std::atomic<bool> stop{false};
    RunPoint pointer{16, -34};
    int64_t nowMs() override { return time; }
    void sleepMs(int ms) override { time += ms; }
    bool movePointer(int x, int y) override { pointer = {x, y}; return true; }
    bool scroll(int n) override {
      offset = std::clamp(offset + notch * n, 0, page.h - 800);
      if (redraws) paintAt = time + 30;
      if (caret) paintAgain = time + 300;
      return true;
    }
    RunFrame frame() {
      shot = cropFrame(page, offset, 800);
      if (!paintedPointerClear(pointer.x, pointer.y, page.w, 800))
        for (int y = std::max(0, pointer.y); y < std::min(800, pointer.y + 32); ++y)
          std::memset(shot.px.data() + (y * page.w + pointer.x) * 4, 0, 24 * 4);
      return {shot.view(), time};
    }
    std::optional<RunFrame> nextFrame(int ms) override {
      if (paintAt < 0 || paintAt > time + ms) { time += ms; return {}; }
      time = std::max(time, paintAt);
      paintAt = std::exchange(paintAgain, -1);
      return frame();
    }
    std::optional<RunFrame> freshFrame(int) override {
      ++looks;
      time += 20;
      if (offset == page.h - 800 && --stopAt == 0) stop = true;
      return frame();
    }
    void clear() override { canvas = MemoryCanvas(page.w); }
    long long top() const override { return canvas.top(); }
    long long bottom() const override { return canvas.bottom(); }
    bool readRow(long long y, uint8_t* p) const override { return canvas.readRow(y, p); }
    void writeSpan(long long y, int a, int b, const uint8_t* p) override { canvas.writeSpan(y, a, b, p); }
  };
  HandBack reason = HandBack::None;
  SessionStats stats;
  const auto run = [&](Page& page) {
    std::atomic<bool> discard{false};
    SessionOptions opts;
    opts.autoScroll = opts.pointer = opts.blindVisits = true;
    opts.away = page.pointer;
    reason = HandBack::None;
    opts.onProgress = [&](const SessionProgress& p) {
      if (p.pausedBy != HandBack::None) reason = p.pausedBy;
      if (p.pausedBy != HandBack::None || page.time > 60000) page.stop = true;
    };
    ScrollSession session(page, page, page, page, opts);
    const auto end = session.run(page.stop, discard);
    stats = session.stats();
    return end;
  };
  Page scrolls;
  scrolls.notch = 80;
  check("one redraw per step is followed to the end", run(scrolls) == SessionEnd::PageEnd && stats.reachedEnd && reason == HandBack::None);
  check("one redraw per step keeps every row and no pointer",
        scrolls.bottom() - scrolls.top() == scrolls.page.h && scrolls.canvas.image(scrolls.top(), scrolls.bottom()) == scrolls.page.px);
  check("a step found by a fresh look does not slow the next ones", stats.maxResponseMs < 300 && scrolls.time < 1000 * (stats.steps + 1));
  // The fifth look at the page's end is the last still step's; the sixth proves the end.
  Page done;
  done.page = makePage(1280, 1000);
  done.notch = 80;
  done.stopAt = 5;
  check("Done during the look at the end is Done", run(done) == SessionEnd::Finished);
  // Nothing scrolls under the wheel: given back as before, and as soon as
  // where no frame was dropped.
  Page hover, silent, caret;
  silent.redraws = false;
  caret.caret = true;
  check("nothing scrolls, one redraw a step", run(hover) == SessionEnd::Finished && reason == HandBack::NoMovement && stats.steps == 8);
  check("nothing scrolls, no redraw", run(silent) == SessionEnd::Finished && reason == HandBack::NoMovement && stats.steps == 8);
  check("a page that does not scroll is given back as soon", hover.time - silent.time <= 8 * 40);
  check("nothing scrolls, a caret blinks", run(caret) == SessionEnd::Finished && reason == HandBack::NoMovement && stats.steps == 8);
  check("a page seen after the visit gets no second look", caret.looks == silent.looks);
}

// #2717: Plasma Wayland watch-rest selection and short-hop fallback visits
// keep pointer motion below KWin's 100 logical px Shake Cursor floor while
// preserving short entryPoint visits, user takeover, non-KWin defaults, and
// #2719 Point-0 targeting.
void testKwinWatchRestAndFallbackVisits() {
  using namespace putgd::record;
  const WatchRect screen{0, 0, 1920, 1080};
  const WatchPoint padRest{104, 412};  // 16 px left of a rect at x=120..1740
  const WatchPoint entryHole{168, 412};
  const WatchPoint park0Hole{930, 412};
  const WatchPoint park1Hole{1538, 412};
  const WatchPoint park2Hole{930, 709};
  const WatchRect barCutout{600, 1010, 420, 48};
  const WatchRect padCutout{88, 396, 32, 32};
  const std::vector<WatchRect> cutouts{
      {164, 408, 8, 8}, {926, 408, 8, 8}, {1534, 408, 8, 8}, {926, 705, 8, 8},
      barCutout, padCutout,
  };

  // Short entryPoint hop stays on the outside pad/bar rest.
  check("short entryPoint hop keeps outside rest",
        !chooseWatchRest(entryHole, padRest, screen, cutouts).has_value());
  // Even a bar 30 px outside rect (30 + 48 = 78 px) stays on the bar.
  check("close bar entryPoint keeps bar rest",
        !chooseWatchRest(WatchPoint{500, 940}, WatchPoint{500, 1018}, screen, cutouts).has_value());
  // A bar 55 px outside rect (55 + 48 = 103 px >= 100) switches to watch rest.
  check("distant bar entryPoint uses watch rest",
        chooseWatchRest(WatchPoint{500, 900}, WatchPoint{500, 1003}, screen, cutouts).has_value());

  // Distant parkPoint(0/1/2) each pick a clear watch spot right beside their hole.
  for (const WatchPoint& hole : {park0Hole, park1Hole, park2Hole}) {
    const auto restSpot = chooseWatchRest(hole, padRest, screen, cutouts);
    check("distant parkPoint gets watch rest", restSpot.has_value());
    if (restSpot) {
      const double hop = std::hypot(restSpot->x - hole.x, restSpot->y - hole.y);
      check("watch rest stays well under 100 px", hop >= 20.0 && hop <= 36.0);
      for (const auto& c : cutouts) {
        const bool cleared = restSpot->x < c.x - kWatchRestClearancePx ||
                             restSpot->x >= c.x + c.w + kWatchRestClearancePx ||
                             restSpot->y < c.y - kWatchRestClearancePx ||
                             restSpot->y >= c.y + c.h + kWatchRestClearancePx;
        check("watch rest clears every cutout", cleared);
      }
    }
  }

  // When (-24, 0) is blocked by a cutout or screen edge, chooseWatchRest falls back cleanly.
  const std::vector<WatchRect> blockedLeft{
      {926, 408, 8, 8}, {880, 390, 46, 44},
  };
  const auto fallbackRight = chooseWatchRest(park0Hole, padRest, screen, blockedLeft);
  check("blocked left falls back to right offset",
        fallbackRight.has_value() && fallbackRight->x == park0Hole.x + 24 && fallbackRight->y == park0Hole.y);

  const std::vector<WatchRect> blockedBothX{
      {926, 408, 8, 8}, {880, 404, 100, 16},
  };
  const auto fallbackAbove = chooseWatchRest(park0Hole, padRest, screen, blockedBothX);
  check("blocked horizontally falls back vertically",
        fallbackAbove.has_value() && fallbackAbove->x == park0Hole.x && fallbackAbove->y == park0Hole.y - 24);

  const WatchRect tinyScreen{0, 0, 12, 12};
  check("tiny screen returns no watch rest",
        !chooseWatchRest(WatchPoint{6, 6}, WatchPoint{200, 6}, tinyScreen, {}).has_value());

  // Exact model of KWin's ShakeDetector (src/plugins/shakecursor/shakedetector.cpp):
  // prunes history older than 1000 ms, collapses monotonic segments, triggers when
  // bounding-box diagonal >= 100 logical px and pathLength / diagonal > 4.0.
  struct KwinShakeModel {
    struct Item { double x, y; int64_t t; };
    std::vector<Item> history;
    bool triggered = false;
    static bool sameSign(double a, double b) {
      return (a >= -1.0 && b >= -1.0) || (a <= 1.0 && b <= 1.0);
    }
    void move(double x, double y, int64_t t) {
      while (!history.empty() && t - history.front().t >= 1000) history.erase(history.begin());
      if (history.size() >= 2) {
        auto& last = history[history.size() - 1];
        const auto& prev = history[history.size() - 2];
        if (sameSign(last.x - prev.x, x - last.x) && sameSign(last.y - prev.y, y - last.y)) {
          last = {x, y, t};
          return;
        }
      }
      history.push_back({x, y, t});
      double left = history[0].x, right = history[0].x, top = history[0].y, bottom = history[0].y;
      double dist = 0;
      for (size_t i = 1; i < history.size(); ++i) {
        dist += std::hypot(history[i].x - history[i - 1].x, history[i].y - history[i - 1].y);
        left = std::min(left, history[i].x);
        right = std::max(right, history[i].x);
        top = std::min(top, history[i].y);
        bottom = std::max(bottom, history[i].y);
      }
      const double diag = std::hypot(right - left, bottom - top);
      if (diag >= 100.0 && dist / diag > 4.0) {
        triggered = true;
        history.clear();
      }
    }
  };

  enum class Mode { Unmitigated, PlasmaWatchRest, BarInside, Fractional125, Takeover, Point0Scrollable };
  for (Mode mode : {Mode::Unmitigated, Mode::PlasmaWatchRest, Mode::BarInside,
                    Mode::Fractional125, Mode::Takeover, Mode::Point0Scrollable}) {
    const double scale = mode == Mode::Fractional125 ? 1.25 : 1.0;
    const int logW = 1296, logH = 714;
    const int frameW = int(std::lround(logW * scale));
    const int frameH = int(std::lround(logH * scale));
    const int pageH = 3600;
    const int rectX = 120, rectY = 120;
    const WatchPoint initRest = mode == Mode::BarInside
        ? WatchPoint{double(rectX + logW - 180), double(rectY + logH - 30)}
        : WatchPoint{double(rectX - 16), double(rectY + logH / 3)};

    struct Sim : RunFrames, RunClock, RunInjector, SessionCanvas {
      Buf page;
      MemoryCanvas canvas;
      int w = 0, h = 0, offset = 0, lastX = 0, lastY = 0;
      int rectX = 0, rectY = 0;
      double sx = 1.0, sy = 1.0;
      int nonScrollableLeftPx = 260;
      int64_t time = 0;
      bool paused = false;
      int wheelSteps = 0, pauseAtStep = -1;
      std::vector<RunPoint> moves;
      std::vector<RunPoint> wheelAts;
      KwinShakeModel shake;
      Sim(int fw, int fh, int ph, int rx, int ry, double sxv, double syv, int leftRail)
          : page(makePage(fw, ph)), canvas(fw), w(fw), h(fh),
            rectX(rx), rectY(ry), sx(sxv), sy(syv), nonScrollableLeftPx(leftRail) {}
      int64_t nowMs() override { return time; }
      void sleepMs(int ms) override { time += ms; }
      bool movePointer(int x, int y) override {
        lastX = x;
        lastY = y;
        moves.push_back({x, y});
        shake.move(rectX + x / sx, rectY + y / sy, time);
        return true;
      }
      bool scroll(int notches) override {
        ++wheelSteps;
        wheelAts.push_back({lastX, lastY});
        if (lastX >= nonScrollableLeftPx) {
          offset = std::clamp(offset + notches * 120, 0, page.h - h);
        }
        if (pauseAtStep > 0 && wheelSteps >= pauseAtStep) paused = true;
        return true;
      }
      std::optional<RunFrame> nextFrame(int ms) override {
        time += ms;
        return RunFrame{{page.px.data() + size_t(offset) * size_t(w) * 4, w, h, w * 4}, time};
      }
      std::optional<RunFrame> freshFrame(int) override {
        return RunFrame{{page.px.data() + size_t(offset) * size_t(w) * 4, w, h, w * 4}, time};
      }
      void clear() override { canvas = MemoryCanvas(w); }
      long long top() const override { return canvas.top(); }
      long long bottom() const override { return canvas.bottom(); }
      bool readRow(long long y, uint8_t* p) const override { return canvas.readRow(y, p); }
      void writeSpan(long long y, int a, int b, const uint8_t* p) override { canvas.writeSpan(y, a, b, p); }
    } sim(frameW, frameH, pageH, rectX, rectY, double(frameW) / logW, double(frameH) / logH,
          mode == Mode::Point0Scrollable ? 0 : int(std::lround(260 * scale)));

    if (mode == Mode::Takeover) sim.pauseAtStep = 5;

    const auto toStream = [&](WatchPoint p) {
      return RunPoint{int(std::lround((p.x - rectX) * sim.sx)), int(std::lround((p.y - rectY) * sim.sy))};
    };
    const RunPoint awayStream = toStream(initRest);

    SessionOptions opts;
    opts.autoScroll = true;
    opts.pointer = true;
    opts.away = awayStream;
    opts.entryInset = std::max(24, int(std::lround(48 * sim.sy)));
    opts.settleMs = 60;
    opts.restQuietMs = 0;
    opts.stepGapMs = 20;
    opts.responseMs = 150;
    opts.paused = [&] { return sim.paused; };
    std::atomic<bool> stop{false}, discard{false};
    HandBack pausedBy = HandBack::None;
    opts.onProgress = [&](const SessionProgress& p) {
      if (p.pausedBy != HandBack::None) {
        pausedBy = p.pausedBy;
        stop = true;
      }
    };

    if (mode != Mode::Unmitigated) {
      // Wire the exact Plasma Wayland logical-hole -> watch-rest lookup.
      std::vector<WatchPoint> holes;
      if (mode != Mode::BarInside) {
        const RunPoint e = ScrollSession::entryPoint({int(initRest.x - rectX), int(initRest.y - rectY)}, 48, logW, logH);
        holes.push_back({double(rectX + e.x), double(rectY + e.y)});
      }
      for (int pos = 0; pos < 3; ++pos) {
        const RunPoint p = ScrollSession::parkPoint(pos, logW, logH);
        holes.push_back({double(rectX + p.x), double(rectY + p.y)});
      }
      std::vector<WatchRect> holeCutouts;
      for (const auto& h : holes) holeCutouts.push_back({int(std::floor(h.x - 4)), int(std::floor(h.y - 4)), 8, 8});
      struct Entry { WatchPoint hole; RunPoint rest; };
      std::vector<Entry> table;
      for (const auto& h : holes) {
        if (const auto spot = chooseWatchRest(h, initRest, screen, holeCutouts))
          table.push_back({h, toStream(*spot)});
      }
      opts.restForVisit = [table, rectX, rectY, sx = sim.sx, sy = sim.sy](RunPoint at) -> std::optional<RunPoint> {
        const double lx = rectX + at.x / sx, ly = rectY + at.y / sy;
        for (const auto& e : table)
          if (std::hypot(lx - e.hole.x, ly - e.hole.y) <= 4.0) return e.rest;
        return std::nullopt;
      };
    }

    ScrollSession session(sim, sim, sim, sim, opts);
    const auto end = session.run(stop, discard);

    if (mode == Mode::Unmitigated) {
      check("unmitigated long fallback reaches end", end == SessionEnd::PageEnd && sim.wheelSteps >= 10);
      check("unmitigated long fallback triggers KWin shake model", sim.shake.triggered);
    } else if (mode == Mode::Takeover) {
      const RunPoint park0 = ScrollSession::parkPoint(0, frameW, frameH);
      check("takeover pauses with HandBack::Pointer without moving pointer back",
            pausedBy == HandBack::Pointer && sim.wheelSteps == 5 && !sim.shake.triggered &&
                !sim.moves.empty() && sim.moves.back().x == park0.x && sim.moves.back().y == park0.y);
    } else if (mode == Mode::Point0Scrollable) {
      // Every scrolling step before the end-of-page centre verification stays on
      // entryPoint (x=48) and returns to the outside rest (awayStream).
      bool firstTenOnEntry = sim.wheelAts.size() >= 10;
      for (size_t i = 0; firstTenOnEntry && i < 10; ++i) {
        if (sim.wheelAts[i].x != 48) firstTenOnEntry = false;
      }
      // Initial move is to awayStream, then each visit does beside -> at -> return.
      bool firstTenRestOutside = sim.moves.size() >= 1 + 10 * 3;
      for (size_t i = 0; firstTenRestOutside && i < 10; ++i) {
        const RunPoint ret = sim.moves[1 + i * 3 + 2];
        if (ret.x != awayStream.x || ret.y != awayStream.y) firstTenRestOutside = false;
      }
      check("#2719-style Point-0-scrollable stays on entryPoint and outside rest",
            end == SessionEnd::PageEnd && !sim.shake.triggered && firstTenOnEntry && firstTenRestOutside);
    } else {
      check("Plasma watch-rest fallback reaches PageEnd without triggering KWin shake",
            end == SessionEnd::PageEnd && session.tracker().height() == pageH && !sim.shake.triggered);
      // Confirm post-escalation visits stayed near parkPoint(0), never bouncing back to awayStream.
      const RunPoint park0 = ScrollSession::parkPoint(0, frameW, frameH);
      check("watch-rest fallback moved wheel to parkPoint(0) and rested nearby",
            !sim.wheelAts.empty() && sim.wheelAts.back().x == park0.x &&
                std::hypot((sim.moves.back().x - park0.x) / sim.sx, (sim.moves.back().y - park0.y) / sim.sy) <= 36.0);
    }
  }
}

// Draw sparse 5x7-like glyph strokes (thin horizontal/vertical strokes with
// character spacing) so text-column texture density matches real UI fonts
// rather than dense pixel noise.
void drawSparseText(uint8_t* dst, int w, int ry, int yTop, int xStart, int xEnd, uint32_t seed,
                    uint8_t b, uint8_t g, uint8_t r) {
  const int ly = ry - yTop;
  if (ly < 0 || ly >= 7) return;
  for (int x = xStart; x < std::min(w, xEnd); ++x) {
    const int ch = (x - xStart) / 8;
    const int lx = (x - xStart) % 8;
    if (lx >= 5) continue;  // 3 px character gap
    const uint32_t h = seed ^ (uint32_t(ch) * 2246822519u);
    if ((h & 3u) == 0) continue;  // word space
    const bool stroke = (ly == 1 || ly == 5) ? (((h >> (lx + 3)) & 1u) != 0)
                                             : (lx == 1 && ((h >> (ly + 10)) & 1u));
    if (stroke) {
      dst[4 * x + 0] = b;
      dst[4 * x + 1] = g;
      dst[4 * x + 2] = r;
    }
  }
}

// Lines of sparse text over [x0, x1), one every `pitch` rows, none in rows blank0 to blank1.
void drawLines(Buf& page, int x0, int x1, int y0, int y1, int pitch, int blank0, int blank1, uint32_t seed) {
  for (int y = y0; y < y1; ++y) {
    const int line = (y - y0) / pitch, ly = (y - y0) % pitch;
    if (ly >= 14 || (y >= blank0 && y < blank1)) continue;
    drawSparseText(&page.px[size_t(y) * size_t(page.w) * 4], page.w, ly / 2, 0, x0, x1,
                   seed ^ (uint32_t(line + 1) * 2654435761u), 40, 30, 20);
  }
}

// An article between two side bars, all of them under a header (#2819, MDN):
// above row 90 everything moves with the page, then the header and the bars
// have reached their place and only the article goes on. In the frame between
// they move by less than the article, over more of the height, because the
// article shows little below its first lines.
void testBarsReachTheirPlace() {
  constexpr int w = 1500, h = 860, stick = 90, left = 338, right = 1140;
  Buf page{w, 2400, std::vector<uint8_t>(size_t(w) * 2400 * 4, 255)};
  drawLines(page, 60, 460, 40, 80, 26, 0, 0, 7u);             // a line above the header
  drawLines(page, 60, 1130, 98, 124, 26, 0, 0, 5u);           // the header
  drawLines(page, 60, 220, 135, 2400, 40, 0, 0, 11u);         // left bar
  drawLines(page, 1190, 1310, 135, 520, 32, 0, 0, 13u);       // right bar
  drawLines(page, 370, 820, 140, 2400, 26, 480, 890, 17u);    // the article's left part
  drawLines(page, 820, 1130, 270, 2400, 26, 410, 1000, 19u);  // and its right part
  const auto frame = [&](int y) {
    Buf f = cropFrame(page, y, h);
    if (y <= stick) return f;
    for (int r = 0; r < h; ++r) {
      uint8_t* dst = &f.px[size_t(r) * w * 4];
      const uint8_t* fixed = &page.px[size_t(stick + r) * w * 4];
      std::memcpy(dst, fixed, size_t(r < 40 ? w : left) * 4);
      std::memcpy(dst + right * 4, fixed + right * 4, size_t(w - right) * 4);
    }
    return f;
  };
  // Where the page stood in frames of real captures: after a fast step, after
  // a slow one whose pace the bars' shorter step happens to keep, and in one
  // where the bars stop almost at once.
  const std::vector<std::vector<int>> captures = {
      {0, 28, 75, 102, 111, 124, 135, 138, 151, 174, 201, 230, 268},
      {0, 13, 45, 60, 72, 96, 113, 129, 137, 139, 145, 153, 180, 214},
      {0, 14, 40, 70, 98, 138, 159, 192, 217, 243, 274},
      {0, 19, 76, 102, 120, 134, 146, 171, 195, 224, 250}};
  for (const std::vector<int>& at : captures) {
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    int followed = 0;
    for (size_t i = 0; i < at.size(); ++i)
      followed += tracker.addFrame(frame(at[i]).view(), {}, long(i) * 27).position == at[i];
    check("the page is followed while its header and side bars reach their place", followed == int(at.size()));
    check("nothing is missing from it", tracker.finish().bottom == at.back() + h);
  }
}

// A box as wide as the article scrolls on by itself while the page moves the
// same way: the page shows above it, and below it where it ends inside the
// frame, so the page is followed.
void testBoxScrollsOnInAMovingPage(int top) {
  constexpr int w = 1200, h = 720, boxH = 420, left = 100, right = 1100;
  Buf page{w, 2000, std::vector<uint8_t>(size_t(w) * 2000 * 4, 255)};
  drawLines(page, left, right, 20, 2000, 26, 0, 0, 23u);
  Buf inside{w, 2400, std::vector<uint8_t>(size_t(w) * 2400 * 4, 244)};
  drawLines(inside, left + 8, right - 8, 0, 2400, 26, 0, 0, 29u);
  MemoryCanvas canvas(w);
  ScrollTracker tracker(canvas);
  int y = 0, scrolled = 0, followed = 0, frames = 0;
  for (int i = 0; i < 5; ++i) {
    if (i) y += 20, scrolled += i >= 4 ? 14 : 0;
    Buf f = cropFrame(page, y, h);
    for (int r = 0; r < std::min(boxH, h - top + y); ++r)
      std::memcpy(&f.px[(size_t(top - y + r) * w + left) * 4], &inside.px[(size_t(scrolled + r) * w + left) * 4],
                  size_t(right - left) * 4);
    followed += tracker.addFrame(f.view(), {}, long(i) * 27).position == y;
    ++frames;
  }
  check("a box that scrolls on inside a moving page is not taken for the page", followed == frames);
}

// Wide alternating-stripe pages (#2705 Qt ruler 992x590, #2704 Chromium dark
// log 1224x771): >50% of the width is empty horizontal bands whose vertical
// contrast exceeds bandTexture and cellTexture. At an out-of-phase shift, the
// inclusion mask can hide the disagreeing side of every stripe boundary while
// aligning the agreeing side with a flat stripe interior; checking masked-out
// vertical neighbours on one-sided textured lanes stops those bands from
// outvoting true text/barcode columns, and clamping column share keeps narrow
// overlaps from exceeding 1.0.
Buf makeStripedPage(int w, int pageH, int rowH, uint8_t b0, uint8_t g0, uint8_t r0, uint8_t b1, uint8_t g1, uint8_t r1,
                    int barcodeX, int barcodeBits, int textStart, int textEnd, bool topRule, bool rightSwatch,
                    bool darkHighBitBarcode = false) {
  Buf page{w, pageH, std::vector<uint8_t>(size_t(w) * size_t(pageH) * 4, 255)};
  const bool dark = int(r0) + 2 * int(g0) + int(b0) < 512;
  const uint8_t inkB = dark ? 226 : 36, inkG = dark ? 216 : 32, inkR = dark ? 204 : 28;
  const uint8_t barB = dark ? 210 : 28, barG = dark ? 196 : 28, barR = dark ? 182 : 28;
  for (int y = 0; y < pageH; ++y) {
    const int rowIdx = y / rowH;
    const int ry = y % rowH;
    const bool odd = (rowIdx & 1) != 0;
    const uint8_t bgB = odd ? b1 : b0;
    const uint8_t bgG = odd ? g1 : g0;
    const uint8_t bgR = odd ? r1 : r0;
    uint8_t* dst = page.px.data() + size_t(y) * size_t(w) * 4;
    for (int x = 0; x < w; ++x) {
      dst[4 * x + 0] = bgB;
      dst[4 * x + 1] = bgG;
      dst[4 * x + 2] = bgR;
      dst[4 * x + 3] = 255;
    }
    // Optional 2 px top rule on the left barcode/index header (#2705 native.py).
    if (topRule && ry < 2) {
      for (int x = 0; x < std::min(w, 100); ++x) {
        dst[4 * x + 0] = 51;   // #cc2233
        dst[4 * x + 1] = 34;
        dst[4 * x + 2] = 204;
      }
    }
    // Unique binary row barcode.
    if (ry >= 4 && ry < rowH - 4) {
      if (darkHighBitBarcode) {
        // #2704 fixture.html: 18-bit barcode (65536 + rowIdx), 8 px per bit (#fff/#000).
        const uint32_t code = 65536u + uint32_t(rowIdx);
        for (int bit = 0; bit < barcodeBits; ++bit) {
          const uint8_t v = ((code >> bit) & 1u) ? 255 : 0;
          const int x0 = barcodeX + bit * 8;
          for (int x = x0; x < std::min(w, x0 + 8); ++x) {
            dst[4 * x + 0] = v;
            dst[4 * x + 1] = v;
            dst[4 * x + 2] = v;
          }
        }
      } else if (ry >= 6 && ry < rowH - 6) {
        const uint32_t code = uint32_t(rowIdx + 1) ^ 0x5Au;
        for (int bit = 0; bit < barcodeBits; ++bit) {
          if (!((code >> bit) & 1u)) continue;
          const int x0 = barcodeX + bit * 8;
          for (int x = x0; x < std::min(w, x0 + 6); ++x) {
            dst[4 * x + 0] = barB;
            dst[4 * x + 1] = barG;
            dst[4 * x + 2] = barR;
          }
        }
      }
    }
    // Sparse left-column text strokes, leaving the right half open alternating stripes.
    drawSparseText(dst, w, ry, 15, textStart, textEnd, uint32_t(rowIdx + 1) * 2654435761u, inkB, inkG, inkR);
    // Optional narrow right-edge colour swatch (#2705 native.py).
    if (rightSwatch && ry >= 8 && ry < rowH - 8 && w >= 60) {
      const uint32_t sw = uint32_t(rowIdx + 1) * 1664525u + 1013904223u;
      const uint8_t sb = uint8_t(60 + ((sw >> 8) & 127));
      const uint8_t sg = uint8_t(60 + ((sw >> 16) & 127));
      const uint8_t sr = uint8_t(60 + ((sw >> 24) & 127));
      for (int x = w - 50; x < w - 16; ++x) {
        dst[4 * x + 0] = sb;
        dst[4 * x + 1] = sg;
        dst[4 * x + 2] = sr;
      }
    }
  }
  return page;
}

// A fractional-scale frame is either refused or placed on its true row. The
// tracker compares whole-pixel offsets, so GTK 4 at 125% can lose a real
// overlap (#2708 stays open for that); what it must never do is place one
// somewhere else.
void checkRefusedOrExact(const char* name, const TrackResult& r, double truth) {
  const bool placed = r.status == TrackStatus::Placed;
  const bool exact = placed && std::abs(double(r.position) - truth) <= 1.0;
  if (placed && !exact)
    std::fprintf(stderr, "%s: placed at %lld, true row %.2f (offset=%d confidence=%.3f)\n", name, r.position, truth,
                 r.offset, r.confidence);
  check(name, !placed || exact);
}

// #3152: a video plays above the page's end while the page goes on by a few
// pixels, or by most of the frame. The video disagrees at the page's own step
// and is hardly in the overlap further away, so a frame was placed hundreds of
// rows from its place, and the image went on from there.
void testVideoBesideLookAlikes() {
  constexpr int h = 720, wide = 432, tall = 240, left = 820;
  const Buf page = numberedRows(0, 33 * 40);
  const auto shown = [&](int at, int rows, int picture) {
    Buf f = cropFrame(page, at, h);
    const int top = rows * 40 - 40 - tall - at;
    for (int y = std::max(0, -top); y < tall && top + y < h; ++y)
      for (int x = 0; x < wide; ++x)
        for (int c = 0; c < 3; ++c)  // soft colours that drift
          f.px[size_t((top + y) * f.w + left + x) * 4 + c] =
              uint8_t(128 + 110 * std::sin(x * 0.045 + picture * (0.5 + 0.2 * c)) * std::cos(y * 0.06 - picture * 0.3 + c));
    return f;
  };
  const struct {
    const char* name;
    int rows, from, to;
    TrackerHint hint;
  } steps[] = {
      {"4 px down", 22, 156, 160, {true, 15, 19}},
      {"10 px down", 23, 190, 200, {true, 34, 38}},
      {"402 px down", 26, 70, 472, {true, 402, 144}},
      {"301 px up", 20, 311, 10, {true, -301, 109}},
  };
  for (const auto& step : steps) {
    int off = 0, missed = 0;
    for (int picture = 0; picture < 30; picture += 2) {
      MemoryCanvas canvas(page.w);
      ScrollTracker tracker(canvas);
      tracker.addFrame(shown(step.from, step.rows, picture).view(), {}, 0);
      const auto r = tracker.addFrame(shown(step.to, step.rows, picture + 3).view(), step.hint, 120);
      off += r.status == TrackStatus::Placed && r.position != step.to - step.from;
      missed += r.status != TrackStatus::Placed;
    }
    if (off || missed) std::fprintf(stderr, "beside a video, %s: %d misplaced, %d not placed of 15\n", step.name, off, missed);
    check("a look-alike never beats the page's step beside a video", off == 0);
    // A picture that hides too much of a step is waited out, but most are placed.
    check("the page's step beside a video is placed", missed <= 3);
  }
}

void testInsufficientOverlapAndFractionalGuards() {
  // GTK 4 at 125% moves 85.67 logical px per wheel notch: 107.0875 stream
  // pixels. The 100% integer-step control must stay placed; every fractional
  // frame below may be refused, but a placement must land on its true row.
  const Buf ruler = makeStripedPage(1875, 2600, 50, 255, 255, 255, 251, 243, 238,
                                   10, 11, 138, 325, true, true);
  const auto run = [&](double step, TrackerHint hint) {
    MemoryCanvas canvas(ruler.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrameFractional(ruler, 0.0, 1010).view(), {}, 0);
    return tracker.addFrame(cropFrameFractional(ruler, step, 1010).view(), hint, 40);
  };
  const TrackResult whole = run(86.0, {true, 86, 12, 86, 1});
  check("#2708 100% integer-step ruler control stays placed",
        whole.status == TrackStatus::Placed && whole.position == 86);
  checkRefusedOrExact("#2708 hinted fractional ruler step is refused or exact", run(107.0875, {true, 107, 12, 107, 1}),
                      107.0875);
  checkRefusedOrExact("#2708 unhinted fractional ruler step is refused or exact", run(107.0875, {}), 107.0875);

  const Buf liveLikePage = makeStripedPage(1875, 1200, 50, 48, 36, 33, 69, 51, 48,
                                           10, 18, 337, 1000, false, false, true);
  MemoryCanvas rerasterizedCanvas(liveLikePage.w);
  ScrollTracker rerasterizedTracker(rerasterizedCanvas);
  rerasterizedTracker.addFrame(cropFrameFractional(liveLikePage, 0.0, 1010).view(), {}, 0);
  checkRefusedOrExact("#2708 live-like rerasterized fractional step is refused or exact",
                      rerasterizedTracker.addFrame(
                          rerasterizeGtkFractional(cropFrameFractional(liveLikePage, 107.0875, 1010)).view(),
                          {true, 107, 12, 107, 1}, 40),
                      107.0875);

  // A whole fractional sequence: forward, still, reverse, forward again, a
  // foreign frame and a way back. Each placed frame lands on its true row.
  MemoryCanvas sequenceCanvas(ruler.w);
  ScrollTracker sequenceTracker(sequenceCanvas);
  sequenceTracker.addFrame(cropFrameFractional(ruler, 0.0, 1010).view(), {}, 0);
  struct Step { double y; TrackerHint hint; };
  const Step steps[] = {{107.0875, {true, 107, 12, 107, 1}}, {214.175, {}}, {214.175, {}},
                        {107.0875, {true, -107, 12, 107, 1}}, {214.175, {true, 107, 12, 107, 1}},
                        {321.2625, {true, 107, 12, 107, 1}}, {642.525, {true, 321, 40, 107, 3}}};
  long long at = 0;
  for (const Step& s : steps)
    checkRefusedOrExact("#2708 fractional ruler sequence frame is refused or exact",
                        sequenceTracker.addFrame(cropFrameFractional(ruler, s.y, 1010).view(), s.hint, at += 40), s.y);
  Buf foreign{ruler.w, 1010, std::vector<uint8_t>(size_t(ruler.w) * 1010 * 4)};
  for (int y = 0; y < foreign.h; ++y) {
    uint8_t* row = foreign.px.data() + size_t(y) * size_t(foreign.w) * 4;
    for (int x = 0; x < foreign.w; ++x) {
      const uint32_t v = uint32_t(x) * 2654435761u ^ uint32_t(y) * 2246822519u;
      row[4 * x + 0] = uint8_t(v);
      row[4 * x + 1] = uint8_t(v >> 9);
      row[4 * x + 2] = uint8_t(v >> 17);
      row[4 * x + 3] = 255;
    }
  }
  check("#2708 foreign frame is refused without silent placement",
        sequenceTracker.addFrame(foreign.view(), {}, at += 40).status == TrackStatus::Skipped);
  checkRefusedOrExact("#2708 fractional ruler after a foreign frame is refused or exact",
                      sequenceTracker.addFrame(cropFrameFractional(ruler, 107.0875, 1010).view(),
                                               {true, -535, 60, 107, -5}, at += 40),
                      107.0875);

  // Stationary chrome above and below a fractional ruler.
  const auto withChrome = [&](double y0) {
    Buf frame = cropFrameFractional(ruler, y0, 1010);
    for (int y = 0; y < frame.h; ++y) {
      if (y >= 64 && y < frame.h - 64) continue;
      uint8_t* row = frame.px.data() + size_t(y) * size_t(frame.w) * 4;
      for (int x = 0; x < frame.w; ++x) {
        const bool mark = (x / 19 + y / 7) % 5 == 0;
        row[4 * x + 0] = mark ? 44 : 232;
        row[4 * x + 1] = mark ? 58 : 236;
        row[4 * x + 2] = mark ? 72 : 240;
        row[4 * x + 3] = 255;
      }
    }
    return frame;
  };
  MemoryCanvas chromeCanvas(ruler.w);
  ScrollTracker chromeTracker(chromeCanvas);
  chromeTracker.addFrame(withChrome(0.0).view(), {}, 0);
  checkRefusedOrExact("#2708 fractional ruler under chrome is refused or exact",
                      chromeTracker.addFrame(withChrome(107.0875).view(), {true, 107, 12, 107, 1}, 40), 107.0875);
  const TrackResult chromeStill = chromeTracker.addFrame(withChrome(107.0875).view(), {}, 80);
  check("#2708 stationary chrome frame does not invent motion", chromeStill.offset == 0);
  // The frame above came without a step and looks at rest on the first one, but
  // for most of its rows. Taken for that, it became the frame this one is
  // compared with, and this one was placed at row 57 (#3474).
  checkRefusedOrExact("#2708 next fractional ruler step under chrome is refused or exact",
                      chromeTracker.addFrame(withChrome(214.175).view(), {true, 107, 12, 107, 1}, 120), 214.175);

  // An inner scrolling pane or a video-like repaint is not page motion.
  const Buf baseFrame = cropFrameFractional(ruler, 0.0, 1010);
  const Buf movedFrame = cropFrameFractional(ruler, 107.0875, 1010);
  Buf paneFrame = baseFrame;
  for (int y = 0; y < paneFrame.h; ++y)
    std::memcpy(paneFrame.px.data() + (size_t(y) * paneFrame.w + 360) * 4,
                movedFrame.px.data() + (size_t(y) * movedFrame.w + 360) * 4,
                size_t(720) * 4);
  MemoryCanvas paneCanvas(ruler.w);
  ScrollTracker paneTracker(paneCanvas);
  paneTracker.addFrame(baseFrame.view(), {}, 0);
  const TrackResult pane = paneTracker.addFrame(paneFrame.view(), {true, 107, 12, 107, 1}, 40);
  check("#2708 an inner scrolling pane does not move the page",
        pane.status != TrackStatus::Placed || pane.position == 0);
  Buf videoFrame = baseFrame;
  for (int y = 180; y < 820; ++y) {
    uint8_t* row = videoFrame.px.data() + size_t(y) * videoFrame.w * 4;
    for (int x = 420; x < 1450; ++x) {
      const uint32_t v = uint32_t(x) * 2654435761u ^ uint32_t(y) * 2246822519u ^ 0x2708u;
      row[4 * x + 0] = uint8_t(v);
      row[4 * x + 1] = uint8_t(v >> 8);
      row[4 * x + 2] = uint8_t(v >> 16);
    }
  }
  MemoryCanvas videoCanvas(ruler.w);
  ScrollTracker videoTracker(videoCanvas);
  videoTracker.addFrame(baseFrame.view(), {}, 0);
  const TrackResult video = videoTracker.addFrame(videoFrame.view(), {true, 107, 12, 107, 1}, 40);
  check("#2708 a video-like repaint does not move the page",
        video.status != TrackStatus::Placed || video.position == 0);

  // The consolidated #2720 control is not permission to guess. A 498 px GTK
  // notch in a 668 px strict ROI leaves only three sparse ruler rows in common;
  // with fewer than 16 informative rows the safe result remains an explicit
  // skip/lost path, never a fabricated placement.
  Buf sparse = makeStripedPage(908, 4000, 166, 255, 255, 255, 251, 243, 238,
                              8, 8, 110, 230, false, false);
  MemoryCanvas sparseCanvas(sparse.w);
  ScrollTracker sparseTracker(sparseCanvas);
  sparseTracker.addFrame(cropFrame(sparse, 0, 668).view(), {}, 0);
  const TrackResult insufficient = sparseTracker.addFrame(cropFrame(sparse, 498, 668).view(),
                                                          {true, 498, 42, 498, 1}, 40);
  if (insufficient.status != TrackStatus::Skipped)
    std::fprintf(stderr, "#2708 insufficient: status=%s reason=%s offset=%d position=%lld confidence=%.3f\n",
                 toString(insufficient.status), toString(insufficient.reason), insufficient.offset,
                 insufficient.position, insufficient.confidence);
  check("#2708 498 px insufficient-overlap control skips explicitly without growing the image",
        insufficient.status == TrackStatus::Skipped && insufficient.reason == SkipReason::NoMatch &&
            sparseTracker.height() == 668);
  const TrackResult stillInsufficient = sparseTracker.addFrame(cropFrame(sparse, 996, 668).view(),
                                                               {true, 498, 42, 498, 1}, 80);
  if (stillInsufficient.status == TrackStatus::Placed)
    std::fprintf(stderr,
                 "#2708 insufficient recovery: status=%s reason=%s offset=%d position=%lld confidence=%.3f recovered=%d\n",
                 toString(stillInsufficient.status), toString(stillInsufficient.reason),
                 stillInsufficient.offset, stillInsufficient.position, stillInsufficient.confidence,
                 int(stillInsufficient.recovered));
  check("#2708 insufficient-overlap recovery cannot place a later stripe alias silently",
        stillInsufficient.status != TrackStatus::Placed && sparseTracker.height() == 668);
  for (int step = 3; step <= 5; ++step) {
    const TrackResult later = sparseTracker.addFrame(cropFrame(sparse, step * 498, 668).view(),
                                                     {true, 498, 42, 498, 1}, step * 40);
    if (later.status == TrackStatus::Placed)
      std::fprintf(stderr,
                   "#2708 insufficient step %d: reason=%s offset=%d position=%lld confidence=%.3f recovered=%d\n",
                   step, toString(later.reason), later.offset, later.position, later.confidence,
                   int(later.recovered));
    check("#2708 repeated insufficient-overlap frames never anchor a stripe alias",
          later.status != TrackStatus::Placed && sparseTracker.height() == 668);
  }

  // Smooth scrolling lags the hint: the first frame of a 3-notch eased step
  // has moved 176 of 360 px. Leaving more than half a 600 px frame in common
  // and agreeing in every cell, it stays placed on a 50 px ruler (#2708).
  {
    MemoryCanvas canvas(ruler.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(ruler, 0, 600).view(), {}, 0);
    const TrackResult eased = tracker.addFrame(cropFrame(ruler, 176, 600).view(), {true, 360, 129, 120, 3}, 40);
    check("#2708 eased first frame behind a large hint stays placed",
          eased.status == TrackStatus::Placed && eased.position == 176);
  }

  // A strong full-frame match can legitimately run ahead of an imprecise hint.
  // A 10-row look-alike sits near the hint; the #2720 refusals must not
  // suppress the edge-confirmed real +400 match.
  {
    constexpr int w = 908, viewH = 590;
    Buf ahead = makePage(w, 1500);
    for (int y = 0; y < 10; ++y)
      std::memcpy(ahead.px.data() + size_t(500 + y) * w * 4,
                  ahead.px.data() + size_t(420 + y) * w * 4, size_t(w) * 4);
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(ahead, 0, viewH).view(), {}, 0);
    const TrackResult result = tracker.addFrame(cropFrame(ahead, 400, viewH).view(),
                                                {true, 320, 30, 320, 1}, 40);
    check("#2708 confirmed large step ahead of a sparse near-hint match stays placed",
          result.status == TrackStatus::Placed && result.position == 400);
  }

  // The last-lines fallback remains distinct from insufficient overlap: one
  // confirmed 12-row strip above a blank tail has no accepted far alias, even
  // when its hinted move exceeds half the frame height.
  {
    constexpr int w = 908, viewH = 590;
    Buf tail{w, 1000, std::vector<uint8_t>(size_t(w) * 1000 * 4, 255)};
    for (int dy = 0; dy < 12; ++dy) {
      uint8_t* row = tail.px.data() + size_t(420 + dy) * w * 4;
      for (int x = 40; x < w - 40; ++x) {
        uint32_t h = uint32_t(x / 4) * 7919u + uint32_t(dy) * 104729u + 777u;
        h ^= h >> 16;
        h *= 2654435761u;
        const uint8_t v = (dy & 1) ? uint8_t(40 + h % 70u) : uint8_t(170 + h % 60u);
        row[4 * x + 0] = v;
        row[4 * x + 1] = v;
        row[4 * x + 2] = v;
        row[4 * x + 3] = 255;
      }
    }
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(tail, 0, viewH).view(), {}, 0);
    const TrackResult result = tracker.addFrame(cropFrame(tail, 320, viewH).view(),
                                                {true, 320, 20, 320, 1}, 40);
    check("#2708 large hinted last-lines strip remains a placed page end",
          result.status == TrackStatus::Placed && result.position == 320 && result.byExpectation);
  }
}

void testWideStripedPages() {
  auto runSequence = [](const char* label, const Buf& page, int viewH, const std::vector<int>& positions,
                        bool hinted, int hintBias = 0, int notchPixels = 0, int sentNotches = 0) {
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    long long prevPos = 0;
    long long minPos = positions.front(), maxPos = positions.front();
    for (size_t i = 0; i < positions.size(); ++i) {
      const int pos = positions[i];
      minPos = std::min<long long>(minPos, pos);
      maxPos = std::max<long long>(maxPos, pos);
      const Buf frame = cropFrame(page, pos, viewH);
      TrackerHint hint{};
      if (hinted && i > 0) {
        const int dy = pos - int(prevPos);
        hint.known = true;
        hint.offset = dy + hintBias;
        hint.uncertainty = std::max(40, std::abs(hintBias) + 30);
        hint.notchPixels = notchPixels;
        hint.sentNotches = sentNotches;
      }
      const TrackResult r = tracker.addFrame(frame.view(), hint, static_cast<long long>(i) * 40);
      if (r.status != TrackStatus::Placed || r.position != pos) {
        std::fprintf(stderr, "FAIL: %s step %zu: got status=%s off=%d pos=%lld conf=%.3f (expected Placed %d)\n",
                     label, i, toString(r.status), r.offset, r.position, r.confidence, pos);
        ++g_fail;
        return;
      }
      prevPos = pos;
    }
    const TrackTotals tot = tracker.finish();
    const bool heightOk = tot.skipped == 0 && tot.top == minPos && tot.bottom == maxPos + viewH;
    const std::vector<uint8_t> stitched = canvas.image(tot.top, tot.bottom);
    const size_t rowBytes = size_t(page.w) * 4;
    const bool pixelsOk = heightOk && stitched.size() == size_t(tot.bottom - tot.top) * rowBytes &&
                          std::memcmp(stitched.data(), page.px.data() + size_t(tot.top) * rowBytes,
                                      stitched.size()) == 0;
    check(label, pixelsOk);
  };

  // #2705: wide Qt 6 ruler (992x590, alternating #ffffff / #eef3fb 40 px bands).
  // Reproduces silent wrong placement on baseline (e.g. off=133 on dy=180 hinted,
  // off=293 on dy=180 unhinted, off=431 on dy=54 unhinted).
  const Buf qtWide = makeStripedPage(992, 1600, 40, 255, 255, 255, 251, 243, 238, 8, 11, 110, 260, true, false);
  runSequence("#2705 wide Qt ruler hinted auto-scroll (dy=180)", qtWide, 590,
              {0, 180, 360, 540}, true, 0, 90, 2);
  runSequence("#2705 wide Qt ruler early-hint auto-scroll (dy=180, hint=150)", qtWide, 590,
              {0, 180, 360}, true, -30, 90, 2);
  runSequence("#2705 wide Qt ruler unhinted manual (dy=180)", qtWide, 590,
              {0, 90, 180, 360, 540}, false);
  runSequence("#2705 wide Qt ruler unhinted manual (dy=54)", qtWide, 590,
              {0, 54, 108, 162}, false);
  runSequence("#2705 wide Qt ruler genuine direction reversal", qtWide, 590,
              {0, 90, 180, 90, 180}, false);

  // Over-one-viewport jumps at tested offsets on a wide striped page skip
  // (NoMatch) instead of fabricating masked-edge phantoms or weak stripe-period
  // aliases (exercising both narrow-overlap fallback and strong-phantom alias
  // suppression).
  for (int jumpTo : {700, 709, 783, 914, 967}) {
    MemoryCanvas canvas(qtWide.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(qtWide, 0, 590).view(), {}, 0);
    const TrackResult jump = tracker.addFrame(cropFrame(qtWide, jumpTo, 590).view(), {}, 40);
    check("#2705 >1-screen jump on striped page does not fabricate phantom placement",
          jump.status == TrackStatus::Skipped);
  }
  {
    // Multi-frame jump past viewport: narrow-overlap fallback must not place a
    // negative phantom (-471, false top extension) after first decide() rejects -453.
    MemoryCanvas canvas(qtWide.w);
    ScrollTracker tracker(canvas);
    for (int i = 0; i < 3; ++i) {
      const TrackResult r = tracker.addFrame(cropFrame(qtWide, i * 90, 590).view(), {}, i * 40);
      check("#2705 pre-jump step placed cleanly", r.status == TrackStatus::Placed && r.position == i * 90);
    }
    const TrackResult jump = tracker.addFrame(cropFrame(qtWide, 783, 590).view(), {}, 120);
    check("#2705 narrow-overlap fallback rejects negative phantom on >1-screen jump",
          jump.status == TrackStatus::Skipped && jump.addedTop == 0);
  }
  {
    // Store-recovery & narrow-overlap phantom guard: jumping back from 1000 to 16
    // must not place a narrow-overlap phantom (+520, edgeKept ~0.295) and must
    // recover accurately against the saved image at position 16.
    MemoryCanvas canvas(qtWide.w);
    ScrollTracker tracker(canvas);
    const std::vector<int> build = {0, 200, 400, 600, 800, 1000};
    for (size_t i = 0; i < build.size(); ++i) {
      const TrackResult r = tracker.addFrame(cropFrame(qtWide, build[i], 590).view(), {}, static_cast<long long>(i) * 40);
      check("#2705 store build step placed cleanly", r.status == TrackStatus::Placed && r.position == build[i]);
    }
    const TrackResult back = tracker.addFrame(cropFrame(qtWide, 16, 590).view(), {}, 240);
    check("#2705 store recovery beats narrow-overlap phantom on return to top",
          back.status == TrackStatus::Placed && back.position == 16);
  }
  {
    // Legitimate narrow-overlap snap control (#2510): fast forward snap leaving
    // 96 rows of real overlap (0 -> 494 on 590 px viewport) must still place.
    MemoryCanvas canvas(qtWide.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(qtWide, 0, 590).view(), {}, 0);
    const TrackResult snap = tracker.addFrame(cropFrame(qtWide, 494, 590).view(), {}, 40);
    check("#2705 legitimate narrow-overlap snap stays placed",
          snap.status == TrackStatus::Placed && snap.position == 494);
  }

  // Clamped overlap-share controls (Opus R1 regressions): exact in-overlap reverse
  // steps must not lose column votes to aligned stripe aliases.
  {
    const Buf qtSwatch = makeStripedPage(992, 1600, 40, 255, 255, 255, 251, 243, 238, 8, 11, 110, 260, true, true);
    runSequence("#2705 Qt swatch clamped share reverse (1000->527)", qtSwatch, 590,
                {0, 200, 400, 600, 800, 1000, 527}, false);
    const Buf dark28 = makeStripedPage(1224, 2300, 28, 48, 32, 23, 67, 47, 32, 0, 18, 152, 420, false, false, true);
    MemoryCanvas canvas(dark28.w);
    ScrollTracker tracker(canvas);
    const std::vector<int> seq = {1300, 1390, 1480, 1137};
    for (size_t i = 0; i < seq.size(); ++i) {
      const TrackResult r = tracker.addFrame(cropFrame(dark28, seq[i], 771).view(), {}, static_cast<long long>(i) * 40);
      check("#2704 28 px stripe clamped share reverse (1480->1137)",
            r.status == TrackStatus::Placed && r.position == seq[i] - seq[0]);
    }
  }

  // Narrow striped control (432x590): stripes do not outweigh the text columns.
  const Buf qtNarrow = makeStripedPage(432, 1200, 40, 255, 255, 255, 251, 243, 238, 8, 11, 110, 260, true, true);
  runSequence("#2705 narrow striped control (432x590)", qtNarrow, 590, {0, 180, 360}, false);

  // #2704: wide Chromium dark log/chat (1224x771, alternating #172030 / #202f43 40 px bands).
  // Reproduces silent wrong placement on baseline across both signs: positive (off=612 on
  // 0->18 unhinted) and negative (off=-51 on dy=54 unhinted; clamped share on dy=120).
  const Buf darkWide = makeStripedPage(1224, 1600, 40, 48, 32, 23, 67, 47, 32, 0, 18, 152, 420, false, false, true);
  runSequence("#2704 wide dark log unhinted manual (18->36->62->88)", darkWide, 771,
              {0, 18, 36, 62, 88}, false);
  runSequence("#2704 wide dark log hinted auto-scroll (dy=26)", darkWide, 771,
              {0, 26, 52, 78}, true, 0, 26, 1);
  runSequence("#2704 wide dark log unhinted manual (dy=54)", darkWide, 771,
              {0, 54, 108, 162}, false);
  runSequence("#2704 wide dark log unhinted manual (dy=120, clamped share bound)", darkWide, 771,
              {0, 120, 240, 360}, false);
  runSequence("#2704 wide dark log hinted auto-scroll (dy=54)", darkWide, 771,
              {0, 54, 108, 162}, true, 0, 54, 1);
  runSequence("#2704 wide dark log hinted auto-scroll (dy=120)", darkWide, 771,
              {0, 120, 240, 360}, true, 0, 60, 2);
  {
    // Narrow-overlap controls strictly beyond searchPair's sliver cutoff
    // (H=771 -> sliver=62 -> dmax=709; d=715 leaves 56 rows >= minOverlapRows=48):
    // - 0 -> 715 has only 15 agreeing textured rows (< minEvidenceRows=16) and
    //   must skip without fabricating a phantom placement.
    // - 20 -> 735 (same 715 px step, max row 1506 <= 1600) has 18 agreeing rows
    //   and must place at exact offset 715.
    MemoryCanvas skipCanvas(darkWide.w);
    ScrollTracker skipTracker(skipCanvas);
    skipTracker.addFrame(cropFrame(darkWide, 0, 771).view(), {}, 0);
    const TrackResult underEv = skipTracker.addFrame(cropFrame(darkWide, 715, 771).view(), {}, 40);
    check("#2704 under-evidence narrow overlap (0->715) skips without wrong placement",
          underEv.status == TrackStatus::Skipped);

    MemoryCanvas snapCanvas(darkWide.w);
    ScrollTracker snapTracker(snapCanvas);
    snapTracker.addFrame(cropFrame(darkWide, 20, 771).view(), {}, 0);
    const TrackResult snap = snapTracker.addFrame(cropFrame(darkWide, 735, 771).view(), {}, 40);
    check("#2704 legitimate narrow-overlap snap beyond sliver cutoff (20->735) stays placed",
          snap.status == TrackStatus::Placed && snap.position == 715);

    // Separate bounded 2000-row fixture (H=1000 -> sliver=80 -> dmax=920; 0->928
    // leaves 72 rows with 24 agreeing textured rows, max row 1928 <= 2000).
    const Buf darkTall = makeStripedPage(1224, 2000, 40, 48, 32, 23, 67, 47, 32, 0, 18, 152, 420, false, false, true);
    MemoryCanvas tallCanvas(darkTall.w);
    ScrollTracker tallTracker(tallCanvas);
    tallTracker.addFrame(cropFrame(darkTall, 0, 1000).view(), {}, 0);
    const TrackResult tallSnap = tallTracker.addFrame(cropFrame(darkTall, 928, 1000).view(), {}, 40);
    check("#2704 tall narrow-overlap snap beyond sliver cutoff (0->928) stays placed",
          tallSnap.status == TrackStatus::Placed && tallSnap.position == 928);
  }
  // Odd-40-px-multiple reverse steps (700->340 and 700->500 reproduce R2's
  // clamped-share regression; 90->450 is a forward odd-40px sanity check):
  // exact moving-layer matches must not lose column-rounding votes to aliases.
  runSequence("#2704 odd-40px reverse (700->340, -360 vs +440 alias)", darkWide, 771,
              {0, 100, 200, 300, 400, 500, 600, 700, 340}, false);
  runSequence("#2704 odd-40px reverse (700->500, -200 vs +600 alias)", darkWide, 771,
              {0, 100, 200, 300, 400, 500, 600, 700, 500}, false);
  runSequence("#2704 odd-40px forward sanity (90->450)", darkWide, 771,
              {0, 90, 450}, false);

  // Opus R3/R4 regressions: exact moving-layer guard must still fire when a
  // 200 px still side column lowers whole-overlap area (< 0.90) or an animated
  // box lowers whole-overlap cells (< 0.99). At 200 px, 700->340 unhinted and
  // 700->100 (unhinted and exact-hinted) fail on R3 and pass with area >= 0.50.
  {
    const int w = darkWide.w, viewH = 771, sideW = 200, sideX = w - sideW;
    auto paintStillSide = [&](Buf& frame) {
      for (int y = 0; y < viewH; ++y) {
        uint8_t* dst = frame.px.data() + size_t(y) * size_t(w) * 4;
        for (int x = sideX; x < w; ++x) {
          dst[4 * x + 0] = 56;
          dst[4 * x + 1] = 38;
          dst[4 * x + 2] = 28;
          dst[4 * x + 3] = 255;
        }
        drawSparseText(dst, w, y % 20, 6, sideX + 8, w - 8,
                       uint32_t(y / 20) * 19349663u + 17u, 224, 212, 200);
      }
    };
    auto runSide = [&](const char* label, const std::vector<int>& seq, bool hinted) {
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      for (size_t i = 0; i < seq.size(); ++i) {
        Buf frame = cropFrame(darkWide, seq[i], viewH);
        paintStillSide(frame);
        TrackerHint hint{};
        if (hinted && i > 0) {
          hint.known = true;
          hint.offset = seq[i] - seq[i - 1];
          hint.uncertainty = 40;
        }
        const TrackResult r = tracker.addFrame(frame.view(), hint, static_cast<long long>(i) * 40);
        check(label, r.status == TrackStatus::Placed && r.position == seq[i]);
      }
    };
    runSide("#2704 200 px still side column (700->340 unhinted)",
            {0, 100, 200, 300, 400, 500, 600, 700, 340}, false);
    runSide("#2704 200 px still side column (700->340 exact hint)",
            {0, 100, 200, 300, 400, 500, 600, 700, 340}, true);
    runSide("#2704 200 px still side column (700->100 unhinted)",
            {0, 100, 200, 300, 400, 500, 600, 700, 100}, false);
    runSide("#2704 200 px still side column (700->100 exact hint)",
            {0, 100, 200, 300, 400, 500, 600, 700, 100}, true);
  }
  {
    // Bounded 2000-row fixture (max crop 1220 + 771 = 1991 <= 2000):
    // 1) Retain top-area y=80..140 animated-box safety coverage (never misplaces
    //    any step; recovers cleanly and lands on exact 1220).
    // 2) Bottom-right 200x60 animated box (Opus R3 geometry): 2-frame jump
    //    700->1220 (unhinted and hinted within 10 px, reproducing R3's -280
    //    regression) and multi-frame sequence 0..700->1220 all place exactly.
    const int w = 1224, viewH = 771;
    const Buf darkAnim = makeStripedPage(w, 2000, 40, 48, 32, 23, 67, 47, 32, 0, 18, 152, 420, false, false, true);
    auto hash32 = [](uint32_t a) {
      a ^= a >> 16;
      a *= 2654435761u;
      a ^= a >> 13;
      a *= 3266489917u;
      return a ^ (a >> 16);
    };
    auto paintTopBox = [&](Buf& frame, size_t i) {
      for (int y = 80; y < 140; ++y) {
        uint8_t* dst = frame.px.data() + size_t(y) * size_t(w) * 4;
        for (int x = 560; x < 760; ++x) {
          dst[4 * x + 0] = uint8_t(35 + ((i * 29 + size_t(y)) % 40));
          dst[4 * x + 1] = uint8_t(45 + ((i * 19 + size_t(x)) % 40));
          dst[4 * x + 2] = uint8_t(65 + ((i * 37) % 40));
          dst[4 * x + 3] = 255;
        }
        drawSparseText(dst, w, (y - 80) % 12, 2, 568, 752,
                       uint32_t(i + 1) * 2654435761u + uint32_t(y / 12) * 97u, 240, 235, 220);
      }
    };
    auto paintBottomRightBox = [&](Buf& frame, size_t i) {
      for (int y = viewH - 120; y < viewH - 60; ++y) {
        uint8_t* dst = frame.px.data() + size_t(y) * size_t(w) * 4;
        for (int x = w - 300; x < w - 100; ++x) {
          const uint32_t c = hash32(uint32_t(x / 6) * 7919u + uint32_t(y / 5) * 104729u + uint32_t(i) * 31337u);
          dst[4 * x + 0] = uint8_t(c);
          dst[4 * x + 1] = uint8_t(c >> 8);
          dst[4 * x + 2] = uint8_t(c >> 16);
          dst[4 * x + 3] = 255;
        }
      }
    };
    {
      const std::vector<int> seq = {0, 100, 200, 300, 400, 500, 600, 700, 1220};
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      for (size_t i = 0; i < seq.size(); ++i) {
        Buf frame = cropFrame(darkAnim, seq[i], viewH);
        paintTopBox(frame, i);
        TrackerHint hint{};
        if (i > 0) {
          hint.known = true;
          hint.offset = (seq[i] - seq[i - 1]) - 5;
          hint.uncertainty = 60;
        }
        const TrackResult r = tracker.addFrame(frame.view(), hint, static_cast<long long>(i) * 40);
        // Never misplace; step 1 may skip safely before dynamic-box warmup, and the final jump places at 1220.
        check("#2704 top 200x60 animated box safety (no wrong placement)",
              r.status != TrackStatus::Placed || r.position == seq[i]);
        if (i == seq.size() - 1)
          check("#2704 top 200x60 animated box final 700->1220 exact",
                r.status == TrackStatus::Placed && r.position == 1220);
      }
    }
    for (bool hinted : {false, true}) {
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      Buf f0 = cropFrame(darkAnim, 700, viewH);
      Buf f1 = cropFrame(darkAnim, 1220, viewH);
      paintBottomRightBox(f0, 0);
      paintBottomRightBox(f1, 1);
      tracker.addFrame(f0.view(), {}, 0);
      TrackerHint hint{};
      if (hinted) {
        hint.known = true;
        hint.offset = 530;  // within 10 px of true +520
        hint.uncertainty = 60;
      }
      const TrackResult r = tracker.addFrame(f1.view(), hint, 40);
      check(hinted ? "#2704 bottom-right 200x60 animated box 2-frame (700->1220 hinted)"
                   : "#2704 bottom-right 200x60 animated box 2-frame (700->1220 unhinted)",
            r.status == TrackStatus::Placed && r.position == 520);
    }
    {
      const std::vector<int> seq = {0, 100, 200, 300, 400, 500, 600, 700, 1220};
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      for (size_t i = 0; i < seq.size(); ++i) {
        Buf frame = cropFrame(darkAnim, seq[i], viewH);
        paintBottomRightBox(frame, i);
        TrackerHint hint{};
        if (i > 0) {
          hint.known = true;
          hint.offset = (seq[i] - seq[i - 1]) - 5;
          hint.uncertainty = 60;
        }
        const TrackResult r = tracker.addFrame(frame.view(), hint, static_cast<long long>(i) * 40);
        check("#2704 bottom-right 200x60 animated box multi-frame (0..700->1220)",
              r.status == TrackStatus::Placed && r.position == seq[i]);
      }
    }
  }

  // #2733: large unhinted reverse jumps on a striped page with a 56 px sticky
  // header (600, 650, 700, 700+d). Dropped phantoms and weak stripe aliases
  // must not leak into post-decide() reverse-jump overrides.
  {
    const int w = 1224, viewH = 771;
    const Buf darkRev = makeStripedPage(w, 2400, 40, 48, 32, 23, 67, 47, 32, 0, 18, 152, 420, false, false, true);
    auto paintHeader56 = [&](Buf& frame) {
      for (int y = 0; y < 56; ++y) {
        uint8_t* dst = frame.px.data() + size_t(y) * size_t(w) * 4;
        for (int x = 0; x < w; ++x) {
          const bool text = y >= 18 && y < 34 && x >= 24 && x < 240 && ((x + y) % 5 < 2);
          dst[4 * x + 0] = text ? 0xf5 : 0x46;
          dst[4 * x + 1] = text ? 0xf5 : 0x36;
          dst[4 * x + 2] = text ? 0xf5 : 0x2c;
          dst[4 * x + 3] = 255;
        }
      }
    };
    for (bool hdr : {true, false}) {
      for (int d : {-504, -574, -610, -651}) {
        MemoryCanvas canvas(w);
        ScrollTracker tracker(canvas);
        const std::vector<int> seq = {600, 650, 700, 700 + d};
        TrackResult last{};
        for (size_t i = 0; i < seq.size(); ++i) {
          Buf frame = cropFrame(darkRev, seq[i], viewH);
          if (hdr) paintHeader56(frame);
          last = tracker.addFrame(frame.view(), {}, static_cast<long long>(i) * 40);
        }
        const TrackTotals tot = tracker.finish();
        if (d != -651) {
          check(hdr ? "#2733 sticky-header large reverse preserves exact reverse placement"
                    : "#2733 no-header large reverse preserves exact reverse placement",
                last.status == TrackStatus::Placed && last.position == 100 + d &&
                    tot.top == 100 + d && tot.bottom == 100 + viewH);
        } else {
          // Baseline safely skipped -651 with a sticky header; allow exact reverse
          // placement or a safe skip, never a forward wrong placement or corrupt canvas.
          const bool exact = last.status == TrackStatus::Placed && last.position == 100 + d &&
                             tot.top == 100 + d && tot.bottom == 100 + viewH;
          const bool safeSkip = last.status == TrackStatus::Skipped && tot.top == 0 && tot.bottom == 100 + viewH;
          check(hdr ? "#2733 sticky-header -651 never misplaces forward or corrupts canvas"
                    : "#2733 no-header -651 never misplaces forward or corrupts canvas",
                exact || safeSkip);
        }
      }
    }
  }

  // #2734: animated box over the text column on a wide striped page combined
  // with a large hinted jump must not misplace onto an opposite-sign +-800 px
  // stripe alias, while preserving no-box, box-away, and independent-pane controls.
  {
    const int w = 1224, viewH = 771;
    const Buf darkBox = makeStripedPage(w, 2400, 40, 48, 32, 23, 67, 47, 32, 0, 18, 152, 420, false, false, true);
    auto paintAnimBox = [&](Buf& frame, int frameIdx, int bx, int by, int bw, int bh) {
      for (int y = by; y < std::min(viewH, by + bh); ++y) {
        uint8_t* dst = frame.px.data() + size_t(y) * size_t(w) * 4;
        for (int x = bx; x < std::min(w, bx + bw); ++x) {
          dst[4 * x + 0] = uint8_t(35 + ((frameIdx * 29 + y) % 40));
          dst[4 * x + 1] = uint8_t(45 + ((frameIdx * 19 + x) % 40));
          dst[4 * x + 2] = uint8_t(65 + ((frameIdx * 37) % 40));
          dst[4 * x + 3] = 255;
        }
        drawSparseText(dst, w, (y - by) % 12, 2, bx + 8, std::min(w, bx + bw) - 8,
                       uint32_t(frameIdx + 1) * 2654435761u + uint32_t(y / 12) * 97u, 240, 235, 220);
      }
    };
    struct ReproCase {
      const char* name;
      bool hasBox;
      int bx, by, bw, to, hintBias;
      bool allowSafeSkip;
    };
    const ReproCase cases[] = {
        {"#2734 box over text (x=280, y=80, 700->100 exact hint)", true, 280, 80, 200, 100, 0, false},
        {"#2734 no-box genuine reversal control (700->100)", false, 0, 0, 0, 100, 0, false},
        {"#2734 box away from text control (x=560, 700->100)", true, 560, 80, 200, 100, 0, false},
        {"#2734 box away from text control (x=700, 700->100)", true, 700, 80, 200, 100, 0, false},
        {"#2734 B2 reverse box over text (x=200, y=120, 700->260)", true, 200, 120, 200, 260, -5, false},
        {"#2734 B2 forward box over text (x=200, y=0, w=400, 700->1220) never aliases to 420",
         true, 200, 0, 400, 1220, -5, true},
    };
    for (const ReproCase& cs : cases) {
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      const std::vector<int> seq = {0, 100, 200, 300, 400, 500, 600, 700, cs.to};
      bool prefixOk = true;
      TrackResult last{};
      for (size_t i = 0; i < seq.size(); ++i) {
        Buf frame = cropFrame(darkBox, seq[i], viewH);
        if (cs.hasBox && i >= 7) paintAnimBox(frame, int(i), cs.bx, cs.by, cs.bw, 60);
        TrackerHint hint{};
        if (i > 0) {
          hint.known = true;
          hint.offset = (seq[i] - seq[i - 1]) + cs.hintBias;
          hint.uncertainty = 60;
        }
        const TrackResult r = tracker.addFrame(frame.view(), hint, static_cast<long long>(i) * 40);
        if (i < 8) prefixOk &= r.status == TrackStatus::Placed && r.position == seq[i];
        else last = r;
      }
      const TrackTotals tot = tracker.finish();
      if (!cs.allowSafeSkip) {
        check(cs.name, prefixOk && last.status == TrackStatus::Placed && last.position == cs.to &&
                           tot.skipped == 0 && tot.top == 0 && tot.bottom == 700 + viewH);
      } else {
        const bool exact = last.status == TrackStatus::Placed && last.position == cs.to &&
                           tot.top == 0 && tot.bottom == cs.to + viewH;
        const bool safeSkip = last.status == TrackStatus::Skipped && tot.top == 0 && tot.bottom == 700 + viewH;
        check(cs.name, prefixOk && (exact || safeSkip));
      }
    }
    // Independent-pane guard: an on-hint dense side pane (split=448, sd=40)
    // with 0.975 <= bandsKept < 0.99 must not prune the on-hint sparse main
    // page (blk=40, gap=40, md=64), whether hinted or unhinted.
    const int pw = 992, pH = 590, split = 448, blk = 40, gap = 40, sd = 40, md = 64;
    const Buf side = makePage(split, 1200), mainPane = makePage(pw - split, 1400);
    for (bool hinted : {false, true}) {
      MemoryCanvas canvas(pw);
      ScrollTracker tracker(canvas);
      bool ok = true;
      for (int i = 0; i <= 5; ++i) {
        Buf frame{pw, pH, std::vector<uint8_t>(size_t(pw) * size_t(pH) * 4, 240)};
        for (int y = 0; y < pH; ++y) {
          uint8_t* dst = frame.px.data() + size_t(y) * size_t(pw) * 4;
          std::memcpy(dst, side.px.data() + size_t(i * sd + y) * size_t(split) * 4, size_t(split) * 4);
          const int row = i * md + y;
          if (row % (blk + gap) < blk)
            std::memcpy(dst + size_t(split) * 4, mainPane.px.data() + size_t(row) * size_t(pw - split) * 4,
                        size_t(pw - split) * 4);
        }
        TrackerHint hint{};
        if (hinted && i > 0) {
          hint.known = true;
          hint.offset = md;
          hint.uncertainty = 20;
        }
        const TrackResult r = tracker.addFrame(frame.view(), hint, static_cast<long long>(i) * 40);
        ok &= r.status == TrackStatus::Placed && r.position == i * md;
      }
      const TrackTotals tot = tracker.finish();
      check(hinted ? "#2734 dense side pane does not prune on-hint sparse main page (hinted)"
                   : "#2734 dense side pane does not prune sparse main page (unhinted)",
            ok && tot.skipped == 0 && tot.top == 0 && tot.bottom == 5 * md + pH);
    }
  }

  // #2712: Fedora Firefox synthetic chat fixture (1900x963 viewport, 59 rows x 40 px
  // + 17 px #f4b832 tail = 2377 px, alternating #212431 / #303345 zebra bands,
  // 15-bit barcode at x=8..127, sparse text x=142..530, right timestamp x=1830..1876).
  {
    const int w = 1900, viewH = 963, rows = 59, rowH = 40, tailH = 17;
    const int pageH = rows * rowH + tailH;
    Buf chat{w, pageH, std::vector<uint8_t>(size_t(w) * size_t(pageH) * 4, 255)};
    for (int y = 0; y < pageH; ++y) {
      uint8_t* dst = chat.px.data() + size_t(y) * size_t(w) * 4;
      if (y >= rows * rowH) {
        for (int x = 0; x < w; ++x) {
          dst[4 * x + 0] = 50;   // #f4b832
          dst[4 * x + 1] = 184;
          dst[4 * x + 2] = 244;
          dst[4 * x + 3] = 255;
        }
        continue;
      }
      const int j = y / rowH;
      const int ry = y % rowH;
      const bool evenChild = (j & 1) != 0;  // nth-child(even) is 1-based
      const uint8_t bgB = evenChild ? 69 : 49;  // #303345 vs #212431
      const uint8_t bgG = evenChild ? 51 : 36;
      const uint8_t bgR = evenChild ? 48 : 33;
      for (int x = 0; x < w; ++x) {
        dst[4 * x + 0] = bgB;
        dst[4 * x + 1] = bgG;
        dst[4 * x + 2] = bgR;
        dst[4 * x + 3] = 255;
      }
      if (ry >= 6 && ry < 34) {
        const uint32_t bits = (2u << 13) | ((uint32_t(j) & 0x7FFu) << 2) | 1u;
        for (int b = 0; b < 15; ++b) {
          const uint8_t v = ((bits >> (14 - b)) & 1u) ? 255 : 0;
          const int x0 = 8 + b * 8;
          for (int x = x0; x < x0 + 8; ++x) {
            dst[4 * x + 0] = v;
            dst[4 * x + 1] = v;
            dst[4 * x + 2] = v;
          }
        }
      }
      const uint32_t k = uint32_t(j + 2853) * 2654435761u;
      drawSparseText(dst, w, ry, 15, 142, 262, k, 255, 214, 151);
      drawSparseText(dst, w, ry, 15, 276, 530, k ^ 0x517CC1B7u, 238, 238, 238);
      drawSparseText(dst, w, ry, 15, 1830, 1876, k ^ 0x9E3779B9u, 219, 196, 190);
    }

    // Exact #2712 trace: 0 -> 3 -> 120 -> 188 -> 480 with forward hint 165+-62 (true +292).
    {
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      struct Step {
        int pos;
        TrackerHint hint;
        bool expectStill;
      };
      const std::vector<Step> trace = {
          {0, {}, false},
          {3, {}, false},
          {120, {true, 1, 5, 0, 0}, false},
          {188, {true, 42, 19, 0, 0}, false},
          {480, {true, 165, 62, 120, 3}, false},
          {480, {true, 337, 122, 120, 3}, true},
      };
      for (size_t i = 0; i < trace.size(); ++i) {
        const Buf frame = cropFrame(chat, trace[i].pos, viewH);
        const TrackResult r = tracker.addFrame(frame.view(), trace[i].hint, static_cast<long long>(i) * 100);
        if (trace[i].expectStill) {
          check("#2712 settled frame after +292 is still", r.status == TrackStatus::NoMovement);
        } else if (r.status != TrackStatus::Placed || r.position != trace[i].pos || r.addedTop != 0) {
          std::fprintf(stderr, "FAIL: #2712 step %zu: got status=%s off=%d pos=%lld addedTop=%d conf=%.3f (expected Placed %d)\n",
                       i, toString(r.status), r.offset, r.position, r.addedTop, r.confidence, trace[i].pos);
          ++g_fail;
          break;
        }
      }
      const TrackTotals tot = tracker.finish();
      const std::vector<uint8_t> stitched = canvas.image(tot.top, tot.bottom);
      const size_t rowBytes = size_t(w) * 4;
      check("#2712 no false top extension, skips, or pixel drift",
            tot.skipped == 0 && tot.top == 0 && tot.bottom == 480 + viewH &&
                stitched.size() == size_t(tot.bottom) * rowBytes &&
                std::memcmp(stitched.data(), chat.px.data(), stitched.size()) == 0);
    }

    // #2712 repro_native_1 tail clamp: 1200 -> 1414 (+214 with hint 158+-59) stays exact.
    {
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      const std::vector<std::pair<int, TrackerHint>> steps = {
          {0, {}},
          {480, {true, 480, 100, 120, 4}},
          {840, {true, 360, 100, 120, 3}},
          {1200, {true, 360, 100, 120, 3}},
          {1414, {true, 158, 59, 120, 3}},
      };
      for (size_t i = 0; i < steps.size(); ++i) {
        const Buf frame = cropFrame(chat, steps[i].first, viewH);
        const TrackResult r = tracker.addFrame(frame.view(), steps[i].second, static_cast<long long>(i) * 100);
        check("#2712 tail clamp step stays exact", r.status == TrackStatus::Placed && r.position == steps[i].first);
      }
      const TrackTotals tot = tracker.finish();
      check("#2712 tail clamp final height", tot.skipped == 0 && tot.top == 0 && tot.bottom == pageH);
    }

    // Genuine reverse-input control on #2712 geometry: real backward scroll (480 -> 188)
    // while a forward auto-scroll hint (165+-62) is still active must report -292 cleanly.
    {
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      const std::vector<std::pair<int, TrackerHint>> steps = {
          {0, {}},
          {480, {true, 480, 100, 120, 4}},
          {188, {true, 165, 62, 120, 3}},
          {0, {}},
      };
      for (size_t i = 0; i < steps.size(); ++i) {
        const Buf frame = cropFrame(chat, steps[i].first, viewH);
        const TrackResult r = tracker.addFrame(frame.view(), steps[i].second, static_cast<long long>(i) * 100);
        check("#2712 genuine reverse input against forward hint",
              r.status == TrackStatus::Placed && r.position == steps[i].first);
      }
      const TrackTotals tot = tracker.finish();
      check("#2712 genuine reverse control height", tot.skipped == 0 && tot.top == 0 && tot.bottom == 480 + viewH);
    }
  }
}

void testWideStripedControls() {
  // 1. Sticky header and footer over a wide alternating-stripe page.
  {
    const int w = 992, viewH = 590, stickyTop = 56, stickyBot = 56;
    const Buf page = makeStripedPage(w, 1600, 40, 255, 255, 255, 251, 243, 238, 8, 11, 110, 310, true, true);
    auto paintChrome = [&](Buf& frame) {
      for (int y = 0; y < stickyTop; ++y) {
        uint8_t* dst = frame.px.data() + size_t(y) * size_t(w) * 4;
        for (int x = 0; x < w; ++x) {
          const bool text = y >= 18 && y < 34 && x >= 24 && x < 240 && ((x + y) % 5 < 2);
          dst[4 * x + 0] = text ? 245 : 70;
          dst[4 * x + 1] = text ? 245 : 54;
          dst[4 * x + 2] = text ? 245 : 44;
          dst[4 * x + 3] = 255;
        }
      }
      for (int y = viewH - stickyBot; y < viewH; ++y) {
        uint8_t* dst = frame.px.data() + size_t(y) * size_t(w) * 4;
        for (int x = 0; x < w; ++x) {
          const bool border = y == viewH - stickyBot;
          dst[4 * x + 0] = border ? 120 : 232;
          dst[4 * x + 1] = border ? 120 : 232;
          dst[4 * x + 2] = border ? 120 : 232;
          dst[4 * x + 3] = 255;
        }
      }
    };
    for (bool hinted : {false, true}) {
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      const std::vector<int> steps = {0, 90, 180, 270};
      for (size_t i = 0; i < steps.size(); ++i) {
        Buf frame = cropFrame(page, steps[i], viewH);
        paintChrome(frame);
        TrackerHint hint{};
        if (hinted && i > 0) {
          hint.known = true;
          hint.offset = 90;
          hint.uncertainty = 45;
        }
        const TrackResult r = tracker.addFrame(frame.view(), hint, static_cast<long long>(i) * 40);
        check(hinted ? "sticky chrome over striped page (hinted)" : "sticky chrome over striped page (unhinted)",
              r.status == TrackStatus::Placed && r.position == steps[i]);
      }
      const TrackTotals tot = tracker.finish();
      check("sticky chrome over striped page final height", tot.skipped == 0 && tot.bottom == 270 + viewH);
    }
  }

  // 2. Legitimate independent moving panes: narrower left sidebar moves at
  // dy=24 while the wider main pane moves at dy=64. The main page must still win.
  {
    const int w = 992, viewH = 590, splitX = 256;
    const Buf sidebar = makePage(splitX, 800);
    const Buf mainPane = makePage(w - splitX, 900);
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    for (int i = 0; i <= 4; ++i) {
      Buf frame{w, viewH, std::vector<uint8_t>(size_t(w) * size_t(viewH) * 4, 255)};
      const int sidePos = i * 24;
      const int mainPos = i * 64;
      for (int y = 0; y < viewH; ++y) {
        uint8_t* dst = frame.px.data() + size_t(y) * size_t(w) * 4;
        std::memcpy(dst, sidebar.px.data() + size_t(sidePos + y) * size_t(splitX) * 4, size_t(splitX) * 4);
        std::memcpy(dst + size_t(splitX) * 4,
                    mainPane.px.data() + size_t(mainPos + y) * size_t(w - splitX) * 4,
                    size_t(w - splitX) * 4);
      }
      const TrackResult r = tracker.addFrame(frame.view(), {}, static_cast<long long>(i) * 40);
      check("independent moving panes follow wider main page",
            r.status == TrackStatus::Placed && r.position == mainPos);
    }
    check("independent moving panes final height", tracker.finish().bottom == 4 * 64 + viewH);
  }

  // 2b. Dense 320 px independent side pane (moving +40, area >= 0.50, bk/ck ~1.00)
  // vs slightly redrawn sparse main page (moving +64, 40 px blocks / 80 px gaps,
  // 10 grey-level shift on half of 8x2 blocks on odd frames, ck ~0.937):
  // Opus R4 S1-a repro (fails at step 1 -> +40 without other < secondLayer).
  {
    const int w = 992, viewH = 590, splitX = 320, blk = 40, gap = 80, red = 10, frac = 4, sd = 40, md = 64;
    const Buf side = makePage(splitX, 1200);
    const Buf mp = makePage(w - splitX, 1400);
    auto hash32 = [](uint32_t v) {
      v ^= v >> 16;
      v *= 0x7feb352du;
      v ^= v >> 15;
      v *= 0x846ca68bu;
      return v ^ (v >> 16);
    };
    for (bool hinted : {false, true}) {
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      for (int i = 0; i <= 5; ++i) {
        Buf frame{w, viewH, std::vector<uint8_t>(size_t(w) * size_t(viewH) * 4, 240)};
        for (int y = 0; y < viewH; ++y) {
          uint8_t* dst = frame.px.data() + size_t(y) * size_t(w) * 4;
          std::memcpy(dst, side.px.data() + size_t(i * sd + y) * size_t(splitX) * 4, size_t(splitX) * 4);
          const int row = i * md + y;
          if (row % (blk + gap) < blk) {
            std::memcpy(dst + size_t(splitX) * 4,
                        mp.px.data() + size_t(row) * size_t(w - splitX) * 4,
                        size_t(w - splitX) * 4);
            if ((i & 1) != 0) {
              for (int x = splitX; x < w; ++x) {
                if (int(hash32(uint32_t(row / 2) * 991u + uint32_t(x / 8)) & 7u) < frac) {
                  for (int c = 0; c < 3; ++c) {
                    uint8_t& q = dst[4 * x + c];
                    q = uint8_t(q > 127 ? q - red : q + red);
                  }
                }
              }
            }
          }
        }
        TrackerHint hint{};
        if (hinted && i > 0) {
          hint.known = true;
          hint.offset = md;
          hint.uncertainty = 20;
        }
        const TrackResult r = tracker.addFrame(frame.view(), hint, static_cast<long long>(i) * 40);
        check(hinted ? "exact side pane does not prune slightly redrawn main page (hinted)"
                     : "exact side pane does not prune slightly redrawn main page (unhinted)",
              r.status == TrackStatus::Placed && r.position == i * md);
      }
      check("exact side pane vs redrawn main page final height", tracker.finish().bottom == 5 * md + viewH);
    }
  }

  // 2c. Provisional recovery with divergent dynamic rows between lastPos_ and
  // prevPos_: stillFrame() must query dynamic rows at prevPos_ + y, not lastPos_ + y.
  {
    const int w = 992, viewH = 590;
    const Buf page = makePage(w, 3000);
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    auto paintDyn = [&](Buf& frame, int step) {
      for (int y = 60; y < 480; ++y) {
        uint8_t* dst = frame.px.data() + size_t(y) * size_t(w) * 4;
        for (int x = 80; x < w - 80; ++x) {
          const uint32_t v = (uint32_t(x / 6) * 19u + uint32_t(y / 6) * 31u + uint32_t(step) * 73u) & 0xffu;
          dst[4 * x + 0] = uint8_t(40 + (v % 180));
          dst[4 * x + 1] = uint8_t(50 + ((v * 3u) % 170));
          dst[4 * x + 2] = uint8_t(60 + ((v * 7u) % 160));
          dst[4 * x + 3] = 255;
        }
      }
    };
    // Build extent [0, 1280+viewH) starting from page offset 200 (so -80 -> 120
    // stays strictly inside page bounds [0, 3000)), and mark dynamic rows at
    // lastPos_=1280 (page rows 1540..1960).
    const int baseOff = 200;
    tracker.addFrame(cropFrame(page, baseOff, viewH).view(), {}, 0);
    for (int pos : {160, 320, 480, 640, 800, 960, 1120, 1280})
      tracker.addFrame(cropFrame(page, baseOff + pos, viewH).view(), {}, pos);
    for (int i = 0; i < 4; ++i) {
      Buf f = cropFrame(page, baseOff + 1280, viewH);
      paintDyn(f, i + 1);
      tracker.addFrame(f.view(), {}, 2000 + static_cast<long long>(i) * 40);
    }
    // Feed 5 unmatchable frames (y=2300) to enter TrackState::Lost.
    for (int i = 0; i < 5; ++i)
      tracker.addFrame(cropFrame(page, 2300, viewH).view(), {}, 2400 + static_cast<long long>(i) * 40);
    // Present provisional recovery past top extent edge (pos=-80 -> pendingRecovery_
    // with prevPos_=-80 != lastPos_=1280, where lastPos_ has dynamic rows and
    // prevPos_ has none), followed by confirmation frame at pos=40.
    const TrackResult prov = tracker.addFrame(cropFrame(page, baseOff - 80, viewH).view(), {}, 2800);
    const TrackResult conf = tracker.addFrame(cropFrame(page, baseOff + 40, viewH).view(), {}, 2840);
    check("provisional recovery with divergent dynamic rows places cleanly",
          prov.status == TrackStatus::Skipped && conf.status == TrackStatus::Placed && conf.position == 40);
  }

  // 3. Weak/borderline texture straddling both bandTexture (192) and cellTexture (640):
  // odd frames soften the same contrast ridges so ta != tb on every textured
  // band and cell while immediate vertical neighbours remain within tolerance.
  {
    const int w = 1024, viewH = 480, pageH = 1200;
    std::vector<uint8_t> isRidge(size_t(pageH), 0);
    for (int y = 8; y + 8 < pageH; ) {
      isRidge[size_t(y)] = 1;
      y += 11 + int((uint32_t(y) * 2654435761u >> 24) % 9);
    }
    // Smooth untextured background wave (±2 grey levels/row = 128 < bandTexture 192)
    // held flat on [r-1, r+1] around each ridge so every ridge straddles cleanly
    // while cur[y] and ref[y] differ by >> cellTolerance across a 64 px step.
    std::vector<uint8_t> rowBase(size_t(pageH), 160);
    int val = 104, dir = 2;
    for (int y = 0; y < pageH; ++y) {
      const bool nearRidge = isRidge[size_t(y)] || (y > 0 && isRidge[size_t(y - 1)]) ||
                             (y + 1 < pageH && isRidge[size_t(y + 1)]);
      if (!nearRidge) {
        val += dir;
        if (val >= 220) {
          val = 220;
          dir = -2;
        } else if (val <= 104) {
          val = 104;
          dir = 2;
        }
      }
      rowBase[size_t(y)] = uint8_t(val);
    }
    auto makeBorderlineFrame = [&](int pos, bool softened) {
      Buf frame{w, viewH, std::vector<uint8_t>(size_t(w) * size_t(viewH) * 4, 255)};
      // Each of the 32 bands is 32 px = 4 cells wide. One cell per band holds
      // the ridge: +12 grey levels (768 >= cellTexture 640, band +192 >= bandTexture)
      // when sharp, +9 grey levels (576 < cellTexture, band +144 < bandTexture)
      // when softened. Frame-to-frame delta is 3 grey levels (cell 192 <= 480,
      // band 48 <= 240).
      const int ridge = softened ? 9 : 12;
      for (int y = 0; y < viewH; ++y) {
        const int row = pos + y;
        const uint8_t base = rowBase[size_t(row)];
        const bool hasRidge = isRidge[size_t(row)] != 0;
        uint8_t* dst = frame.px.data() + size_t(y) * size_t(w) * 4;
        for (int x = 0; x < w; ++x) {
          const int band = x / 32;
          const int cellInBand = (x % 32) / 8;
          const int activeCell = int(((uint32_t(row) * 1664525u + uint32_t(band) * 1013904223u) >> 16) & 3u);
          const uint8_t v = uint8_t(base + (hasRidge && cellInBand == activeCell ? ridge : 0));
          dst[4 * x + 0] = v;
          dst[4 * x + 1] = v;
          dst[4 * x + 2] = v;
          dst[4 * x + 3] = 255;
        }
      }
      return frame;
    };
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    const std::vector<int> steps = {0, 64, 128, 192, 256, 320};
    for (size_t i = 0; i < steps.size(); ++i) {
      const Buf frame = makeBorderlineFrame(steps[i], (i & 1) != 0);
      const TrackResult r = tracker.addFrame(frame.view(), {}, static_cast<long long>(i) * 40);
      check("weak borderline texture (ta != tb, neighbours agree) tracks cleanly",
            r.status == TrackStatus::Placed && r.position == steps[i]);
    }
    const TrackTotals tot = tracker.finish();
    check("weak borderline texture final height", tot.skipped == 0 && tot.bottom == 320 + viewH);
  }

  // 4. Hinted fewRows fallback above a blank tail (Macroscope PRRT_kwDOVAOkmM7FfklO):
  // - Single confirmed 12-row strip (< minEvidenceRows=16, >= 8) above a blank tail
  //   stays placed when hinted even with rejectEdgePhantom=true (share=0 < 0.50).
  // - Ambiguity control: two identical 12-row strips inside the hint window skip.
  // - Phantom control: a 10-row masked-edge stripe phantom inside the hint window skips.
  {
    const int w = 992, viewH = 590, pageH = 900;
    auto paintStrip10 = [&](Buf& page, int yTop, uint32_t salt) {
      for (int dy = 0; dy < 10; ++dy) {
        uint8_t* dst = page.px.data() + size_t(yTop + dy) * size_t(w) * 4;
        for (int x = 40; x < w - 40; ++x) {
          uint32_t h = uint32_t(x / 4) * 7919u + uint32_t(dy) * 104729u + salt;
          h ^= h >> 16;
          h *= 2654435761u;
          const uint8_t v = (dy & 1) ? uint8_t(40 + (h % 70u)) : uint8_t(170 + (h % 60u));
          dst[4 * x + 0] = v;
          dst[4 * x + 1] = v;
          dst[4 * x + 2] = v;
          dst[4 * x + 3] = 255;
        }
      }
    };
    // 4a. Single confirmed fewRows strip above blank tail (12 textured rows: y=199..210).
    {
      Buf page{w, pageH, std::vector<uint8_t>(size_t(w) * size_t(pageH) * 4, 255)};
      paintStrip10(page, 200, 777u);
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      tracker.addFrame(cropFrame(page, 0, viewH).view(), {}, 0);
      const TrackResult r = tracker.addFrame(cropFrame(page, 80, viewH).view(), {true, 80, 30, 80, 1}, 40);
      check("hinted fewRows final rows above blank tail stay placed",
            r.status == TrackStatus::Placed && r.position == 80 && r.byExpectation);
    }
    // 4b. Ambiguity control: two identical 12-row strips at y=200 and y=240; at pos=215
    // strip 1 scrolled off so strip 2 matches both d=+175 and d=+215 inside hint 200±40.
    {
      Buf page{w, pageH, std::vector<uint8_t>(size_t(w) * size_t(pageH) * 4, 255)};
      paintStrip10(page, 200, 777u);
      paintStrip10(page, 240, 777u);
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      tracker.addFrame(cropFrame(page, 0, viewH).view(), {}, 0);
      const TrackResult r = tracker.addFrame(cropFrame(page, 215, viewH).view(), {true, 200, 40, 200, 2}, 40);
      check("ambiguous hinted fewRows strips skip safely", r.status == TrackStatus::Skipped);
    }
    // 4c. Phantom fewRows control: alternating 40 px stripes with different left-half text
    // shifted by +14 px leave a one-sided masked-edge phantom at d=+48 inside hint 48±15.
    {
      Buf f0{w, viewH, std::vector<uint8_t>(size_t(w) * size_t(viewH) * 4, 255)};
      Buf f1{w, viewH, std::vector<uint8_t>(size_t(w) * size_t(viewH) * 4, 255)};
      auto fillDarkStripes = [&](Buf& f, int yStart, int yEnd, uint32_t textSalt) {
        for (int y = 0; y < viewH; ++y) {
          uint8_t* dst = f.px.data() + size_t(y) * size_t(w) * 4;
          const bool inBand = y >= yStart && y < yEnd;
          const bool alt = inBand && (((y - yStart) / 40) & 1) != 0;
          const uint8_t b = alt ? 67 : 48, g = alt ? 47 : 32, r = alt ? 32 : 23;
          for (int x = 0; x < w; ++x) {
            dst[4 * x + 0] = b;
            dst[4 * x + 1] = g;
            dst[4 * x + 2] = r;
            dst[4 * x + 3] = 255;
          }
          if (inBand) {
            const int rowIdx = (y - yStart) / 40;
            drawSparseText(dst, w, (y - yStart) % 40, 16, 48, 460,
                           textSalt + uint32_t(rowIdx) * 2654435761u, 224, 232, 240);
          }
        }
      };
      fillDarkStripes(f0, 80, 480, 1001u);
      fillDarkStripes(f1, 66, 466, 99999u);
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      tracker.addFrame(f0.view(), {}, 0);
      const TrackResult r = tracker.addFrame(f1.view(), {true, 48, 15, 48, 1}, 40);
      check("phantom hinted fewRows stripe match skips safely", r.status == TrackStatus::Skipped);
    }
  }
}

// repeat.html (#2708): 40-pixel rows "ROW nnnn" over alternating backgrounds
// (a period of 80 pixels) with the same text after the number, as Firefox drew
// them at 100%. Decoded from tests/fixtures/RepeatPageRows.h: per background,
// the ink rows of every column of the row with its number blanked, then the
// 12 columns of each digit.
struct RepeatRows {
  std::vector<uint8_t> ink[2];  // [column][ink row][BGR]
};

const RepeatRows& repeatRows() {
  static const RepeatRows rows = [] {
    using namespace repeat_page;
    std::vector<uint8_t> blob;
    uint32_t acc = 0;
    int bits = 0;
    for (const char* c = kModel; *c; ++c) {
      const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
      const char* at = std::strchr(table, *c);
      if (*c == '=' || !at) continue;
      acc = (acc << 6) | uint32_t(at - table);
      bits += 6;
      if (bits >= 8) {
        bits -= 8;
        blob.push_back(uint8_t(acc >> bits));
      }
    }
    size_t at = 0;
    const auto u16 = [&] {
      const int v = blob[at] | (blob[at + 1] << 8);
      at += 2;
      return v;
    };
    RepeatRows r;
    const int columns = kInkWidth + 10 * kDigitWidth;
    for (int p = 0; p < 2; ++p) {
      const int channels = p == 0 ? 3 : 1;  // the white rows are grey
      const size_t columnBytes = size_t(kInkRows) * size_t(channels);
      const size_t count = size_t(u16());
      const size_t dictionary = at;
      at += count * columnBytes;
      r.ink[p].resize(size_t(columns) * kInkRows * 3);
      for (int c = 0; c < columns; ++c) {
        const size_t k = size_t(u16());
        for (int y = 0; y < kInkRows; ++y)
          for (int ch = 0; ch < 3; ++ch)
            r.ink[p][(size_t(c) * kInkRows + size_t(y)) * 3 + size_t(ch)] =
                blob[dictionary + k * columnBytes + size_t(y * channels + (channels == 3 ? ch : 0))];
      }
    }
    return r;
  }();
  return rows;
}

// The 1880x1060 Firefox frame whose first row is page row pageY. Without
// numbers every row of a background is the same (a period of 80 rows).
// caretRow >= 0 draws a caret (a 2x20 bar) in that page row after its text.
Buf repeatFrame(int pageY, bool numbers = true, int caretRow = -1) {
  using namespace repeat_page;
  constexpr int w = 1880, h = 1060;
  const RepeatRows& rows = repeatRows();
  Buf f{w, h, std::vector<uint8_t>(size_t(w) * h * 4, 255)};
  for (int y = 0; y < h; ++y) {
    const int py = pageY + y, n = py / kRowHeight, ry = py % kRowHeight, p = n % 2;
    uint8_t* row = f.px.data() + size_t(y) * w * 4;
    for (int x = 0; x < w; ++x) std::memcpy(row + x * 4, kBackground[p], 3);
    if (ry < kInkTop || ry >= kInkTop + kInkRows) continue;
    const auto put = [&](int x, int column) {
      std::memcpy(row + x * 4, &rows.ink[p][(size_t(column) * kInkRows + size_t(ry - kInkTop)) * 3], 3);
    };
    for (int x = 0; x < kInkWidth; ++x) put(x, x);
    if (numbers) {
      int digits = n;
      for (int i = kDigits - 1; i >= 0; --i, digits /= 10)
        for (int x = 0; x < kDigitWidth; ++x) put(kDigitX + i * kDigitWidth + x, kInkWidth + (digits % 10) * kDigitWidth + x);
    }
    if (n == caretRow && ry >= 15 && ry < 35)
      for (int x = 800; x < 802; ++x) std::memset(row + x * 4, 0, 3);
  }
  return f;
}

// put.gd's own bar over the frame, excluded from matching: its counter
// changes every frame.
constexpr TrackerRect kRepeatBar{1271, 992, 605, 64};
void paintRepeatBar(Buf& f, int serial) {
  for (int y = kRepeatBar.y; y < kRepeatBar.y + kRepeatBar.h; ++y)
    for (int x = kRepeatBar.x; x < kRepeatBar.x + kRepeatBar.w; ++x)
      std::memset(f.px.data() + (size_t(y) * size_t(f.w) + size_t(x)) * 4, (x * 7 + y * 13 + serial * 41) & 255, 3);
}

// One recorded step of a repeat.html capture: the frame's true page row and
// the hint it came with; forget: the session dropped the hints it owed
// before this frame (ScrollTracker::forgetHints).
struct RepeatStep {
  int pageY;
  TrackerHint hint;
  long long atMs;
  bool forget = false;
};

std::vector<TrackResult> trackRepeat(const std::vector<RepeatStep>& steps, bool numbers = true, int caretFrom = -1, int caretRow = -1) {
  MemoryCanvas canvas(1880);
  TrackerOptions options;
  options.maxOutputRows = 25000;
  ScrollTracker tracker(canvas, options);
  tracker.setExcluded(kRepeatBar);
  std::vector<TrackResult> results;
  for (size_t i = 0; i < steps.size(); ++i) {
    if (steps[i].forget) tracker.forgetHints();
    Buf f = repeatFrame(steps[i].pageY, numbers, caretFrom >= 0 && int(i) >= caretFrom ? -1 : caretRow);
    paintRepeatBar(f, int(i));
    results.push_back(tracker.addFrame(f.view(), steps[i].hint, steps[i].atMs));
  }
  return results;
}

// The warning at the end (#2828, #2819): how often a frame did not show what
// the image holds at the place the tracker gave it (TrackTotals::mismatched).
// The pictures themselves stay as they were.

// The numbered GTK page of #2828 and #2819: rows of 40 pixels on two
// backgrounds in turn, a label, the number as ten bars and nineteen blocks of
// colour, all as in the recorded frames. A step of 80 pixels leaves more than
// half of the screen looking the same.
Buf makeStripedRows(int w, int rows) {
  constexpr int rowH = 40;
  Buf page{w, rows * rowH, std::vector<uint8_t>(size_t(w) * size_t(rows * rowH) * 4, 255)};
  for (int n = 0; n < rows; ++n) {
    char label[32];
    std::snprintf(label, sizeof label, "Synthetic row %03d", n);
    const int letters = int(std::strlen(label));
    for (int y = 0; y < rowH; ++y)
      for (int x = 0; x < w; ++x) {
        int r = n % 2 ? 235 : 194, g = 212, b = 248;
        const int letter = (x - 24) / 11, lx = (x - 24) % 11, ly = y - 12;
        const int bit = (x - 360) / 56, column = (x - 965) / 16;
        if (x >= 965 && column < 19) {
          const int v = (n * 571 + column * 941 + n * column * 47) % 997;
          r = v * 255 / 996;
          g = 255 - r;
          b = 79;
        } else if (x >= 360 && bit < 10 && (x - 360) % 56 < 52 && y >= 3 && y < 37) {
          r = g = b = n >> bit & 1 ? 20 : 248;
        } else if (x >= 24 && letter < letters && label[letter] != ' ' && lx < 9 && ly >= 0 && ly < 16) {
          uint32_t dots = (uint32_t(uint8_t(label[letter])) * 16 + uint32_t(ly / 4)) * 2654435761u;
          dots = (dots ^ (dots >> 15)) * 2246822519u;
          if ((dots >> (20 + lx / 3)) & 1u) r = 10, g = 15, b = 28;
        }
        uint8_t* px = &page.px[(size_t(n * rowH + y) * size_t(w) + size_t(x)) * 4];
        px[0] = uint8_t(b);
        px[1] = uint8_t(g);
        px[2] = uint8_t(r);
      }
  }
  return page;
}

// Prose: lines of 22 pixels, every ninth one empty.
// dotRows: how many rows each dot of a letter is tall.
Buf makeProse(int w, int h, int dotRows = 2) {
  Buf page{w, h, std::vector<uint8_t>(size_t(w) * size_t(h) * 4, 255)};
  for (int n = 0; n * 22 < h; ++n) {
    if (n % 9 == 8) continue;
    const int top = n * 22 + 5;
    for (int y = top; y < std::min(h, top + 12); ++y)
      for (int x = 32; x < w - 32; ++x) {
        const uint32_t which = (uint32_t(n) * 2654435761u ^ uint32_t(x / 9) * 2246822519u) * 3266489917u;
        if (x % 9 >= 7 || (which >> 28) < 3) continue;  // between letters and words
        const uint32_t dots = ((which >> 5) % 26 * 2654435761u) ^ (uint32_t((y - top) / dotRows) * 2246822519u);
        if (((dots * 3266489917u) >> (12 + x % 9 / 2)) & 1u)
          for (int c = 0; c < 3; ++c) page.px[(size_t(y) * size_t(w) + size_t(x)) * 4 + size_t(c)] = 40;
      }
  }
  return page;
}

void fillRect(Buf& f, int x0, int y0, int x1, int y1, int r, int g, int b) {
  for (int y = std::max(0, y0); y < std::min(f.h, y1); ++y)
    for (int x = std::max(0, x0); x < std::min(f.w, x1); ++x) {
      uint8_t* px = &f.px[(size_t(y) * size_t(f.w) + size_t(x)) * 4];
      px[0] = uint8_t(b);
      px[1] = uint8_t(g);
      px[2] = uint8_t(r);
    }
}

// Pixels of its own at every spot, another picture for each number.
void fillNoise(Buf& f, int x0, int y0, int x1, int y1, uint32_t picture) {
  for (int y = std::max(0, y0); y < std::min(f.h, y1); ++y)
    for (int x = std::max(0, x0); x < std::min(f.w, x1); ++x) {
      uint32_t v = (uint32_t(x / 8) * 2654435761u) ^ (uint32_t(y / 3) * 2246822519u) ^ (picture * 3266489917u);
      v = (v ^ (v >> 15)) * 2654435761u;
      uint8_t* px = &f.px[(size_t(y) * size_t(f.w) + size_t(x)) * 4];
      px[0] = uint8_t(v >> 8);
      px[1] = uint8_t(v >> 16);
      px[2] = uint8_t(v >> 24);
    }
}

// One picture of a film: shapes that drift a little from picture to picture.
void fillFilm(Buf& f, int x0, int y0, int x1, int y1, int picture) {
  for (int y = std::max(0, y0); y < std::min(f.h, y1); ++y)
    for (int x = std::max(0, x0); x < std::min(f.w, x1); ++x) {
      uint8_t* px = &f.px[(size_t(y) * size_t(f.w) + size_t(x)) * 4];
      const int u = x - x0 + 9 * picture, v = y - y0 - 5 * picture;
      const uint32_t part = (uint32_t(u / 48) * 2654435761u ^ uint32_t(v / 36 + 64) * 2246822519u) * 3266489917u;
      const int shade = int((part >> 24) & 127) + 40 + ((u / 6 + v / 5 + 64) % 2) * int((part >> 16) & 63);
      px[0] = uint8_t(shade);
      px[1] = uint8_t(shade * 3 / 4 + 20);
      px[2] = uint8_t(255 - shade);
    }
}

// A file manager's list (#2822): rows of 52 px on two shades in turn, all with
// one icon, one size and one type, told apart by the number in the name only,
// or by nothing.
constexpr int kFileRow = 52;
Buf makeFileList(int w, int rows, bool numbered = true) {
  Buf page{w, rows * kFileRow, std::vector<uint8_t>(size_t(w) * size_t(rows * kFileRow) * 4, 255)};
  const auto word = [&](int x0, int y0, int letters, uint32_t seed) {
    for (int i = 0; i < letters; ++i)
      for (int part = 0; part < 12; ++part)
        if (((seed + uint32_t(i) * 7u) * 2654435761u >> (part + 8)) & 1)
          fillRect(page, x0 + i * 8 + part % 3 * 2, y0 + part / 3 * 3, x0 + i * 8 + part % 3 * 2 + 2, y0 + part / 3 * 3 + 3, 230, 230, 230);
  };
  // A seven-segment digit, 7 by 13.
  const auto digit = [&](int x, int y, int value) {
    constexpr int lit[] = {0x77, 0x24, 0x5d, 0x6d, 0x2e, 0x6b, 0x7b, 0x25, 0x7f, 0x6f};
    constexpr int box[][4] = {{0, 0, 7, 2}, {0, 0, 2, 7}, {5, 0, 7, 7}, {0, 5, 7, 7}, {0, 6, 2, 13}, {5, 6, 7, 13}, {0, 11, 7, 13}};
    for (int k = 0; k < 7; ++k)
      if ((lit[value] >> k) & 1) fillRect(page, x + box[k][0], y + box[k][1], x + box[k][2], y + box[k][3], 230, 230, 230);
  };
  for (int r = 0; r < rows; ++r) {
    const int y = r * kFileRow, shade = r % 2 ? 30 : 22;
    fillRect(page, 0, y, w, y + kFileRow, shade, shade + 1, shade + 3);
    fillRect(page, 72, y + 4, 106, y + 48, 236, 236, 236);
    for (int line = 0; line < 6; ++line) fillRect(page, 80, y + 18 + line * 4, 96 - line % 3 * 3, y + 19 + line * 4, 140, 140, 140);
    int n = numbered ? r + 1 : 0;
    for (int place = 0; place < 4; ++place, n /= 10) digit(118 + (3 - place) * 9, y + 20, n % 10);
    word(160, y + 20, 13, 5);
    word(w - 300, y + 20, 6, 77);
    word(w - 170, y + 20, 14, 901);
  }
  return page;
}

// #3473: a hand jumps past all that the list last showed. The rows there are as
// alike as before, so several places agree in 0.95 of the cells and more, but for
// each row's number. The frame is refused at all of them, and so are the next.
void testJumpInNumberedFiles() {
  constexpr int w = 760, h = 860;
  const Buf files = makeFileList(w, 140);
  for (const auto& [rows, more] : {std::pair{25, 9}, {30, 44}, {30, 60}, {80, 60}, {101, 9}}) {
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    int placed = 0, wrong = 0;
    const int far = 84 + rows * kFileRow + more;
    for (int y : {0, 8, 32, 84, far, far + 24, far + 65}) {
      const auto r = tracker.addFrame(cropFrame(files, y, h).view());
      if (r.status == TrackStatus::Skipped) continue;
      if (r.position == y) ++placed; else ++wrong;
    }
    check("a jump past the numbered rows on screen joins none of them", placed == 4 && !wrong);
  }
}

// #3510: on hand-scrolled steps in a numbered file list with a fixed header
// and a lit row under the pointer, a wrong join that rests on a few look-alike
// rows must be refused rather than placed hundreds of pixels off without
// warning, while fast steps and down-then-up reversals on ordinary pages still
// place accurately.
void testFirstStepLookAlikeRows() {
  constexpr int w = 1418, h = 905, headerH = 30;
  // Numbered list with 52-px alternating rows and clear 4-digit numbers.
  Buf files{w, 200 * kFileRow, std::vector<uint8_t>(size_t(w) * size_t(200 * kFileRow) * 4, 255)};
  const auto word = [&](int x0, int y0, int letters, uint32_t seed) {
    for (int i = 0; i < letters; ++i)
      for (int part = 0; part < 12; ++part)
        if (((seed + uint32_t(i) * 7u) * 2654435761u >> (part + 8)) & 1)
          fillRect(files, x0 + i * 8 + part % 3 * 2, y0 + part / 3 * 3, x0 + i * 8 + part % 3 * 2 + 2,
                   y0 + part / 3 * 3 + 3, 230, 230, 230);
  };
  const auto digit = [&](int x, int y, int value) {
    constexpr int lit[] = {0x77, 0x24, 0x5d, 0x6d, 0x2e, 0x6b, 0x7b, 0x25, 0x7f, 0x6f};
    constexpr int box[][4] = {{0, 0, 12, 3}, {0, 0, 3, 10}, {9, 0, 12, 10}, {0, 8, 12, 11},
                              {0, 10, 3, 20}, {9, 10, 12, 20}, {0, 17, 12, 20}};
    for (int k = 0; k < 7; ++k)
      if ((lit[value] >> k) & 1)
        fillRect(files, x + box[k][0], y + box[k][1], x + box[k][2], y + box[k][3], 230, 230, 230);
  };
  for (int r = 0; r < 200; ++r) {
    const int y = r * kFileRow, shade = r % 2 ? 30 : 22;
    fillRect(files, 0, y, w, y + kFileRow, shade, shade + 1, shade + 3);
    fillRect(files, 72, y + 4, 106, y + 48, 236, 236, 236);
    for (int line = 0; line < 6; ++line)
      fillRect(files, 80, y + 18 + line * 4, 96 - line % 3 * 3, y + 19 + line * 4, 140, 140, 140);
    int n = r + 1;
    for (int place = 0; place < 4; ++place, n /= 10) digit(118 + (3 - place) * 16, y + 16, n % 10);
    word(200, y + 20, 13, 5);
    word(w - 300, y + 20, 6, 77);
    word(w - 170, y + 20, 14, 901);
  }
  const auto paint = [&](int y, bool lit) {
    Buf f = cropFrame(files, y, h);
    fillRect(f, 0, 0, w, headerH, 48, 52, 58);
    fillNoise(f, 16, 8, 220, 22, 77);
    if (lit) {
      const int top = (y + 465) / kFileRow * kFileRow - y;
      for (int r = std::max(headerH, top); r < std::min(h, top + kFileRow); ++r)
        for (int x = 0; x < w; ++x) {
          uint8_t* p = &f.px[(size_t(r) * size_t(w) + size_t(x)) * 4];
          p[0] = uint8_t(std::min(255, int(p[0]) + 64));
          p[1] = uint8_t(std::min(255, int(p[1]) + 64));
          p[2] = uint8_t(std::min(255, int(p[2]) + 20));
        }
    }
    return f;
  };
  // Fails on nightly without #3510 (start=260, step=154 places at +466, 6 rows off).
  int wrong = 0;
  for (int start : {0, 260, 520}) {
    for (int step : {154, 173, 230, 304, 548, 584, 668, 720, 780}) {
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      tracker.addFrame(paint(start, true).view());
      const auto r = tracker.addFrame(paint(start + step, true).view());
      if (r.status != TrackStatus::Skipped && std::abs(int(r.position) - step) > 2) ++wrong;
    }
  }
  check("first step in a numbered list never joins look-alike rows wrongly", wrong == 0);
  // Ordinary non-repeating page scrolled quickly (leaving ~225 px overlap): same height.
  {
    const Buf page = makePage(760, 3200);
    MemoryCanvas canvas(760);
    ScrollTracker tracker(canvas);
    int placed = 0;
    for (int y : {0, 680, 1360, 2040}) {
      const auto r = tracker.addFrame(cropFrame(page, y, h).view());
      if (r.status == TrackStatus::Placed && r.position == y) ++placed;
    }
    const auto totals = tracker.finish();
    check("ordinary page scrolled quickly reaches full height", placed == 4 && totals.bottom - totals.top == 2040 + h);
  }
  // Down and straight back up in one capture on an ordinary page with a header.
  {
    const Buf page = makePage(760, 2400);
    MemoryCanvas canvas(760);
    ScrollTracker tracker(canvas);
    int revWrong = 0, revPlaced = 0;
    for (int y : {0, 180, 390, 620, 390, 180, 0}) {
      Buf f = cropFrame(page, y, h);
      fillRect(f, 0, 0, 760, headerH, 48, 52, 58);
      fillNoise(f, 16, 8, 220, 22, 77);
      const auto r = tracker.addFrame(f.view());
      if (r.status != TrackStatus::Skipped) {
        if (std::abs(int(r.position) - y) > 2) ++revWrong;
        else ++revPlaced;
      }
    }
    check("scroll down and straight back up stays accurate", revWrong == 0 && revPlaced == 7);
  }
}

// #3474: such a list looks the same again after two rows, one on each shade. A
// step of that size leaves it at rest but for the numbers.
void testNumberedFilesAtRest() {
  constexpr int w = 760, h = 860;
  const Buf files = makeFileList(w, 140), alike = makeFileList(w, 140, false);
  // Also over a status bar that isn't known to stay yet, with put.gd's own bar
  // in front of it, which is left out of the picture.
  for (bool status : {false, true})
    for (int step : {2, 4, 6, 26, 42}) {
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      if (status) tracker.setExcluded({w - 220, h - 34, 200, 30});
      int wrong = 0;
      const int far = 32 + step * kFileRow;
      for (int y : {0, 8, 32, far, far + 24, far + 65}) {
        Buf f = cropFrame(files, y, h);
        if (status) {
          fillRect(f, 0, h - 40, w, h, 60, 62, 66);
          fillNoise(f, 20, h - 28, 300, h - 12, 3);
          fillNoise(f, w - 220, h - 34, w - 20, h - 4, uint32_t(y));
        }
        const auto r = tracker.addFrame(f.view());
        wrong += r.status != TrackStatus::Skipped && r.position != y;
      }
      check("a list moved by some pairs of rows is not taken for one at rest", !wrong);
    }
  // At rest it stays at rest, whatever else changes there.
  const struct { const char* name; std::function<void(Buf&, int)> paint; } beside[] = {
      {"beside a clock", [](Buf& f, int i) { fillNoise(f, w - 90, h - 60, w - 10, h - 20, uint32_t(i)); }},
      {"beside a video", [](Buf& f, int i) { fillFilm(f, 330, 300, 570, 460, i); }},
      {"when its text is drawn anew", [](Buf& f, int i) {
         if (i > 2) std::replace(f.px.begin(), f.px.end(), uint8_t(230), uint8_t(210));
       }},
      {"with a row lit under the pointer", [](Buf& f, int i) {
         for (int y = (3 + i) * kFileRow; y < (4 + i) * kFileRow; ++y)
           for (int x = 0; x < w * 4; ++x)
             if (x % 4 != 3) f.px[size_t(y) * w * 4 + size_t(x)] = uint8_t(std::min(255, f.px[size_t(y) * w * 4 + size_t(x)] + 24));
       }}};
  for (const auto& b : beside)
    for (const Buf* page : {&files, &alike}) {
      if (page == &alike && &b == std::end(beside) - 1) continue;  // refused before, too: the light may as well have moved with the page
      MemoryCanvas canvas(w);
      ScrollTracker tracker(canvas);
      int skipped = 0, moved = 0;
      for (int i = 0; i < 8; ++i) {
        Buf f = cropFrame(*page, 0, h);
        b.paint(f, i);
        const auto r = tracker.addFrame(f.view());
        skipped += r.status == TrackStatus::Skipped;
        moved += r.position != 0;
      }
      check((std::string("a list at rest stays at rest ") + b.name).c_str(), !skipped && !moved);
    }
}

// #3588: the same list with something in the picture that stays while it moves.
// A plain Qt list lights the row under the pointer, and Dolphin has its places
// beside the files. Both hid that the list repeats, so that a move by some pairs
// of rows counted as standing still again, and those rows were missing.
void testNumberedFilesBehindWhatStays() {
  constexpr int w = 760, h = 860;
  const Buf files = makeFileList(w, 140);
  const auto light = [](Buf& f, int top, int bottom) {
    for (int y = std::max(0, top); y < std::min(f.h, bottom); ++y)
      for (int x = 0; x < f.w; ++x) {
        uint8_t* px = &f.px[(size_t(y) * size_t(f.w) + size_t(x)) * 4];
        for (int c = 0; c < 3; ++c) px[c] = uint8_t(std::min(255, px[c] + (c == 2 ? 20 : 48)));
      }
  };
  const auto panel = [](Buf& f) {
    for (int y = 0; y < f.h; ++y)
      std::memmove(&f.px[(size_t(y) * size_t(f.w) + 200) * 4], &f.px[size_t(y) * size_t(f.w) * 4], size_t(f.w - 200) * 4);
    fillRect(f, 0, 0, 200, f.h, 41, 44, 48);
    for (int i = 0; i < 24; ++i) fillNoise(f, 16, 14 + i * 34, 60 + (i * 53) % 110, 28 + i * 34, uint32_t(i + 1));
  };
  const auto wrongPlaces = [&](const std::vector<int>& places, const std::function<void(Buf&, int)>& paint, int high = 860) {
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    int wrong = 0;
    for (int y : places) {
      Buf f = cropFrame(files, y, high);
      paint(f, y);
      const auto r = tracker.addFrame(f.view());
      wrong += r.status != TrackStatus::Skipped && r.position != y;
    }
    return wrong;
  };
  // The pointer at 430 px, on whatever row lies there, or on one of the first or
  // the last.
  for (int at : {430, 20, 60, 800, 840}) {
    const auto lit = [&](Buf& f, int y) {
      const int top = (y + at) / kFileRow * kFileRow - y;
      light(f, top, top + kFileRow);
    };
    for (int rows : {2, 4, 6, 26})
      check("a list moved under a lit row is not taken for one at rest", !wrongPlaces({0, rows * kFileRow, 2 * rows * kFileRow}, lit));
    check("nor after a step that was refused", !wrongPlaces({0, 156, 312, 468, 624, 780}, lit));
  }
  // Any row lit, with fewer rows on screen, also where the two shades are equally
  // light and differ in their tint only.
  int tinted = 0;
  for (bool tint : {false, true})
    for (int high : {7 * kFileRow, 9 * kFileRow, 10 * kFileRow, 15 * kFileRow})
      for (int top = 0; top < high; top += kFileRow)
        check("nor is one with fewer rows on screen, whichever is lit", !wrongPlaces({0, 2 * kFileRow, 4 * kFileRow}, [&, top = top](Buf& f, int) {
          for (size_t p = 0; tint && p < f.px.size(); p += 4)
            if (f.px[p + 2] == 30 && f.px[p + 1] == 31) f.px[p] = 39, f.px[p + 1] = 23, f.px[p + 2] = 8, ++tinted;
          light(f, top, top + kFileRow);
        }, high));
  check("the tint was painted", tinted > 0);
  // Nor beside a panel, which is still the same. Either the numbers that changed
  // show that the list moved, or a frame was skipped, and the page may be anywhere.
  // The skipped one is as Dolphin draws it while it scrolls, with the icons a
  // pixel lower than their rows.
  for (int rows : {2, 4, 6, 26}) {
    const int far = rows * kFileRow;
    if (rows < 26) check("nor is a list beside a panel", !wrongPlaces({0, far, 2 * far}, [&](Buf& f, int) { panel(f); }));
    check("nor is one beside a panel once a frame was skipped",
          !wrongPlaces({0, 156, far, far + 156, 2 * far}, [&](Buf& f, int y) {
            for (int line = h - 1; line > 0 && y % far; --line)
              std::memcpy(&f.px[(size_t(line) * w + 80) * 4], &f.px[(size_t(line - 1) * w + 80) * 4], 24 * 4);
            panel(f);
          }));
  }

  // At rest it stays at rest. When Dolphin's smooth scroll ends, the icons settle
  // by part of a pixel in every row.
  const auto rests = [&](const Buf& page, const std::function<void(Buf&, int)>& paint) {
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    int moved = 0;
    for (int i = 0; i < 8; ++i) {
      Buf f = cropFrame(page, 0, h);
      paint(f, i);
      const auto r = tracker.addFrame(f.view());
      moved += r.status == TrackStatus::Skipped || r.position != 0;
    }
    return !moved;
  };
  const auto settle = [&](Buf& f, int i) {
    for (int top = 0; top + kFileRow <= f.h; top += kFileRow)
      for (int line : {3, 47}) {
        const int shade = f.px[(size_t(top + 2) * size_t(f.w) + 72) * 4], v = i % 2 ? (236 + shade) / 2 : line == 3 ? shade : 236;
        fillRect(f, 72, top + line, 106, top + line + 1, v, v, v);
      }
  };
  check("a list at rest stays at rest while its icons settle", rests(files, settle));
  check("also beside a panel", rests(files, [&](Buf& f, int i) { settle(f, i); panel(f); }));
  // A table whose numbers change in every row, each beside a name of its own.
  for (int end : {330, 518})
    check("and so does a table whose numbers change", rests(makeFileList(w, 140, false), [&](Buf& f, int i) {
      for (int row = 0; row * kFileRow < f.h; ++row) {
        fillNoise(f, 118, row * kFileRow + 18, end, row * kFileRow + 34, uint32_t(row + 1));
        fillNoise(f, 540, row * kFileRow + 18, 564, row * kFileRow + 34, uint32_t(100 * i + row + 50));
      }
    }));
  // Also where put.gd's own bar stood in front of it and is gone.
  {
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    int moved = 0;
    for (int i = 0; i < 8; ++i) {
      Buf f = cropFrame(makeFileList(w, 140, false), 0, h);
      for (int row = 0; row * kFileRow < h; ++row) {
        fillNoise(f, 118, row * kFileRow + 18, 240, row * kFileRow + 34, uint32_t(row + 1));
        fillNoise(f, 540, row * kFileRow + 18, 548, row * kFileRow + 34, uint32_t(100 * i + row + 50));
      }
      const int bar = i % 2 ? 20 : 480;
      tracker.setExcluded({bar, h - 120, 260, 100});
      fillRect(f, bar, h - 120, bar + 260, h - 20, 40, 42, 46);
      const auto r = tracker.addFrame(f.view());
      moved += r.status == TrackStatus::Skipped || r.position != 0;
    }
    check("and when put.gd's bar moves in front of it", !moved);
  }
}

// #3650: the row under a resting pointer is lit, so where it lies the list is not the
// same in two pictures, nor where the pointer's row was before. The step the list moved
// by then fitted worse than one that leaves both of them out, and was refused.
struct RestingPointerList {
  static constexpr int w = 760, h = 860, rows = 140;
  Buf numbered = makeFileList(w, rows), alike = makeFileList(w, rows, false);
  // Names that differ in more than a digit, and a list in which four rows of five are
  // the same.
  Buf named = numbered, few = alike;
  // A notch is three rows in a Qt list, and Dolphin takes some pictures for each.
  std::vector<int> notches, back, smooth{0}, pairs;

  RestingPointerList() {
    for (int r = 0; r < rows; ++r) {
      fillNoise(named, 118, r * kFileRow + 20, 154, r * kFileRow + 33, uint32_t(r + 1));
      const size_t row = size_t(w) * size_t(kFileRow) * 4;
      if (r % 5 == 0) std::memcpy(&few.px[size_t(r) * row], &numbered.px[size_t(r) * row], row);
    }
    for (int i = 0; i < 12; ++i) {
      notches.push_back(i * 3 * kFileRow);
      back.push_back((11 - i) * 3 * kFileRow);
      pairs.push_back(i * 2 * kFileRow);
      for (int part : {8, 32, 72, 116, 144, 156}) smooth.push_back(i * 156 + part);
    }
  }

  // Every second row darker or lighter: on one shade, and on two that are far apart.
  static Buf shaded(const Buf& list, int by) {
    Buf out = list;
    for (size_t p = 0; p < list.px.size(); p += 4)
      if (list.px[p + 2] == 30 && list.px[p + 1] == 31)
        for (int c = 0; c < 3; ++c) out.px[p + c] = uint8_t(list.px[p + c] + by);
    return out;
  }

  static void light(Buf& f, int top) {
    for (int y = std::max(0, top); y < std::min(f.h, top + kFileRow); ++y)
      for (int x = 0; x < f.w; ++x) {
        uint8_t* px = &f.px[(size_t(y) * size_t(f.w) + size_t(x)) * 4];
        for (int c = 0; c < 3; ++c) px[c] = uint8_t(std::min(255, px[c] + (c == 2 ? 20 : 48)));
      }
  }

  struct Walk {
    int placed = 0, rested = 0, wrong = 0;
  };

  // The page at each place, with the row under a pointer at `at` lit, if any. With
  // `late`, auto-scroll turned the wheel and says how far, but for that many pixels.
  static Walk walk(const Buf& page, const std::vector<int>& places, int at, std::optional<int> late = {},
                   const std::function<void(Buf&, int)>& paint = {}) {
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    Walk seen;
    int before = places.front(), i = 0;
    long long was = 0;
    for (int y : places) {
      Buf f = cropFrame(page, y, h);
      if (at >= 0) light(f, (y + at) / kFileRow * kFileRow - y);
      if (paint) paint(f, i);
      const auto r = tracker.addFrame(f.view(), late && i ? TrackerHint{true, y - before - *late, 40} : TrackerHint{});
      ++i;
      if (r.status == TrackStatus::Skipped) continue;
      ++(r.position - was == y - before ? seen.placed : r.status == TrackStatus::NoMovement ? seen.rested : seen.wrong);
      before = y;
      was = r.position;
    }
    return seen;
  }

  static bool all(const Walk& seen, const std::vector<int>& places) {
    return seen.placed == int(places.size()) && !seen.rested && !seen.wrong;
  }
};

void testListUnderRestingPointerSmooth() {
  const RestingPointerList list;
  for (int at : {20, 60, 430, 800, 840})
    for (int by : {0, -8, 40}) {
      const RestingPointerList::Walk seen = RestingPointerList::walk(RestingPointerList::shaded(list.named, by), list.smooth, at);
      check("a list is joined nowhere else with the pointer resting on a row", !seen.wrong && !seen.rested);
      // Between two rows such a short name may look too much like the next one.
      if (at < 430) check("and it is followed", RestingPointerList::all(seen, list.smooth));
    }
}

void testListUnderRestingPointerSteps() {
  const RestingPointerList list;
  for (int at : {20, 60, 430, 800, 840})
    for (const auto* places : {&list.notches, &list.back})
      for (int by : {0, -8, 40}) {
        const RestingPointerList::Walk seen = RestingPointerList::walk(RestingPointerList::shaded(list.named, by), *places, at);
        check("a list is joined nowhere else with the pointer resting on a row", !seen.wrong && !seen.rested);
        check("and it is followed", RestingPointerList::all(seen, *places));
      }
  // A digit that changes says less: put.gd may lose such a list, but joins it nowhere
  // else. Nor does a selected row, which is lit, too, and moves with the list.
  Buf selected = list.named;
  RestingPointerList::light(selected, 14 * kFileRow);
  RestingPointerList::light(selected, 30 * kFileRow);
  check("a selected row that moves with the list changes nothing",
        RestingPointerList::all(RestingPointerList::walk(selected, list.notches, -1), list.notches));
  // Also while a caret blinks beside it.
  const auto caret = [](Buf& f, int i) {
    if (i % 2) fillRect(f, 420, 300, 422, 318, 236, 236, 236);
  };
  check("nor beside a caret that blinks",
        RestingPointerList::all(RestingPointerList::walk(selected, list.notches, -1, {}, caret), list.notches));
  check("nor when it scrolls smoothly", !RestingPointerList::walk(selected, list.smooth, -1, {}, caret).wrong);
  for (int at : {20, 430, 840})
    for (int late : {0, 30})
      check("auto-scroll follows a list under a resting pointer",
            RestingPointerList::all(RestingPointerList::walk(list.named, list.notches, at, late), list.notches));
  // The page is found again after a picture of something else.
  const auto hidden = [&](Buf& f, int i) {
    if (i == 5) f = cropFrame(makeProse(RestingPointerList::w, RestingPointerList::h), 0, RestingPointerList::h);
  };
  for (int at : {20, 430, 840})
    for (int by : {0, -8, 40}) {
      const RestingPointerList::Walk seen =
          RestingPointerList::walk(RestingPointerList::shaded(list.named, by), list.notches, at, {}, hidden);
      check("nor is it lost after a picture of something else",
            seen.placed == int(list.notches.size()) - 1 && !seen.rested && !seen.wrong);
    }
  for (int at : {20, 430, 840}) {
    for (const auto* places : {&list.notches, &list.back, &list.smooth, &list.pairs}) {
      const RestingPointerList::Walk digits = RestingPointerList::walk(list.numbered, *places, at);
      check("nor is a list of numbers joined anywhere else", !digits.wrong && !digits.rested);
    }
    check("nor is one with rows that are nearly all the same", !RestingPointerList::walk(list.few, list.notches, at).wrong);
  }
}

// A timeline: every box has the same bar across its top, then one to four
// lines of its own.
Buf makeTimeline(int w, int h) {
  constexpr int bar = 80;
  Buf page{w, h, std::vector<uint8_t>(size_t(w) * size_t(h) * 4, 255)}, head{w, bar, std::vector<uint8_t>(size_t(w) * bar * 4, 255)};
  fillNoise(head, 32, 0, w - 32, bar, 9);
  const Buf prose = makeProse(w, h);
  uint32_t random = 1;
  for (int y = 0; y + bar + 118 < h;) {
    random = random * 1103515245u + 12345u;
    const int lines = 22 * (1 + int((random >> 16) % 4));
    std::memcpy(&page.px[size_t(y) * size_t(w) * 4], head.px.data(), head.px.size());
    std::memcpy(&page.px[size_t(y + bar + 10) * size_t(w) * 4], &prose.px[size_t(y + bar + 10) * size_t(w) * 4], size_t(lines) * size_t(w) * 4);
    y += bar + lines + 30;
  }
  return page;
}

struct Captured {
  TrackTotals totals;
  std::vector<TrackResult> results;
};

// firstLate: the first frame's time is that much later than its turn.
Captured captureAll(const std::vector<Buf>& frames, const std::vector<TrackerHint>& hints = {}, TrackerRect excluded = {}, bool atRest = true,
                    long long firstLate = 0) {
  MemoryCanvas canvas(frames.front().w);
  ScrollTracker tracker(canvas);
  tracker.setExcluded(excluded);
  Captured c;
  long long at = 0;
  for (size_t i = 0; i < frames.size(); ++i)
    c.results.push_back(tracker.addFrame(frames[i].view(), i < hints.size() ? hints[i] : TrackerHint{}, (at += 100) + (i ? 0 : firstLate)));
  // Done takes the screen once more, a second later.
  if (atRest) c.results.push_back(tracker.addFrame(frames.back().view(), {}, at + 1000));
  c.totals = tracker.finish();
  return c;
}

void checkNoMismatch(const char* name, const Captured& c, int placedAtLeast) {
  check(name, c.totals.mismatched == 0);
  if (c.totals.mismatched) std::fprintf(stderr, "  mismatched %d\n", c.totals.mismatched);
  // The control says nothing when the frames were not followed.
  const auto last = c.results.back().status;
  check((std::string(name) + ": followed").c_str(),
        c.totals.placed >= placedAtLeast && (last == TrackStatus::Placed || last == TrackStatus::NoMovement));
}

void testImageMismatch() {
  {
    // #2828: a notification card over the page's corner, steps of 80 pixels.
    // Every frame looks half still, so none is placed, and the image keeps
    // the first screen only.
    const Buf page = makeStripedRows(1280, 40);
    std::vector<Buf> frames;
    for (int y = 0; y <= 800; y += 80) {
      frames.push_back(cropFrame(page, y, 800));
      fillRect(frames.back(), 975, 0, 1280, 92, 24, 24, 37);
      fillNoise(frames.back(), 990, 20, 1270, 60, 7);
    }
    const Captured c = captureAll(frames);
    check("#2828 the image kept its first screen", c.totals.bottom - c.totals.top == 800);
    check("#2828 the last screen is not in the image", c.totals.mismatched >= 1);
    // A live capture gives its first frame the time at which it starts to
    // follow; the second can have come before that.
    const Captured early = captureAll({frames[0], frames[1]}, {}, {}, true, 400);
    check("one step taken for standing still", early.totals.bottom - early.totals.top == 800);
    check("a first frame with a later time than the second hides nothing", early.totals.mismatched >= 1);
  }
  {
    // #2819: the same rows between a header and a footer that stay.
    const Buf page = makeStripedRows(1280, 40);
    std::vector<Buf> frames;
    for (int y : {0, 80, 160, 240, 320, 240, 160, 240, 320, 400, 480, 560, 640, 720, 800, 880}) {
      Buf f = cropFrame(page, y, 720);
      const Buf body = cropFrame(page, y, 640);
      std::memcpy(&f.px[size_t(40) * size_t(f.w) * 4], body.px.data(), body.px.size());
      fillRect(f, 0, 0, f.w, 40, 41, 64, 99);
      fillRect(f, 0, 680, f.w, 720, 43, 99, 64);
      fillNoise(f, 24, 10, 180, 30, 1);
      fillNoise(f, 24, 690, 180, 710, 2);
      frames.push_back(std::move(f));
    }
    const Captured c = captureAll(frames);
    check("#2819 the image is short", c.totals.bottom - c.totals.top < 1600);
    check("#2819 the last screen is not in the image", c.totals.mismatched >= 1);
  }

  constexpr int W = 800, H = 600;
  const Buf prose = makeProse(W, 4400);
  const auto at = [&](double y) { return cropFrameFractional(prose, y, H); };
  using Hints = std::vector<TrackerHint>;
  {
    // Rows 2700 to 3300 look like rows 1200 to 1800. The page jumps from the
    // first to the second while the wheel told of 120 pixels, and everything
    // on the screen agrees; only on the way back up do other rows come. The
    // last frame shows rows the image has not, so Done finds nothing.
    Buf page = prose;
    std::memcpy(&page.px[size_t(2700) * W * 4], &page.px[size_t(1200) * W * 4], size_t(600) * W * 4);
    std::vector<Buf> frames;
    Hints hints;
    int y = 0;
    const auto go = [&](int step, int told) {
      y += step;
      frames.push_back(cropFrame(page, y, H));
      hints.push_back({true, told, 4});
    };
    go(0, 0);
    for (int i = 0; i < 10; ++i) go(120, 120);
    go(1620, 120);
    for (int i = 0; i < 8; ++i) go(-120, -120);
    const Captured c = captureAll(frames, hints);
    check("a jump to rows that look alike is joined 1,500 pixels short", c.results[11].position == 1320);
    check("a wrong join shows on the way back", c.totals.mismatched >= 1);
  }

  {
    // #3006: the page moves on by more than the screen between two frames, and
    // boxes that look alike fit at another place. Nothing on the way down shows
    // it later, so the step itself is doubted.
    const Buf page = makeTimeline(W, 4600);
    for (const int from : {990, 2150}) {
      std::vector<Buf> f;
      for (const int y : {from - 600, from - 400, from - 200, from, from + 700, from + 800}) f.push_back(cropFrame(page, y, H));
      const Captured c = captureAll(f);
      const TrackResult& jump = c.results[4];
      check("a jump past the screen is refused, or the capture warns",
            jump.status != TrackStatus::Placed || jump.position == 1300 || c.totals.mismatched >= 1);
    }
  }
  {
    // #3006: after a jump past the screen, the store lookup must not accept a
    // match whose only written overlap is a narrow strip at the store's edge
    // while the latest frame's still-pending rows disagree.
    Buf page = prose;
    std::memcpy(&page.px[size_t(2600) * W * 4], &page.px[size_t(1700) * W * 4], size_t(100) * W * 4);
    std::vector<Buf> f;
    for (const int y : {0, 400, 800, 1200, 1600, 2600, 2800, 3000}) f.push_back(cropFrame(page, y, H));
    const Captured c = captureAll(f, {}, {}, false);
    const TrackResult& jump = c.results[5];
    check("a store lookup over a narrow written strip is refused when pending rows disagree",
          jump.status == TrackStatus::Skipped && c.results.back().state == TrackState::Lost);
  }
  {
    // #3006: a repeating table whose right column differs across copies. After
    // a jump past the screen, whole left bands agree while the right column
    // disagrees; because the agreeing content repeats in the store, the step is
    // doubted.
    Buf page = prose;
    for (const int dst : {850, 1300})
      for (int r = 0; r < 370; ++r)
        std::memcpy(&page.px[size_t(dst + r) * W * 4], &page.px[size_t(200 + r) * W * 4], size_t(680) * 4);
    std::vector<Buf> f;
    for (const int y : {0, 200, 400, 600, 1300, 1500}) f.push_back(cropFrame(page, y, H));
    const Captured c = captureAll(f, {}, {}, false);
    const TrackResult& jump = c.results[4];
    check("a jump onto a repeating table copy with a differing column warns or is refused",
          jump.status != TrackStatus::Placed || c.totals.mismatched >= 1);
    // Control: on a unique page, a real step beside a changed right-side box stays silent.
    Buf ctrlPage = prose;
    std::vector<Buf> ctrl;
    for (const int y : {0, 200, 400, 600}) ctrl.push_back(cropFrame(ctrlPage, y, H));
    for (int r = 0; r < 200; ++r)
      std::memcpy(&ctrlPage.px[(size_t(850 + r) * W + 720) * 4], &prose.px[(size_t(2900 + r) * W + 720) * 4],
                  size_t(768 - 720) * 4);
    for (const int y : {850, 1050}) ctrl.push_back(cropFrame(ctrlPage, y, H));
    checkNoMismatch("a real step beside a changed right column on a unique page", captureAll(ctrl, {}, {}, false), 6);
  }

  // Good captures say nothing.
  {
    std::vector<Buf> f;
    for (int y = 0; y <= 1200; y += 120) f.push_back(at(y));
    for (int y = 1080; y >= 240; y -= 120) f.push_back(at(y));
    for (int y = 360; y <= 1560; y += 120) f.push_back(at(y));
    checkNoMismatch("text scrolled down, up and down again", captureAll(f), 30);
  }
  for (const bool fractional : {false, true}) {
    // The second time over, the text is drawn with other smoothing (#1764);
    // GTK at 125% scrolls by parts of a pixel too.
    std::vector<Buf> f;
    for (int i = 0; i <= 8; ++i) f.push_back(at(fractional ? 66.4963534661658 * i : 80 * i));
    for (int i = 8; i >= 2; --i) f.push_back(rerasterizeGtkFractional(at(fractional ? 66.4963534661658 * i : 80 * i)));
    checkNoMismatch(fractional ? "text at 125%, drawn with other smoothing" : "text drawn with other smoothing", captureAll(f),
                    fractional ? 7 : 14);
  }
  {
    std::vector<Buf> f(3, at(0));
    checkNoMismatch("one screen, nothing moved", captureAll(f), 1);
    for (size_t i = 0; i < f.size(); ++i) fillRect(f[i], 400, 300, 402, 320, i % 2 ? 0 : 255, i % 2 ? 0 : 255, i % 2 ? 0 : 255);
    checkNoMismatch("a caret that blinks", captureAll(f), 1);
  }
  // A film that plays on while the page rests (#1537): over 60 % of the
  // screen, and over four fifths of its height (short films, #2510).
  for (const bool tall : {false, true}) {
    std::vector<Buf> f;
    Hints told;
    const auto shot = [&](int y, int step) {
      told.push_back({true, step, 4});
      f.push_back(at(y));
      fillFilm(f.back(), tall ? 200 : 60, 40 - y, tall ? 600 : 740, (tall ? 525 : 460) - y, int(f.size()));
    };
    for (int i = 0; i < 10; ++i) shot(0, 0);
    checkNoMismatch(tall ? "a tall film, one screen" : "a film, one screen", captureAll(f, told, {}, false), 1);
    if (tall) continue;  // scrolled, it is lost: nothing to compare
    for (int y = 40; y <= 200; y += 40) shot(y, 40);
    for (int i = 0; i < 10; ++i) shot(200, 0);
    checkNoMismatch("a film, several screens", captureAll(f, told, {}, false), 2);
  }
  // Copies `h` rows of the page from y1 on over the frame at (x, y0).
  const auto paste = [&](Buf& f, int x, int y0, int w, int h, int y1) {
    for (int r = 0; r < h; ++r)
      std::memcpy(&f.px[(size_t(y0 + r) * W + size_t(x)) * 4], &prose.px[(size_t(y1 + r) * W + size_t(x)) * 4], size_t(w) * 4);
  };
  {
    std::vector<Buf> f;
    for (int i = 0; i < 6; ++i) {
      f.push_back(at(0));
      paste(f.back(), 120, 100, 460, 400, 2000 + 30 * i);
    }
    checkNoMismatch("an area that scrolls inside the page", captureAll(f), 1);
  }
  {
    // A side bar half as fast as the page, and one that stays while the page
    // has moved only once.
    std::vector<Buf> f;
    Hints told;
    for (int i = 0; i <= 16; ++i) {
      const int y = 80 * (i <= 8 ? i : 16 - i);
      f.push_back(at(y));
      paste(f.back(), 0, 0, 120, H, 2000 + y / 2);
      told.push_back({true, i == 0 ? 0 : i <= 8 ? 80 : -80, 4});
    }
    checkNoMismatch("a side bar at its own pace", captureAll(f, told), 9);
    f.assign({at(0), at(120), at(120)});
    for (Buf& b : f) paste(b, 0, 0, 120, H, 2000);
    checkNoMismatch("a side bar that stays, after one step", captureAll(f, {{true, 0, 4}, {true, 120, 4}, {true, 0, 4}}), 2);
    // One that jumps to another place after the page has come to rest.
    f.clear();
    told.clear();
    for (int i = 0; i <= 8; ++i) {
      f.push_back(at(120 * std::min(i, 6)));
      paste(f.back(), 0, 0, 240, H, i <= 7 ? 2000 + 40 * i : 2900);
      told.push_back({true, i == 0 || i > 6 ? 0 : 120, 4});
    }
    checkNoMismatch("a side bar that jumps on alone", captureAll(f, told), 6);
  }
  {
    // A picture that loads after its rows were passed.
    std::vector<Buf> f;
    const auto shot = [&](int y, bool loaded) {
      f.push_back(at(y));
      if (loaded) fillNoise(f.back(), 100, 700 - y, 500, 880 - y, 3);
      else fillRect(f.back(), 100, 700 - y, 500, 880 - y, 235, 235, 235);
    };
    for (int y = 0; y <= 1080; y += 120) shot(y, false);
    for (int y = 960; y >= 240; y -= 120) shot(y, true);
    checkNoMismatch("a picture that loads late", captureAll(f), 16);
  }
  // Steps of 40 to 60% of the screen past films, past films beside
  // advertisements, and past films above a bar that stays: the films differ
  // from frame to frame, the bar covers other rows, all around them agrees.
  enum class Beside { Nothing, Adverts, Bar };
  for (const Beside beside : {Beside::Nothing, Beside::Adverts, Beside::Bar}) {
    const Buf longer = makeProse(W, 2200);
    const bool adverts = beside == Beside::Adverts;
    std::vector<Buf> f;
    for (const int y : {0, 100, 220, 330, 655, 964, 1213, 1544}) {
      f.push_back(cropFrame(longer, y, H));
      const int n = int(f.size());
      for (int top = 300 - y; top < H; top += 900) {
        fillFilm(f.back(), adverts ? 100 : 200, top, adverts ? 500 : 600, top + 225, n);
        if (adverts) fillNoise(f.back(), 640, top, 790, top + 250, uint32_t(n / 3));
      }
      if (beside == Beside::Bar) fillNoise(f.back(), 0, H - 120, W, H, 77);
    }
    const char* name = adverts ? "films and advertisements passed in big steps" : beside == Beside::Bar ? "films above a bar passed in big steps" : "films passed in big steps";
    checkNoMismatch(name, captureAll(f, {}, {}, false), 8);
  }
  {
    // A header that shrinks once the page has moved.
    std::vector<Buf> f;
    for (int i = 0; i <= 14; ++i) {
      const int y = 80 * (i <= 9 ? i : 18 - i), h = i <= 9 ? std::max(48, 128 - y) : 48;
      f.push_back(at(y));
      fillRect(f.back(), 0, 0, W, h, 30, 40, 60);
      fillNoise(f.back(), 40, h - 36, 400, h - 12, 5);
    }
    checkNoMismatch("a header that shrinks", captureAll(f), 13);
  }
  {
    // The page's end shows nothing.
    Buf page = prose;
    fillRect(page, 0, 1100, W, page.h, 255, 255, 255);
    std::vector<Buf> f;
    for (int y = 0; y <= 1000; y += 100) f.push_back(cropFrame(page, y, H));
    checkNoMismatch("a blank end", captureAll(f), 10);
  }
  {
    // put.gd's own bar inside the region, its counter running.
    std::vector<Buf> f;
    for (const int y : {0, 120, 240, 360, 480, 360, 240, 360, 360}) {
      f.push_back(at(y));
      fillNoise(f.back(), 480, 0, W, H, uint32_t(f.size()));
    }
    checkNoMismatch("the bar inside the region", captureAll(f, {}, {480, 0, W - 480, H}), 7);
  }
}

// #3719 / #3657: pages whose background changes colour on the way down.
// When fixed bars or floating controls in the opening colour cause finish() to
// paint wrong-colour blocks or holes in the switched section, totals.mismatched
// warns; clean colour switches, contrasting cards, dark footers and sidebars do
// not.
void testColourSwitchWarning() {
  constexpr int W = 800, H = 600, kTurn = 2200, kEnd = 5200;
  constexpr uint32_t kWhite = 0xffffff, kBlack = 0x000001, kTeal = 0x1a6b70;
  constexpr uint32_t kLight = 0xebebeb, kDark = 0x191919;
  const auto paintBox = [](Buf& b, int x0, int y0, int x1, int y1, uint32_t rgb) {
    fillRect(b, x0, y0, x1, y1, uint8_t(rgb & 0xff), uint8_t((rgb >> 8) & 0xff), uint8_t((rgb >> 16) & 0xff));
  };
  const auto drawLetters = [&](Buf& b, int x0, int y0, const std::string& s, uint32_t rgb, int w, int h) {
    int x = x0;
    for (unsigned char ch : s) {
      if (ch != ' ') {
        const uint32_t seed = ch * 2654435761u;
        for (int dy = 0; dy < h; ++dy)
          for (int dx = 0; dx < w - 1; ++dx)
            if (((seed >> ((dy * 5 + dx) % 29)) & 3) == 0 || dx == 0 || dy == 0 || dy == h - 1)
              paintBox(b, x + dx, y0 + dy, x + dx + 1, y0 + dy + 1, rgb);
      }
      x += w + 2;
    }
  };
  const auto ink = [&](uint32_t on) { return (on & 0xff) > 0x80 ? kDark : kLight; };

  struct Case {
    const char* name;
    uint32_t first, second, card, header, foot, button;
    bool lateFoot = false;
    int turnAt = kTurn;
    int sidebarW = 0;
    uint32_t sidebarCol = 0;
    std::vector<int> steps;
    bool expectWarn = false;
    int inset = 0;
  };
  const auto run = [&](const Case& tc) {
    static const char* const words[] = {"lantern", "morning", "wooden", "garden", "ladder", "button", "silver",
                                        "quiet",   "sandy",   "stone",  "kettle", "beach",  "copper", "paper"};
    std::mt19937 any(3657);
    const auto prose = [&](Buf& b, int x, int y, int count, uint32_t on, int letter) {
      std::string text = std::to_string(100 + any() % 900) + " ";
      for (int k = 0; k < count; ++k) text += std::string(words[any() % 14]) + " ";
      drawLetters(b, x, y, text, ink(on), letter, letter + letter / 2);
    };
    const int xStart = std::max(std::max(80, tc.sidebarW + 24), tc.inset + 24);
    Buf page{W, kEnd, std::vector<uint8_t>(size_t(W) * kEnd * 4, 255)};
    paintBox(page, 0, 0, W, kEnd, tc.first);
    paintBox(page, tc.inset, tc.turnAt, W - tc.inset, kEnd, tc.second);
    for (int y = 40, k = 0; y < kEnd - 60; ++k) {
      const uint32_t on = y < tc.turnAt ? tc.first : tc.second;
      if (tc.first != tc.second && y < tc.turnAt && y > tc.turnAt - 120) {
        y = tc.turnAt + 24;
        continue;
      }
      prose(page, xStart, y, 2 + k % 2, on, 16);
      y += 50;
      for (int n = 2 + k * 3 % 5; n > 0 && y < kEnd - 40; --n, y += 24) prose(page, xStart, y, 6 + n % 3, on, 8);
      y += 30 + k * 37 % 90;
      if (tc.card && tc.card != on && y < kEnd - 560 && (y >= tc.turnAt || y + 280 < tc.turnAt)) {
        paintBox(page, xStart, y, 720, y + 240, tc.card);
        prose(page, xStart + 20, y + 20, 3, tc.card, 16);
        for (int n = 0; n < 6; ++n) prose(page, xStart + 20, y + 60 + 26 * n, 8, tc.card, 8);
        y += 280;
      }
    }
    const auto makeBar = [&](int h, uint32_t on, bool top) {
      Buf b{W, h, std::vector<uint8_t>(size_t(W) * size_t(h) * 4, 255)};
      paintBox(b, 0, 0, W, h, on);
      if (h > 90)
        for (int n = 0; n < 3; ++n) prose(b, 60, 20 + 34 * n, 6, on, 8);
      else
        prose(b, 60, h / 2 - 6, 4, on, 8);
      paintBox(b, 620, h / 2 - 16, 740, h / 2 + 16, 0x3366cc);
      paintBox(b, 0, top ? h - 1 : 0, W, top ? h : 1, (on & 0xff) > 0x80 ? 0xd7d7d7 : 0x3c3c3c);
      return b;
    };
    const Buf header = tc.header ? makeBar(60, tc.header, true) : Buf{};
    const Buf foot = tc.foot ? makeBar(130, tc.foot, false) : Buf{};
    Buf sidebar;
    if (tc.sidebarW > 0) {
      sidebar = Buf{tc.sidebarW, H, std::vector<uint8_t>(size_t(tc.sidebarW) * H * 4, 255)};
      paintBox(sidebar, 0, 0, tc.sidebarW, H, tc.sidebarCol);
      for (int y = 40; y < H - 40; y += 36) prose(sidebar, 16, y, 2, tc.sidebarCol, 8);
    }
    std::vector<Buf> frames;
    for (int y = 0, n = 0;; ++n) {
      Buf f = cropFrame(page, y, H);
      if (tc.sidebarW > 0)
        for (int r = 0; r < H; ++r)
          std::memcpy(&f.px[size_t(r) * W * 4], &sidebar.px[size_t(r) * size_t(tc.sidebarW) * 4], size_t(tc.sidebarW) * 4);
      if (tc.header) std::memcpy(f.px.data(), header.px.data(), header.px.size());
      if (tc.foot && (!tc.lateFoot || y >= kEnd * 2 / 5))
        std::memcpy(&f.px[size_t(H - 130) * W * 4], foot.px.data(), foot.px.size());
      if (tc.button) {
        paintBox(f, 670, 546, 780, 580, tc.button);
        drawLetters(f, 690, 556, "Ask us", ink(tc.button), 12, 14);
      }
      frames.push_back(std::move(f));
      if (y == kEnd - H) break;
      y = std::min(kEnd - H, y + tc.steps[size_t(n) % tc.steps.size()]);
    }
    MemoryCanvas canvas(W);
    ScrollTracker tracker(canvas);
    Captured c;
    long long at = 0;
    for (const Buf& f : frames) c.results.push_back(tracker.addFrame(f.view(), {}, at += 100));
    c.totals = tracker.finish();
    const auto image = canvas.image(0, kEnd);
    const int cStart = (tc.sidebarW + 7) / 8;
    int wrongCells = 0;
    for (int y = H; y < kEnd - H; ++y)
      for (int col = cStart; col < W / 8; ++col) {
        bool same = true;
        for (int x = col * 8; x < col * 8 + 8 && same; ++x)
          for (size_t ch = 0; ch < 3; ++ch)
            if (std::abs(int(image[(size_t(y) * W + size_t(x)) * 4 + ch]) - int(page.px[(size_t(y) * W + size_t(x)) * 4 + ch])) > 24)
              same = false;
        wrongCells += !same;
      }
    if (tc.expectWarn) {
      check((std::string(tc.name) + ": image damaged").c_str(), wrongCells >= 100);
      check(tc.name, c.totals.mismatched >= 1);
      if (c.totals.mismatched == 0 || wrongCells < 100)
        std::fprintf(stderr, "  %s: wrongCells=%d mismatched=%d\n", tc.name, wrongCells, c.totals.mismatched);
    } else {
      check((std::string(tc.name) + ": image clean").c_str(), wrongCells < 64);
      if (wrongCells >= 64) std::fprintf(stderr, "  %s: unexpected wrongCells=%d\n", tc.name, wrongCells);
      checkNoMismatch(tc.name, c, int(frames.size()) / 2);
    }
  };

  const std::vector<int> slow{23, 31, 27, 36}, mid{90, 71, 104, 83};
  // A colour switch that does not reach both page edges leaves the outer
  // margins on the old colour, so fixed bars can still leave wrong-colour fills
  // inside the switched interior and the warning must fire.
  run({"colour switch: white margins around a black body with fixed white bars warns", kWhite, kBlack, 0, kWhite, kWhite, 0, false, kTurn, 0, 0, mid, true, 48});

  // Full-width colour switches repaired by #3657 and other clean captures must stay quiet.
  run({"colour switch: white to black with fixed white bars stays quiet", kWhite, kBlack, 0, kWhite, kWhite, 0, false, kTurn, 0, 0, mid, false});
  run({"colour switch: black to white with fixed black bars stays quiet", kBlack, kWhite, 0, kBlack, kBlack, 0, false, kTurn, 0, 0, mid, false});
  run({"colour switch: white to black with late white banner stays quiet", kWhite, kBlack, 0, 0, kWhite, 0, true, kTurn, 0, 0, mid, false});
  run({"colour switch: white to black with white bar and dark button stays quiet", kWhite, kBlack, 0, kWhite, 0, kBlack, false, kTurn, 0, 0, slow, false});
  run({"colour switch: white to black with no fixed bars stays quiet", kWhite, kBlack, 0, 0, 0, 0, false, kTurn, 0, 0, mid, false});
  run({"colour switch: white to black with white bars at slow steps stays quiet", kWhite, kBlack, 0, kWhite, kWhite, 0, false, kTurn, 0, 0, slow, false});
  run({"colour switch: white page with contrasting cards and late banner stays quiet", kWhite, kWhite, kTeal, 0, kTeal, 0, true, kTurn, 0, 0, mid, false});
  run({"colour switch: white page with dark footer in last half-screen stays quiet", kWhite, kBlack, 0, kWhite, kWhite, 0, false, kEnd - 240, 0, 0, mid, false});
  run({"colour switch: white to black beside a static light sidebar stays quiet", kWhite, kBlack, 0, 0, 0, 0, false, kTurn, 180, kWhite, mid, false});
  run({"colour switch: dark hero to white body with dark cards and white header stays quiet", kBlack, kWhite, kBlack, kWhite, 0, 0, false, 1200, 0, 0, mid, false});
}

// #2708: repeat.html in Firefox at 100% on Fedora 44 GNOME. Each case is a
// recorded stretch of a live capture (true page rows, hints and times), its
// frames composed from the recorded rows. Page rows 80 pixels apart differ
// only in their numbers, most of which lie in the side margin.
void testRepeatPageAliases() {
  const auto isAt = [](const TrackResult& r, int offset) {
    return r.status == TrackStatus::Skipped || (r.status == TrackStatus::Placed && r.offset == offset);
  };
  {
    // The page moved 1 pixel while the hint summed three notches (Firefox had
    // barely started): nightly placed the frame 401 pixels on at 0.993 of its
    // cells by the hint, against the true place that agreed in every cell.
    const std::vector<RepeatStep> steps = {
        {934, {true, 117, 45, 132, 3}, 156586}, {934, {true, 0, 4}, 156702},
        {934, {true, 71, 29}, 156862},          {934, {true, 136, 52, 132, 3}, 157057},
        {934, {true, 74, 30, 132, 3}, 157163},  {935, {true, 46, 20, 132, 3}, 157228}};
    const auto r = trackRepeat(steps);
    check("repeat page: late start not placed on a look-alike", isAt(r.back(), 1));
  }
  {
    // After two refused frames the page was 660 pixels on; nightly found it
    // again in the image 260 on at 0.989, by the hint.
    const std::vector<RepeatStep> steps = {
        {142, {true, 6, 10}, 291354},
        {142, {true, 59, 63}, 291743},
        {142, {true, 0, 4}, 291799, true},
        {142, {true, 10, 7}, 291857},
        {142, {true, 9, 7, 132, 3}, 291890},
        {142, {true, 23, 12, 132, 3}, 291974},
        {142, {true, 9, 7, 132, 3}, 292006},
        {142, {true, 18, 10, 132, 3}, 292071},
        {782, {true, 66, 27, 132, 3}, 292308},
        {802, {true, 16, 10, 132, 3}, 292365},
        {802, {true, 23, 12, 132, 3}, 292450},
        {802, {true, 16, 10, 132, 3}, 292507}};
    const auto r = trackRepeat(steps);
    bool aliased = false;
    for (size_t i = 1; i < r.size(); ++i)
      if (r[i].status == TrackStatus::Placed && r[i].position != steps[i].pageY - steps[0].pageY) aliased = true;
    check("repeat page: not found again on a look-alike", !aliased);
  }
  {
    // Moved 240 pixels (six page rows) while the hint said 0: standing still agreed in 0.984 of
    // the cells, the move of 240 in all, on too few moving tiles to be
    // accepted. Nightly took the frame as still and made it the reference.
    const std::vector<RepeatStep> steps = {{10066, {}, 0}, {10306, {true, 0, 4}, 120}};
    const auto r = trackRepeat(steps);
    check("repeat page: a move not taken as standing still", isAt(r[1], 240) && r[1].status != TrackStatus::NoMovement);
  }
  {
    // The other way round: rows without numbers (all alike a period apart)
    // and a caret that blinks off as the page moves one notch. The true place
    // now disagrees in the caret's cell, and look-alikes whose overlap misses
    // the caret agree in every cell. Placed on the hint, not on a look-alike.
    const std::vector<RepeatStep> steps = {{1000, {}, 0}, {1132, {true, 132, 4}, 100}};
    const auto r = trackRepeat(steps, false, 1, 30);
    check("repeat page: caret blink not placed on a look-alike", r[1].status == TrackStatus::Placed && r[1].offset == 132);
  }
  {
    // The page rests while a box in it (an inner scroll area over four rows
    // of tiles, on whole bands) scrolls half a period. A move of 40 agrees in
    // every cell and band the box changed; standing still agrees everywhere
    // else. Still, not refused as a look-alike.
    MemoryCanvas canvas(1880);
    TrackerOptions options;
    ScrollTracker tracker(canvas, options);
    tracker.setExcluded(kRepeatBar);
    Buf a = repeatFrame(1000, false);
    paintRepeatBar(a, 0);
    tracker.addFrame(a.view(), {}, 0);
    Buf b = repeatFrame(1000, false);
    const Buf moved = repeatFrame(1040, false);
    for (int y = 300; y < 400; ++y)
      std::memcpy(b.px.data() + (size_t(y) * size_t(b.w) + 80) * 4, moved.px.data() + (size_t(y) * size_t(b.w) + 80) * 4,
                  320 * 4);
    paintRepeatBar(b, 1);
    const TrackResult r = tracker.addFrame(b.view(), {}, 100);
    check("repeat page: an inner box scrolling leaves the page still", r.status == TrackStatus::NoMovement);
  }
  {
    // Three notches sent down, the hint at +357, and the page 336 pixels on.
    // A look-alike 864 pixels back, a row number's tens digit apart, made a
    // layer of its own on its 196 rows of overlap and came first: nightly
    // placed it at 0.990 and the image grew upward with wrong rows.
    const std::vector<RepeatStep> steps = {
        {0, {}, 0}, {132, {true, 132, 50}, 100}, {171, {true, 39, 18}, 200}, {507, {true, 357, 129, 132, 3}, 300}};
    const auto r = trackRepeat(steps);
    check("repeat page: not placed back against the notches sent", isAt(r.back(), 336));
  }
  {
    // A live capture's first 38 frames. At the end the page is 619 pixels
    // on, past the image's end: the pair agrees there in every cell, tied
    // with look-alikes 400 pixels either side, and refuses. Nightly then
    // found the look-alike 219 on in the image, which did not hold the true
    // place, and placed it at 0.998.
    const std::vector<RepeatStep> steps = {
        {10, {}, 363976}, {10, {}, 364064}, {10, {}, 364157}, {10, {}, 364193}, {10, {}, 364233},
        {10, {}, 364299}, {47, {}, 364434}, {142, {true, 18, 22}, 364831}, {142, {true, 47, 51}, 364926},
        {142, {true, 0, 4}, 365029}, {142, {true, 6, 6}, 365077}, {142, {true, 14, 9}, 365102},
        {142, {true, 52, 22, 132, 3}, 365198}, {538, {true, 203, 75, 132, 3}, 365568}, {538, {true, 0, 4}, 365624},
        {538, {true, 0, 4}, 365758}, {538, {true, 0, 4}, 365800}, {538, {true, 23, 12}, 365833},
        {538, {true, 39, 18, 132, 3}, 365883}, {538, {true, 74, 30, 132, 3}, 365979}, {863, {true, 88, 35, 132, 3}, 366093},
        {934, {true, 0, 4}, 366209}, {934, {true, 0, 4}, 366310}, {934, {true, 75, 30, 0, 3}, 366424},
        {934, {true, 105, 41}, 366538}, {1330, {true, 46, 20}, 366688}, {1330, {true, 0, 4, 0, 3}, 366779},
        {1330, {true, 0, 4, 0, 3}, 366881}, {1333, {true, 63, 26, 0, 3}, 367055}, {1726, {true, 160, 60, 132, 3}, 367176},
        {1767, {true, 173, 65, 132, 3}, 367459}, {2122, {true, 0, 4}, 367580}, {2122, {true, 19, 11}, 367672},
        {2122, {true, 27, 13, 0, 2}, 367714}, {2122, {true, 69, 28, 0, 2}, 367820}, {2327, {true, 176, 66, 0, 2}, 368126},
        {2386, {true, 0, 4, 0, 2}, 368260}, {2386, {true, 0, 4}, 368434}};
    const auto r = trackRepeat(steps);
    bool aliased = false;
    for (size_t i = 1; i < r.size(); ++i)
      if (r[i].status == TrackStatus::Placed && r[i].position != steps[i].pageY - steps[0].pageY) aliased = true;
    check("repeat page: not found in the image on a look-alike of a place past its end", !aliased);
  }
}

// Pages of numbered rows 40 rows tall, on two backgrounds in turn: a label,
// the row's number as black and white bars, and cells of colours of its own.
struct RowLayout {
  int labelX, letter, letterRow, letterRows, dotRows;  // where the label starts, and its letters' size
  int barX, barPitch, barWidth, bars, barGap;          // barGap: plain rows above and below a bar
  int cellX, cells;
};
// The lab's page (tools/lab/surface_driver/fixtures/scroll_ruler.py). Its
// labels' words come back every four rows, so any two parts of the page have
// much in common a whole number of rows apart.
constexpr RowLayout kLabRows{16, 8, 13, 14, 1, 208, 24, 24, 13, 0, 528, 1000};
// The same page in a smaller font: a look-alike's repeats lie further below it.
constexpr RowLayout kSmallLabRows{12, 8, 15, 10, 1, 208, 24, 24, 13, 0, 528, 1000};
// The page of #2827: every label but its number is the same.
constexpr RowLayout kSameWordRows{20, 8, 12, 16, 1, 360, 56, 52, 10, 3, 965, 19};

Buf makeNumberedRows(const RowLayout& l, int w, int rows) {
  constexpr int rowH = 40;
  static const char* const words[] = {"saved picture", "numbered line", "plain sample", "test content"};
  Buf page{w, rows * rowH, std::vector<uint8_t>(size_t(w) * size_t(rows * rowH) * 4, 255)};
  for (int n = 0; n < rows; ++n) {
    const bool lab = &l != &kSameWordRows;
    char label[40];
    std::snprintf(label, sizeof label, lab ? "Row %04d %s" : "Synthetic row %03d", n, words[n % 4]);
    const int code = lab ? (n + 1) ^ ((n + 1) >> 1) : n, letters = int(std::strlen(label));
    for (int y = 0; y < rowH; ++y) {
      uint8_t* row = page.px.data() + size_t(n * rowH + y) * size_t(w) * 4;
      for (int x = 0; x < w; ++x) {
        int r = n % 2 ? 0xeb : 0xc2, g = 0xd4, b = 0xf7;
        const int bar = (x - l.barX) / l.barPitch, cell = (x - l.cellX) / 16;
        const int letter = (x - l.labelX) / l.letter, lx = (x - l.labelX) % l.letter, ly = y - l.letterRow;
        if (x >= l.cellX && cell < l.cells) {
          const double v = ((n * 571 + cell * 941 + n * cell * 47) % 997) / 997.0;
          r = int(std::lround(v * 255));
          g = int(std::lround((1 - v) * 255));
          b = 79;
        } else if (x >= l.barX && bar < l.bars && (x - l.barX) % l.barPitch < l.barWidth) {
          if (y >= l.barGap && y < rowH - l.barGap) r = g = b = (code >> bar) & 1 ? 0 : 255;
        } else if (x >= l.labelX && letter < letters && label[letter] != ' ' && lx < l.letter - 2 && ly >= 0 &&
                   ly < l.letterRows) {
          // A made-up letter, the same wherever it stands: lines of three dots.
          uint32_t dots = (uint32_t(uint8_t(label[letter])) * uint32_t(l.letterRows) + uint32_t(ly / l.dotRows)) * 2654435761u;
          dots = (dots ^ (dots >> 15)) * 2246822519u;
          if ((dots >> (20 + lx / (l.letter / 3))) & 1u) r = g = b = 24;
        }
        row[4 * x + 0] = uint8_t(b);
        row[4 * x + 1] = uint8_t(g);
        row[4 * x + 2] = uint8_t(r);
      }
    }
  }
  return page;
}

// #2829: the scrollbar dragged far down a page of rows that look alike. The
// new screen has nothing in common with the last one, so every place the pair
// offers is a look-alike: it was joined 52 rows on (the page had moved by
// 2,452), and the image went on from there without its middle.
void testJumpToLookAlikeRows() {
  struct Jump {
    const char* name;
    int w, h;
    std::vector<int> before;  // where the page stood, one frame each
    std::vector<int> jump;    // and where the scrollbar took it
    int back;                 // a place the image holds
  };
  const std::vector<Jump> jumps = {
      {"down to the page's end", 1000, 720, {0, 40, 120, 240, 400, 560, 700, 790, 828}, {3280, 2990, 2601, 3280}, 700},
      {"from the page's start", 1000, 720, {0}, {655, 1400, 2200}, 300},
      {"in a narrower region", 800, 943, {0, 60, 140, 240}, {1476, 2300, 3000}, 160},
  };
  for (const Jump& j : jumps) {
    const Buf page = makeNumberedRows(kLabRows, j.w, 100);
    MemoryCanvas canvas(j.w);
    ScrollTracker tracker(canvas);
    long long at = 0;
    const auto feed = [&](int y) { return tracker.addFrame(cropFrame(page, y, j.h).view(), {}, at += 30); };
    const auto named = [&](const char* what) { return std::string("jump ") + j.name + ": " + what; };
    const auto holds = [&](long long bottom) {
      if (canvas.top() != 0 || canvas.bottom() != bottom) return false;
      const std::vector<uint8_t> image = canvas.image(0, bottom);
      bool same = image.size() <= page.px.size();
      for (size_t i = 0; i < image.size() && same; i += 4) same = std::memcmp(&image[i], &page.px[i], 3) == 0;
      return same;
    };
    bool followed = true;
    for (const int y : j.before) followed &= feed(y).position == y;
    long long end = j.before.back() + j.h;
    check(named("the page is followed up to the jump").c_str(), followed && tracker.bottom() == end);
    bool misplaced = false;
    TrackResult r;
    for (const int y : j.jump) {
      r = feed(y);
      if (r.status != TrackStatus::Placed) continue;
      if (r.position == y) {
        end = std::max(end, static_cast<long long>(y) + j.h);  // it still overlapped the last screen
      } else {
        misplaced = true;
        std::fprintf(stderr, "%s: the page at %d was placed at %lld (offset %d, confidence %.2f)\n", j.name, y, r.position,
                     r.offset, r.confidence);
      }
    }
    check(named("not joined at a look-alike").c_str(), !misplaced);
    check(named("the page is lost").c_str(), r.state == TrackState::Lost);
    check(named("the image ends where it last matched").c_str(), tracker.top() == 0 && tracker.bottom() == end);
    // Back at a place the image holds the capture goes on, to the page's end.
    r = feed(j.back);
    if (r.status != TrackStatus::Placed) r = feed(j.back + 20);
    check(named("followed again from a place in the image").c_str(),
          r.state == TrackState::Following && (r.position == j.back || r.position == j.back + 20));
    const int last = page.h - j.h;
    for (int y = int(r.position) + 100; y < last; y += 100) r = feed(y);
    r = feed(last);
    tracker.finish();
    check(named("every row is there once").c_str(), r.position == last && holds(page.h));
  }
  // A refused frame marks nothing as changing in place. When it did, the rows
  // back in view were left out of the check and found two frames later.
  {
    const Buf page = makeNumberedRows(kLabRows, 1000, 100);
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    long long at = 0;
    TrackResult r;
    for (const int y : {0, 100, 3001, 3190, 0, 114}) {
      r = tracker.addFrame(cropFrame(page, y, 720).view(), {}, at += 30);
      check("a jump and back is never joined at a look-alike", r.status != TrackStatus::Placed || r.position == y);
    }
    check("found again on the second frame back", r.status == TrackStatus::Placed && r.position == 114);
  }
  // Further back than a screen, to rows the image holds: found there at once,
  // not joined at the look-alike 52 rows on.
  {
    const Buf page = makeNumberedRows(kLabRows, 1000, 100);
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    long long at = 0;
    TrackResult r;
    for (const int y : {0, 40, 120, 240, 400, 560, 700, 790, 828, 80})
      r = tracker.addFrame(cropFrame(page, y, 720).view(), {}, at += 30);
    check("a long jump back is found in the image at once", r.status == TrackStatus::Placed && r.position == 80);
  }
  // Here the look-alike's repeats lie 0.11 below it. On the real page they do too.
  {
    const Buf page = makeNumberedRows(kSmallLabRows, 1000, 100);
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(page, 328, 720).view(), {}, 0);
    const TrackResult r = tracker.addFrame(cropFrame(page, 1325, 720).view(), {}, 30);
    check("a jump down a page in a smaller font is not joined", r.status != TrackStatus::Placed);
  }
  // The same rows where the two screens do overlap: still joined, at once.
  struct Step {
    int from, to;
  };
  for (const Step& s : {Step{828, 868}, Step{3280, 2990}, Step{700, 300}}) {
    const Buf page = makeNumberedRows(kLabRows, 1000, 100);
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(cropFrame(page, s.from, 720).view(), {}, 0);
    const TrackResult r = tracker.addFrame(cropFrame(page, s.to, 720).view(), {}, 30);
    check("a real step among look-alike rows is placed", r.status == TrackStatus::Placed && r.offset == s.to - s.from);
  }
  // #2827: Chromium's first pixel of a wheel step after a rest. The true place
  // agrees in every cell, but a look-alike 563 rows on won the vote between the
  // columns at 0.84, in the recording and here. The image shows the true one.
  {
    const Buf page = makeNumberedRows(kSameWordRows, 1280, 100);
    MemoryCanvas canvas(page.w);
    ScrollTracker tracker(canvas);
    long long at = 0;
    for (const int y : {2640, 2724, 2747, 2760, 2760, 2761, 2772, 2880}) {
      const TrackResult r = tracker.addFrame(cropFrame(page, y, 920).view(), {}, at += 30);
      if (r.status == TrackStatus::Placed && r.position != y - 2640)
        std::fprintf(stderr, "a small step: the page at %d was placed at %lld (offset %d, confidence %.2f)\n", y,
                     r.position + 2640, r.offset, r.confidence);
      check("a small step after a rest is not joined at a look-alike", r.status != TrackStatus::Placed || r.position == y - 2640);
      if (y >= 2761) check("the small step and those after it are followed", r.status == TrackStatus::Placed);
    }
    check("the small step adds only what it showed", tracker.top() == 0 && tracker.bottom() == 240 + 920);
  }
}

// #3099: the mouse, or Done, comes while the page still glides to its top.
void testTopInterrupted() {
  using namespace putgd::record;
  struct Page : RunFrames, RunClock, RunInjector, SessionCanvas {
    Buf page = makePage(320, 9000), shot;
    MemoryCanvas canvas{320};
    int64_t time = 0, wheeled = -10000, sentAt = -1, began = -1;
    int from = 7000, to = 7000, glideMs = 400, steps = 0, sent = -1, lowest = 9000;
    int firstMs = -1, secondMs = -1;  // a slow browser: the step drawn half at the one, whole at the other
    bool video = false;
    std::atomic<bool> stop{false};
    std::function<void()> tick;
    int64_t nowMs() override { return time; }
    void sleepMs(int ms) override { time += ms; }
    bool movePointer(int, int) override { return true; }
    int offset() const {
      if (steps >= 3 && firstMs >= 0) return time - wheeled < firstMs ? from : time - wheeled < secondMs ? (from + to) / 2 : to;
      return from + int(std::lround((to - from) * std::clamp((time - wheeled) / double(glideMs), 0.0, 1.0)));
    }
    void turn(int by) {
      from = offset();
      to = std::clamp(to + by, 0, page.h - 480);
      wheeled = time;
    }
    bool scroll(int n) override {
      if (++steps == 3) sentAt = time;
      turn(100 * n);
      return true;
    }
    RunFrame frame() {
      sent = offset();
      lowest = std::min(lowest, sent);
      shot = cropFrame(page, sent, 480);
      if (video) fillRect(shot, 40, 200, 280, 300, uint8_t(time / 3), uint8_t(time / 5), uint8_t(time / 7));
      return {shot.view(), time};
    }
    // As KWin does: a frame every 16 ms, and none while the picture stays the same.
    std::optional<RunFrame> nextFrame(int ms) override {
      time += std::min(ms, 16);
      if (tick) tick();
      if (!video && offset() == sent) return {};
      return frame();
    }
    std::optional<RunFrame> freshFrame(int) override { time += 20; return frame(); }
    void clear() override { canvas = MemoryCanvas(320); }
    long long top() const override { return canvas.top(); }
    long long bottom() const override { return canvas.bottom(); }
    bool readRow(long long y, uint8_t* p) const override { return canvas.readRow(y, p); }
    void writeSpan(long long y, int a, int b, const uint8_t* p) override { canvas.writeSpan(y, a, b, p); }
  };
  // after: ms from the third step, the first of 40 notches, to the interruption.
  // then: what else happens, given the ms since that step.
  const auto run = [](int after, bool done, const std::function<void(Page&, int64_t)>& then) {
    auto page = std::make_unique<Page>();
    bool paused = false;
    std::atomic<bool> discard{false};
    SessionOptions opts;
    opts.autoScroll = opts.pointer = opts.fromTop = true;
    opts.away = RunPoint{16, -34};
    opts.paused = [&] { return paused; };
    page->tick = [&, p = page.get()] {
      if (p->time > 60000) p->stop = true;
      if (p->sentAt < 0) return;
      const int64_t since = p->time - p->sentAt;
      if (since >= after) (done ? p->stop = true : paused = true);
      if (since >= after + 6000) p->stop = true;
      if (then) then(*p, since);
    };
    HandBack by = HandBack::None;
    opts.onProgress = [&, p = page.get()](const SessionProgress& progress) {
      if (progress.pausedBy != HandBack::None && by == HandBack::None) by = progress.pausedBy;
    };
    opts.onFrame = [p = page.get()](const TrackResult&, const TrackerHint&, int64_t) { if (p->began < 0) p->began = p->time; };
    ScrollSession session(*page, *page, *page, *page, opts);
    const auto end = session.run(page->stop, discard);
    check("the image starts within three seconds", page->began >= 0 && page->began - page->sentAt <= 3100);
    check("the interruption ends the way to the top", end == SessionEnd::Finished && !session.stats().topReached && page->steps == 3 &&
          by == (done ? HandBack::None : HandBack::Pointer));
    check("the page is not lost", !session.stats().endedLost && session.stats().skipped == 0);
    return page;
  };
  // The image is the page from row `start` down to where it stands now.
  const auto shows = [](const Page& p, int start) {
    const long long rows = p.bottom() - p.top();
    return start >= 0 && rows == p.offset() + 480 - start && p.canvas.image(p.top(), p.bottom()) == cropFrame(p.page, start, int(rows)).px;
  };
  for (int glide : {200, 400, 900}) {
    for (int after : {5, 96, 180, 350}) {
      const auto slow = [glide](Page& p, int64_t) { p.glideMs = glide; };
      const auto moved = run(after, false, slow);
      check("the image starts where the page comes to rest", shows(*moved, moved->to) && moved->bottom() - moved->top() == 480);
      const auto done = run(after, true, slow);
      check("Done takes the one screen it finds", shows(*done, done->sent) && done->sent == done->offset());
      // The person scrolls on at once, while the page may still glide.
      int turns = 0;
      const auto on = run(after, false, [&](Page& p, int64_t since) {
        slow(p, since);
        if (since >= after + 150 && turns < 8 && since >= after + 150 + 90 * turns) { p.from = p.to = p.offset(); p.turn(100); ++turns; }
      });
      check("the person's own scrolling is followed from where the page turned", turns == 8 && shows(*on, on->lowest) && on->bottom() - on->top() > 480);
    }
  }
  // #3426: as logged on a slow desktop, one step drawn in two parts 600 ms apart.
  struct Parts {
    int after, first, second;
  };
  for (const Parts& parts : {Parts{30, 367, 979}, Parts{409, 260, 860}, Parts{30, 60, 250}}) {
    const auto moved = run(parts.after, false, [&](Page& p, int64_t) { p.firstMs = parts.first; p.secondMs = parts.second; });
    check("a step drawn in two parts is waited for", shows(*moved, moved->to) && moved->bottom() - moved->top() == 480);
  }
  // Where the page answers at once, nobody waits long after it has come to rest at 200 ms.
  const auto quick = run(180, false, [](Page& p, int64_t) { p.glideMs = 200; });
  check("a quick page's image starts within 300 ms of its rest", quick->began - quick->sentAt <= 200 + 300);
  const auto video = run(96, false, [](Page& p, int64_t) { p.video = true; });
  check("a page that never rests gets its image too", video->bottom() - video->top() >= 480);
}

void testPointerAndRedraw() {
  testLatePointerAnswers();
  testWheelPointerCheck();
  testTopInterrupted();
  testOneRedrawPerStep();
  {
    using putgd::record::PointerCorrection;
    using putgd::record::pointerCorrection;
    // #1559: now is sampled after waiting for the worker to finish sending.
    check("fresh hand wins over arrival", pointerCorrection(140, 100, 101, true) == PointerCorrection::Hand);
    check("late hand", pointerCorrection(141, 100, 101, false) == PointerCorrection::TooLate);
    check("fresh after rest", pointerCorrection(140, 100, 99, true) == PointerCorrection::Visit);
    check("late after rest", pointerCorrection(141, 100, 99, true) == PointerCorrection::TooLate);
    check("late motion without a correction", pointerCorrection(300, 100, 99, false) == PointerCorrection::None);
    check("unrelated clock", pointerCorrection(1100, 100, 101, true) == PointerCorrection::None);
    check("no arrival", pointerCorrection(101, 100, 99, false) == PointerCorrection::None);
    check("untimed enter", pointerCorrection(20, 0, 10, true) == PointerCorrection::None);
    check("future event", pointerCorrection(99, 100, 98, true) == PointerCorrection::None);
    check("clock wrap", pointerCorrection(0x100000005ULL, 0xfffffff8, 0x100000001ULL, false) == PointerCorrection::Hand);

    putgd::record::ScrollPointerRun run;
    check("discard before first placement", run.pending() && run.firstPlacement());
    check("keep raw input within run", !run.pending() && !run.firstPlacement());
    // A keyboard toggle leaves the old placement intact.
    run.resume();
    check("ignore old placement until first move", run.pending());
    check("discard manual input once", run.firstPlacement() && !run.firstPlacement());
    run.resume();
    check("second resume", run.firstPlacement() && !run.pending());
  }
  {
    // #1554: the bar never reported arrival. Only an uninterrupted sample
    // away from the last completed move establishes takeover.
    const putgd::record::ScrollPointerSample rest{7, 256, 166};
    check("rest rounding", !rest.taken(7, 260, 166, 4));
    check("hand without surface focus", rest.taken(7, 261, 166, 4));
    check("stale position cannot authorize a wheel", rest.check(8, 256, 166, 4) == putgd::record::PointerCheck::Unavailable);
    check("nudge in opening", rest.check(7, 261, 169, 4) == putgd::record::PointerCheck::Moved);
    check("sample crossed visit", !rest.taken(8, 960, 473, 4));
    check("sample crossed return", !rest.taken(9, 261, 166, 4));
  }
  {
    // #2826: the new watch surface says where the pointer is, and the report
    // comes after the run's first motion with the place it had before.
    putgd::record::ScrollWatchTakeover watch;
    check("place from before the first motion", !watch.taken(false, 959.941, 59.984, 4));
    check("the same place again", !watch.taken(false, 959.941, 59.984, 4));
    check("hand before the first rest", watch.taken(false, 966, 62, 4));
    watch.begin();
    check("slow hand begins", !watch.taken(false, 100, 100, 4) && !watch.taken(false, 103, 100, 4));
    check("slow hand", watch.taken(false, 106, 100, 4));
    watch.begin();
    check("hand after the pointer has been at rest", watch.taken(true, 500, 500, 4));
  }
  {
    // #2635: two delayed Shell reports on Fedora 44, received after rest.
    putgd::record::ScrollPointerHistory history;
    history.sent(159143, 176, 783);
    history.sent(159182, 144, 856);
    check("delayed wheel report", history.matches(159144, 176, 783, 4));
    check("hand during visit", !history.matches(159144, 181, 783, 4));
    // #3338: a busy Shell sees the pointer at the wheel point when the motion back is already written down.
    check("the motion back is still under way", history.matches(159183, 176, 783, 4));
    check("hand while it is under way", !history.matches(159190, 181, 783, 4));
    check("the pointer is back at rest", history.matches(159200, 144, 856, 4));
    check("hand at old target after rest", !history.matches(159201, 176, 783, 4));
    history.sent(248011, 176, 783);
    history.sent(248078, 144, 856);
    check("same millisecond as send", history.matches(248011, 176, 783, 4));
    check("the motion back begins", history.matches(248078, 176, 783, 4));
    check("back at rest", history.matches(248079, 144, 856, 4));
    check("rest supersedes visit", !history.matches(248080, 176, 783, 4));
    check("before first motion", !history.matches(159142, 176, 783, 4));
    for (int i = 0; i < 20; ++i) history.sent(250000 + i, 100.4 + i, 500.2);
    check("expired report", !history.matches(159144, 176, 783, 4));
    check("fractional target across wrap", history.matches(250008, 108, 500, 4));
    check("newest target", history.matches(250019, 119, 500, 4));
  }
  testMovingTextRedraw();
  testMovingDiagramRedraw();
  testImageOnlyRedraw();
  testForwardAndStaticAndScrollBack();
  testGlowAtPageEnd();
  testVideoAtPageEnd();
  testScreenAtPageEnd();
  testExcludedBarAndStickyHeader();
}

// #3177: small pictures in a column that is blank otherwise, each in one frame
// only. Nothing proves that the page moves there, and they came out with
// holes. A list that stays beside the page and the strip that folds it (the
// Python documentation has both) are still not drawn down the image.
enum class Beside { Nothing, List, Bar };

void testPicturesSeenOnce(Beside beside) {
  constexpr int W = 800, H = 600, kStep = 400, kFrames = 7;
  Buf page = makeProse(W, kStep * (kFrames - 1) + H);
  fillRect(page, 0, 0, 160, page.h, 255, 255, 255);
  fillRect(page, 640, 0, W, page.h, 255, 255, 255);
  for (int k = 0; k + 1 < kFrames; ++k) {
    const int top = kStep * k + (k % 2 ? 210 : 284);
    fillNoise(page, 48, top, 108, top + 60, uint32_t(k + 1));
  }
  MemoryCanvas canvas(W);
  ScrollTracker tracker(canvas);
  for (int k = 0; k < kFrames; ++k) {
    Buf f = cropFrame(page, kStep * k, H);
    // put.gd's own bar right under the pictures, and in the last frame where they were on the screen.
    if (beside == Beside::Bar) tracker.setExcluded(k + 1 < kFrames ? TrackerRect{32, 344, 96, 56} : TrackerRect{32, 280, 96, 120});
    if (beside == Beside::List) {
      fillNoise(f, 648, 40, 712, 560, 99);
      fillNoise(f, 640, 0, W, 24, 98);  // a header over both
      // The strip that folds the list comes up later. It is one even colour, so no pair learns that it stays.
      if (k >= 3) fillRect(f, 768, 24, 776, H, 85, 85, 85);
    }
    tracker.addFrame(f.view(), {}, 100 * (k + 1));
  }
  const TrackTotals t = tracker.finish();
  check("pictures seen once: followed", t.placed == kFrames && t.bottom - t.top == page.h);
  if (t.bottom - t.top != page.h) return;
  const std::vector<uint8_t> image = canvas.image(t.top, t.bottom);
  const auto differs = [&](int y, int from, int to) {
    for (size_t i = (size_t(y) * W + size_t(from)) * 4; i < (size_t(y) * W + size_t(to)) * 4; ++i)
      if (i % 4 != 3 && image[i] != page.px[i]) return true;
    return false;
  };
  int pictures = 0, drawn = 0;
  for (int y = 0; y < page.h; ++y) {
    pictures += y >= H && differs(y, 0, 160);
    drawn += y >= H && y < page.h - H && differs(y, 640, W);
  }
  check("pictures seen once are whole", pictures == 0);
  check("a list beside them is not drawn down the image", drawn == 0);
  if (pictures || drawn) std::fprintf(stderr, "  rows wrong with %d: pictures %d, list %d\n", int(beside), pictures, drawn);
}

void fillBox(Buf& b, int x0, int y0, int x1, int y1, uint32_t rgb) {
  for (int y = std::max(0, y0); y < std::min(b.h, y1); ++y)
    for (int x = x0; x < x1; ++x)
      for (int c = 0; c < 3; ++c) b.px[(size_t(y) * size_t(b.w) + size_t(x)) * 4 + size_t(c)] = uint8_t(rgb >> (8 * c));
}

// Made-up letters, each the same wherever it stands: rows of three dots.
void drawLetters(Buf& b, int x, int y, const std::string& what, uint32_t rgb, int letter, int letterRows) {
  const int dot = letter / 4;
  for (size_t k = 0; k < what.size(); ++k)
    for (int row = 0; what[k] != ' ' && row < letterRows; row += 2)
      for (int column = 0; column < 3; ++column) {
        uint32_t bits = (uint32_t(uint8_t(what[k])) * 16u + uint32_t(row / 2)) * 2654435761u;
        bits = (bits ^ (bits >> 15)) * 2246822519u;
        const int left = x + int(k) * letter + column * dot;
        if ((bits >> (20 + column)) & 1u) fillBox(b, left, y + row, left + dot, y + row + 2, rgb);
      }
}

// #3263: a whole Kate window. The strip its line numbers stand on has the grey
// of the bars around it, which stand still, and was held back with them down
// the whole window: the picture kept the numbers of the first screen, and
// under them neither number nor the first letter of a line. Sizes, colours
// and steps as in the recorded captures, by hand and with auto-scroll, at
// 100% and at 125%; the letters are made up. Every line here moves in one
// piece. Kate itself, at 125% and by hand, moves the numbers 67 rows where the
// text moves 68: that isn't drawn here, and isn't repaired.
struct EditorWindow {
  const char* name;
  int pageTop, pageBottom;       // the rows the text scrolls in
  int stripLeft, stripRight;     // the line numbers' strip; a rule on either side of it
  int numbersRight, textLeft;
  int letter, letterRow, letterRows;
  double lineHeight;
};
constexpr EditorWindow kEditor100{"100%", 152, 993, 45, 99, 73, 103, 8, 4, 11, 18};
constexpr EditorWindow kEditor125{"125%", 190, 971, 56, 123, 91, 128, 10, 5, 14, 22.5};

void testEditorLineNumbers(const EditorWindow& e, const char* how, const std::vector<int>& offsets) {
  constexpr int W = 1000, H = 1080;
  const auto at4 = [](int x, int y) { return (size_t(y) * size_t(W) + size_t(x)) * 4; };
  const auto rect = fillBox;
  const auto text = [&](Buf& b, int x, int y, const std::string& what, uint32_t rgb) {
    drawLetters(b, x, y, what, rgb, e.letter, e.letterRows);
  };
  static const char* const words[] = {"lantern", "morning", "wooden", "garden", "ladder", "button", "silver",
                                      "quiet",   "sandy",   "stone",  "kettle", "beach",  "copper", "paper"};
  Buf page{W, offsets.back() + e.pageBottom - e.pageTop, {}};
  page.px.assign(size_t(page.w) * size_t(page.h) * 4, 255);
  rect(page, e.stripLeft, 0, e.stripRight, page.h, 0xf0f0f0);
  rect(page, e.stripRight, 0, e.stripRight + 1, page.h, 0xd5d5d5);
  for (int n = 0; int(std::lround(n * e.lineHeight)) < page.h; ++n) {
    const int y = int(std::lround(n * e.lineHeight)) + e.letterRow;
    const std::string number = std::to_string(n + 1);
    text(page, e.numbersRight - int(number.size()) * e.letter, y, number, 0xa0a0a0);
    char line[80];
    std::snprintf(line, sizeof line, "%04d The %s %s near the %s %s", n + 1, words[n * 5 % 14], words[n * 9 % 13],
                  words[n * 3 % 11], words[n * 7 % 14]);
    text(page, e.textLeft, y, line, 0x1f1c1b);
    // Few lines reach this far, and the bars have text above it: after a long step more stands still up there than
    // moves here, which says nothing about the page's own rows.
    if (n % 9 == 0) text(page, 640, y, "beach", 0x1f1c1b);
  }
  Buf window{W, H, std::vector<uint8_t>(size_t(W) * size_t(H) * 4, 255)};
  rect(window, 0, 0, W, H, 0xeff0f1);
  rect(window, 0, 0, W, 28, 0xdee0e2);
  text(window, 420, 8, "notes.txt  Editor", 0x232629);
  text(window, 640, 8, "Help", 0x232629);
  text(window, 640, 38, "Find", 0x232629);
  text(window, 640, 76, "Close", 0x232629);
  text(window, 640, 112, "Split", 0x232629);
  text(window, 10, 38, "File  Edit  Selection  View  Go  Projects  Tools  Settings", 0x232629);
  text(window, 20, 76, "New   Open     Save   Save As     Undo   Redo", 0x232629);
  rect(window, 0, 103, W, 104, 0xc6c8c9);
  text(window, e.stripRight, 112, "notes.txt", 0x232629);
  text(window, e.stripLeft + 4, 138, "work   notes.txt", 0x232629);
  rect(window, e.stripLeft - 1, 104, e.stripLeft, e.pageBottom, 0xc6c8c9);
  for (int icon = 0; icon < 4; ++icon)
    for (int part = 0; part < 3; ++part) {
      const int y = e.pageTop - 36 + icon * 44 + part * 8;
      rect(window, 11 + part * (icon + 2), y, 32 - part * icon, y + 6, 0x232629);
    }
  rect(window, 0, e.pageBottom, W, e.pageBottom + 1, 0xc6c8c9);
  text(window, 60, e.pageBottom + 9, "Output  Diagnostics  Search", 0x232629);
  text(window, 700, e.pageBottom + 9, "Line 1  Column 1  UTF-8", 0x232629);
  rect(window, 0, e.pageBottom + 27, W, H, 0x202326);
  MemoryCanvas canvas(W);
  ScrollTracker tracker(canvas);
  long long at = 0;
  bool followed = true;
  for (const int offset : offsets) {
    for (int y = e.pageTop; y < e.pageBottom; ++y)
      std::memcpy(&window.px[at4(e.stripLeft, y)], &page.px[at4(e.stripLeft, offset + y - e.pageTop)], size_t(W - e.stripLeft) * 4);
    const TrackResult r = tracker.addFrame(window.view(), {}, at += 100);
    followed &= r.status == TrackStatus::Placed && r.position == offset;
  }
  tracker.finish();
  const std::string name = std::string("a text editor's window at ") + e.name + ", " + how + ": ";
  const bool whole = followed && canvas.top() == 0 && canvas.bottom() == H + offsets.back();
  check((name + "followed").c_str(), whole);
  if (!whole) return;
  const std::vector<uint8_t> image = canvas.image(0, canvas.bottom());
  // The bars' grey is one level off the strip's, which nobody sees.
  const auto wrongLines = [&](const char* what, auto left, int x1) {
    int wrong = 0, first = -1;
    for (int n = 0;; ++n) {
      const int y0 = int(std::lround(n * e.lineHeight)), y1 = int(std::lround((n + 1) * e.lineHeight));
      if (y1 > page.h) break;
      bool same = true;
      for (int y = y0; y < y1 && same; ++y)
        for (int x = left(n + 1); x < x1 && same; ++x)
          for (size_t c = 0; c < 3; ++c)
            same &= std::abs(int(image[at4(x, y + e.pageTop) + c]) - int(page.px[at4(x, y) + c])) <= 2;
      if (!same && first < 0) first = n + 1;
      wrong += !same;
    }
    if (wrong) std::fprintf(stderr, "  %d lines wrong, the first is %d\n", wrong, first);
    check((name + what).c_str(), wrong == 0);
  };
  const auto from = [](int x) { return [x](int) { return x; }; };
  const auto number = [&](int n) { return e.numbersRight - int(std::to_string(n).size()) * e.letter; };
  wrongLines("every line has its number", number, e.numbersRight);
  wrongLines("the rule beside the numbers is whole", from(e.stripRight), e.stripRight + 1);
  wrongLines("every line has its first letter", from(e.textLeft), e.textLeft + e.letter);
  wrongLines("the text is whole", from(e.textLeft + e.letter), W);
}

// A side menu (the Python documentation's) goes with the page's first rows,
// stands still while the page scrolls, and goes with the page again where its
// column ends. It is in the picture once, where the first screen shows it: its
// text on its own grey, moving at last, was taken for the page's (#3263).
void testSideMenuComesLoose() {
  constexpr int W = 1000, H = 900, kMenuTop = 100, kMenuEnd = 6424, kLast = 6440;
  Buf page{W, kLast + H, {}};
  page.px.assign(size_t(page.w) * size_t(page.h) * 4, 255);
  fillBox(page, 0, 0, W, page.h, 0x222222);
  for (int n = 0; 22 * n < page.h; ++n) {
    char line[80];
    std::snprintf(line, sizeof line, "%04d  %x %x", n * 37 % 9973, unsigned(n) * 40503u, unsigned(n) * 2654435u);
    drawLetters(page, 460, 22 * n + 5, line, 0xdddddd, 10, 14);
  }
  drawLetters(page, 60, kMenuEnd + 30, "Python   English", 0xdddddd, 10, 14);
  fillBox(page, 12, kMenuEnd + 10, W, kMenuEnd + 11, 0x555555);
  Buf menu{440, H, std::vector<uint8_t>(size_t(440) * size_t(H) * 4, 255)};
  fillBox(menu, 0, 0, 440, H, 0x222222);
  fillBox(menu, 12, 0, 420, H, 0x333333);
  fillBox(menu, 420, 0, 436, H, 0x555555);
  drawLetters(menu, 422, 445, "<", 0xe0e0e0, 12, 14);
  const char* const lines[] = {"Previous topic", "difflib   Helpers", "Next topic", "unicodedata   Database",
                               "This page",      "Report a bug",      "Improve this page", "Show source"};
  for (int k = 0; k < 8; ++k) drawLetters(menu, k == 0 || k == 2 || k == 4 ? 24 : 40, 40 + 40 * k, lines[k], 0xe0e0e0, 10, 14);
  MemoryCanvas canvas(W);
  ScrollTracker tracker(canvas);
  long long at = 0;
  bool followed = true;
  std::vector<int> offsets{0, 24, 150, 299, 424, 512, 610, 750, 898};
  while (offsets.back() < 5200) offsets.push_back(offsets.back() + (offsets.size() % 3 ? 148 : 110));
  for (const int offset : {5288, 5402, 5550, 5690, 5700, 5758, 5846, 5846, kLast}) offsets.push_back(offset);
  for (const int offset : offsets) {
    Buf frame{W, H, std::vector<uint8_t>(page.px.begin() + ptrdiff_t(size_t(offset) * W * 4), page.px.begin() + ptrdiff_t(size_t(offset + H) * W * 4))};
    const int top = std::min(std::max(0, kMenuTop - offset), kMenuEnd - H - offset);
    for (int y = std::max(0, top); y < std::min(H, top + H); ++y)
      std::memcpy(&frame.px[size_t(y) * W * 4], &menu.px[size_t(y - top) * 440 * 4], size_t(440) * 4);
    for (int y = 0; y < 18; ++y) fillBox(frame, 13, 300 + y, 14 + y * 2 / 3, 301 + y, y % 5 ? 0x000000 : 0xffffff);  // the mouse pointer
    const TrackResult r = tracker.addFrame(frame.view(), {}, at += 100);
    followed &= r.position == offset;
  }
  const auto end = tracker.finish();
  const auto picture = canvas.image(end.top, end.bottom);
  int again = 0;
  for (size_t y = 1000; y < size_t(kMenuEnd); ++y)
    for (size_t x = 24; x < 280; ++x) again += picture[(y * W + x) * 4] > 0x80;
  check("side menu that comes loose: every frame is placed where it lies", followed);
  check(("side menu that comes loose: its text is drawn once, " + std::to_string(again) + " pixels of it again").c_str(), again == 0);
}

// #3937: a narrow sticky header segment merged with lower right-aligned sticky
// pieces comes loose when a top banner scrolls off, then the header re-sticks
// at a non-zero shift (s = -32) while the lower pieces scroll off. Without
// releasing the stopped loose part, ghost_ stays frozen across its entire old
// r0..r1 column rectangle and silently erases later page content (including a
// section that updates during a pause) under a solid background block.
void testLoosePartReSticksAtNewRow() {
  constexpr int W = 960, H = 900;
  constexpr int kBannerH = 32;
  constexpr int kNavX0 = 320, kNavX1 = 512;   // 24 cells wide (< W/8 / 3 = 40)
  constexpr int kReleaseAt = 320;
  constexpr int kPageH = 3400;
  constexpr int kReviewY0 = 1900, kReviewY1 = 2064;

  Buf page{W, kPageH, std::vector<uint8_t>(size_t(W) * size_t(kPageH) * 4, 255)};
  fillBox(page, 0, 0, W, kPageH, 0xffffff);
  // Unique dark prose across the full width, including the x=320..560 column.
  for (int y = 96; y < kPageH - 40; y += 22) {
    if (y >= kReviewY0 - 10 && y < kReviewY1 + 10) continue;
    char line[120];
    std::snprintf(line, sizeof line, "row %04d alpha %04x beta %04x gamma %04x delta %04x",
                  y, (y * 37) & 0xffff, (y * 91 + 7) & 0xffff, (y * 131 + 19) & 0xffff, (y * 211 + 3) & 0xffff);
    drawLetters(page, 40, y, line, 0x222222, 8, 12);
  }
  // Distinct dark "Customer Reviews" heading + rating bars inside x=320..560,
  // with flanking review metadata so the viewport bottom is never blank.
  drawLetters(page, 220, kReviewY0 + 10, "Customer Reviews", 0x111111, 14, 20);
  for (int b = 0; b < 5; ++b) {
    const int by = kReviewY0 + 48 + b * 24;
    drawLetters(page, 40, by, "Review score", 0x222222, 8, 12);
    fillBox(page, kNavX0 + 8, by, kNavX1 - 12, by + 14, 0x2266aa);
    drawLetters(page, 600, by, "Write review", 0x222222, 8, 12);
  }

  auto drawFrame = [&](int pos) {
    Buf f = cropFrame(page, pos, H);
    // Sticky white navbar segment at x=320..560: starts at y=56..88 under a
    // 32 px top banner, slides up with the scroll at pos=kReleaseAt..kReleaseAt+32,
    // and stays pinned at y=24..56 (s = -32) for the rest of the page.
    const int slide = std::clamp(pos - kReleaseAt, 0, kBannerH);
    const int navY = 56 - slide;
    fillBox(f, kNavX0, navY, kNavX1, navY + 44, 0xf8f8f8);
    drawLetters(f, kNavX0 + 4, navY + 4, "Keyboards Slim Mice", 0x111111, 10, 14);
    drawLetters(f, kNavX0 + 4, navY + 24, "Accessories Deals", 0x111111, 10, 14);
    // Small lower sticky badge aligned to the same right edge (x=560) that
    // comes loose at kReleaseAt and scrolls off, representing < 10% of the
    // merged group's textured cells so the re-stuck navbar still exceeds kLooseShare.
    const int badgeY = 840 - std::max(0, pos - kReleaseAt);
    if (badgeY + 20 > 0 && badgeY < H) {
      fillBox(f, kNavX1 - 24, std::max(0, badgeY), kNavX1, std::min(H, badgeY + 20), 0xeeeeee);
      if (badgeY >= 0 && badgeY + 16 < H) drawLetters(f, kNavX1 - 20, badgeY + 3, ">", 0x111111, 8, 12);
    }
    return f;
  };

  MemoryCanvas canvas(W);
  ScrollTracker tracker(canvas);
  long long at = 0;
  bool followed = true;
  std::vector<int> seq;
  // Scroll smoothly down past kReleaseAt so the group pins, comes loose, and
  // the navbar re-sticks at s = -32 while the lower badges scroll away.
  for (int p = 0; p <= kReleaseAt; p += 40) seq.push_back(p);
  for (const int step : {6, 10, 13, 14, 14, 14, 14, 24, 36, 48})
    seq.push_back(seq.back() + step);
  // Continue down past the reviews section in realistic wheel steps (72 px)
  // larger than the bottom un-ghosted keyhole (H - (864 - 32) = 68 px).
  while (seq.back() < kPageH - H - 80) seq.push_back(seq.back() + 72);

  for (const int pos : seq) {
    const TrackResult r = tracker.addFrame(drawFrame(pos).view(), {}, at += 50);
    followed &= r.status == TrackStatus::Placed && r.position == pos;
  }
  const TrackTotals end = tracker.finish();
  const auto image = canvas.image(end.top, end.bottom);

  // Every rating bar inside x=320..480 must be present (not erased under white).
  int barPixels = 0, barExpected = 0;
  for (int b = 0; b < 5; ++b) {
    const int y = kReviewY0 + 54 + b * 24;
    for (int x = kNavX0 + 16; x < kNavX1 - 20; ++x) {
      ++barExpected;
      const uint8_t* p = &image[(size_t(y - end.top) * W + size_t(x)) * 4];
      barPixels += (p[0] > 120 && p[2] < 80);  // BGRx blue bar (0x2266aa)
    }
  }
  // And prose lines below the release point must not be wiped out in x=320..480.
  int proseInk = 0;
  for (int y = 900; y < 1600; ++y)
    for (int x = kNavX0 + 8; x < kNavX1 - 8; ++x) {
      const uint8_t* p = &image[(size_t(y - end.top) * W + size_t(x)) * 4];
      proseInk += (p[0] < 100 && p[1] < 100 && p[2] < 100);
    }
  check("re-stuck loose part: every frame placed", followed);
  check(("re-stuck loose part: rating bars intact (" + std::to_string(barPixels) + "/" +
         std::to_string(barExpected) + ")").c_str(),
        barPixels * 10 >= barExpected * 9);
  check(("re-stuck loose part: mid-page prose in column intact (ink=" + std::to_string(proseInk) + ")").c_str(),
        proseInk > 500);
}

// #3657: a shop's white page turns black on the way down, or the other way
// round, under bars that stay. put.gd went on taking the first colour for the
// page's: white areas came where the page is black, and with a dark button or
// bar whole headings and paragraphs went missing. And what must stay as it is:
// a banner in the colour of a card or of the page's dark part is kept out.
struct PageTurn {
  const char* name;
  uint32_t first, second;        // the page's colour before and after row 2200
  uint32_t card;                 // cards on the first colour; 0 none
  uint32_t header, foot;         // bars across the frame, 60 and 130 rows; 0 none
  bool late;                     // the bar at the bottom opens on the way
  uint32_t button;               // a small one in the corner; 0 none
};

void testPageTurns(const PageTurn& p, const std::vector<int>& steps) {
  constexpr int W = 800, H = 600, kTurn = 2200, kEnd = 5200;
  constexpr uint32_t kLight = 0xebebeb, kDark = 0x191919;
  static const char* const words[] = {"lantern", "morning", "wooden", "garden", "ladder", "button", "silver",
                                      "quiet",   "sandy",   "stone",  "kettle", "beach",  "copper", "paper"};
  const auto ink = [&](uint32_t on) { return (on & 0xff) > 0x80 ? kDark : kLight; };
  std::mt19937 any(3657);  // no two lines alike, or a step could land on another one
  const auto prose = [&](Buf& b, int x, int y, int count, uint32_t on, int letter) {
    std::string text = std::to_string(100 + any() % 900) + " ";
    for (int k = 0; k < count; ++k) text += std::string(words[any() % 14]) + " ";
    drawLetters(b, x, y, text, ink(on), letter, letter + letter / 2);
  };
  Buf page{W, kEnd, std::vector<uint8_t>(size_t(W) * size_t(kEnd) * 4, 255)};
  fillBox(page, 0, 0, W, kTurn, p.first);
  fillBox(page, 0, kTurn, W, kEnd, p.second);
  for (int y = 40, k = 0; y < kEnd - 200; ++k) {
    const uint32_t on = y < kTurn ? p.first : p.second;
    if (p.first != p.second && y < kTurn && y > kTurn - 200) {
      y = kTurn + 40;
      continue;
    }
    prose(page, 80, y, 2 + k % 2, on, 16);
    y += 50;
    for (int n = 2 + k * 3 % 5; n > 0; --n, y += 24) prose(page, 80, y, 6 + n % 3, on, 8);
    y += 30 + k * 37 % 90;
    if (p.card && (p.first == p.second ? y < kEnd - 560 : y < kTurn - 560)) {
      fillBox(page, 80, y, 720, y + 240, p.card);
      prose(page, 100, y + 20, 3, p.card, 16);
      for (int n = 0; n < 6; ++n) prose(page, 100, y + 60 + 26 * n, 8, p.card, 8);
      y += 280;
    }
  }
  const auto bar = [&](int h, uint32_t on, bool top) {
    Buf b{W, h, std::vector<uint8_t>(size_t(W) * size_t(h) * 4, 255)};
    fillBox(b, 0, 0, W, h, on);
    if (h > 90)
      for (int n = 0; n < 3; ++n) prose(b, 60, 20 + 34 * n, 6, on, 8);
    else
      prose(b, 60, h / 2 - 6, 4, on, 8);
    fillBox(b, 620, h / 2 - 16, 740, h / 2 + 16, 0x3366cc);
    fillBox(b, 0, top ? h - 1 : 0, W, top ? h : 1, (on & 0xff) > 0x80 ? 0xd7d7d7 : 0x3c3c3c);
    return b;
  };
  const Buf header = bar(60, p.header, true), foot = bar(130, p.foot, false);
  const auto over = [&](Buf& f, const Buf& what, int y) {
    std::memcpy(&f.px[size_t(y) * W * 4], what.px.data(), what.px.size());
  };
  MemoryCanvas canvas(W);
  ScrollTracker tracker(canvas);
  long long at = 0;
  bool followed = true;
  int placed = 0, frames = 0;
  for (int y = 0, n = 0;; ++n) {
    Buf f = cropFrame(page, y, H);
    if (p.header) over(f, header, 0);
    if (p.foot && (!p.late || y >= kEnd * 2 / 5)) over(f, foot, H - 130);
    if (p.button) {
      fillBox(f, 670, 546, 780, 580, p.button);
      drawLetters(f, 690, 556, "Ask us", ink(p.button), 12, 14);
    }
    const TrackResult r = tracker.addFrame(f.view(), {}, at += 100);
    // A frame it isn't sure of may be left out; a wrong place may not.
    placed += r.status == TrackStatus::Placed;
    ++frames;
    followed &= r.status != TrackStatus::Placed || r.position == y;
    if (y == kEnd - H) break;
    y = std::min(kEnd - H, y + steps[size_t(n) % steps.size()]);
  }
  const TrackTotals t = tracker.finish();
  const std::string name = std::string("a page that changes colour, ") + p.name + " (steps of " + std::to_string(steps[0]) + "): ";
  const bool whole = followed && 4 * placed >= 3 * frames && t.top == 0 && t.bottom == kEnd;
  check((name + "followed, " + std::to_string(placed) + " of " + std::to_string(frames)).c_str(), whole);
  if (!whole) return;
  const std::vector<uint8_t> image = canvas.image(0, kEnd);
  // Not the first and the last screenful: what the bars leave there has nothing to do with the page's colour.
  int wrong = 0, first = -1, last = -1;
  for (int y = H; y < kEnd - H; ++y)
    for (int c = 0; c < W / 8; ++c) {
      bool same = true;
      for (int x = c * 8; x < c * 8 + 8 && same; ++x)
        for (size_t k = 0; k < 3; ++k) {
          const size_t i = (size_t(y) * W + size_t(x)) * 4 + k;
          same &= std::abs(int(image[i]) - int(page.px[i])) <= 24;
        }
      if (same) continue;
      ++wrong;
      if (first < 0) first = y;
      last = y;
    }
  check((name + "the page is whole, " + std::to_string(wrong) + " pieces of 8 pixels wrong, rows " + std::to_string(first) + " to " +
         std::to_string(last)).c_str(), wrong <= 40);
}

// #3657 (frame.work regression): a split-colour hero and tall centered coloured
// product cards on white outer margins must not take over the page colour and
// paint coloured stripes into the margins or neighbouring cards, while the
// full-width dark footer at the end still switches cleanly.
void testFramedCardsKeepPageColour(const std::vector<int>& steps) {
  constexpr int W = 960, H = 600, kEnd = 5000;
  constexpr uint32_t kWhite = 0xffffff, kBar = 0xfafaf9, kLight = 0xebebeb, kDark = 0x191919;
  static const char* const words[] = {"lantern", "morning", "wooden", "garden", "ladder", "button", "silver",
                                      "quiet",   "sandy",   "stone",  "kettle", "beach",  "copper", "paper"};
  const auto ink = [](uint32_t on) {
    const int luma = int(on & 0xff) + int((on >> 8) & 0xff) + int((on >> 16) & 0xff);
    return luma > 384 ? kDark : kLight;
  };
  std::mt19937 any(365702);
  const auto prose = [&](Buf& b, int x, int y, int count, uint32_t on, int letter) {
    std::string text = std::to_string(100 + any() % 900) + " ";
    for (int k = 0; k < count; ++k) text += std::string(words[any() % 14]) + " ";
    drawLetters(b, x, y, text, ink(on), letter, letter + letter / 2);
  };
  Buf page{W, kEnd, std::vector<uint8_t>(size_t(W) * size_t(kEnd) * 4, 255)};
  fillBox(page, 0, 0, W, kEnd, kWhite);
  // Full-bleed photographic hero whose left and right edges disagree in colour
  // (shaded like a real photo so the page's plain background starts light).
  for (int y = 0; y < 640; ++y)
    for (int x = 0; x < W; ++x) {
      const bool left = x < W / 2;
      const int v = ((x / 4 + y / 4) % 19) * 2;
      uint8_t* px = &page.px[(size_t(y) * W + size_t(x)) * 4];
      px[0] = uint8_t((left ? 0x12 : 0x17) + v);
      px[1] = uint8_t((left ? 0x19 : 0x71) + v);
      px[2] = uint8_t((left ? 0x21 : 0x87) + v);
      px[3] = 255;
    }
  for (int y = 90; y < 580; y += 54) prose(page, 80, y, 6, 0x121921, 14);
  // Tall centered coloured cards with white outer margins [0, 80) and [880, 960).
  const uint32_t cards[] = {0x111111, 0xeda7be, 0x5abefd, 0x6a8d74, 0xebebeb};
  for (int i = 0; i < 5; ++i) {
    const int y0 = 680 + i * 620, y1 = y0 + 560;
    fillBox(page, 80, y0, W - 80, y1, cards[i]);
    prose(page, 120, y0 + 36, 3, cards[i], 16);
    for (int r = 0; r < 14; ++r) prose(page, 120, y0 + 92 + r * 30, 8, cards[i], 8);
  }
  // Full-width dark footer reaching both page edges.
  fillBox(page, 0, 3820, W, kEnd, 0x1f1f1f);
  for (int y = 3860; y < kEnd - 40; y += 36) prose(page, 80, y, 7, 0x1f1f1f, 8);

  Buf header{W, 60, std::vector<uint8_t>(size_t(W) * 60 * 4, 255)};
  fillBox(header, 0, 0, W, 60, kBar);
  prose(header, 60, 22, 5, kBar, 8);
  fillBox(header, W - 180, 14, W - 60, 46, 0x3366cc);
  fillBox(header, 0, 59, W, 60, 0xd7d7d7);

  MemoryCanvas canvas(W);
  ScrollTracker tracker(canvas);
  long long at = 0;
  bool followed = true;
  int placed = 0, frames = 0;
  for (int y = 0, n = 0;; ++n) {
    Buf f = cropFrame(page, y, H);
    std::memcpy(f.px.data(), header.px.data(), header.px.size());
    const TrackResult r = tracker.addFrame(f.view(), {}, at += 100);
    placed += r.status == TrackStatus::Placed;
    ++frames;
    followed &= r.status != TrackStatus::Placed || r.position == y;
    if (y == kEnd - H) break;
    y = std::min(kEnd - H, y + steps[size_t(n) % steps.size()]);
  }
  const TrackTotals t = tracker.finish();
  const std::string name = "a page with framed coloured cards (steps of " + std::to_string(steps[0]) + "): ";
  const bool whole = followed && 4 * placed >= 3 * frames && t.top == 0 && t.bottom == kEnd;
  check((name + "followed, " + std::to_string(placed) + " of " + std::to_string(frames)).c_str(), whole);
  if (!whole) return;
  const std::vector<uint8_t> image = canvas.image(0, kEnd);
  int wrong = 0, first = -1, last = -1;
  for (int y = H; y < kEnd - H; ++y)
    for (int c = 0; c < W / 8; ++c) {
      bool same = true;
      for (int x = c * 8; x < c * 8 + 8 && same; ++x)
        for (size_t k = 0; k < 3; ++k) {
          const size_t i = (size_t(y) * W + size_t(x)) * 4 + k;
          same &= std::abs(int(image[i]) - int(page.px[i])) <= 24;
        }
      if (same) continue;
      ++wrong;
      if (first < 0) first = y;
      last = y;
    }
  check((name + "margins and cards stay whole, " + std::to_string(wrong) + " pieces of 8 pixels wrong, rows " + std::to_string(first) +
         " to " + std::to_string(last)).c_str(), wrong <= 40);
}

// #3657 (boxed layout): scrolling grey gutters around a white content column
// containing a tall dark section must not switch the page colour to the gutter
// grey and damage the white column once white content resumes.
void testBoxedLayoutDoesNotSwitchToGutter(const std::vector<int>& steps) {
  constexpr int W = 960, H = 600, kEnd = 4600, kGutter = 96;
  constexpr uint32_t kWhite = 0xffffff, kGutterCol = 0x808080, kBlack = 0x000001, kLight = 0xebebeb, kDark = 0x191919;
  static const char* const words[] = {"lantern", "morning", "wooden", "garden", "ladder", "button", "silver",
                                      "quiet",   "sandy",   "stone",  "kettle", "beach",  "copper", "paper"};
  const auto ink = [](uint32_t on) { return (on & 0xff) > 0x80 ? kDark : kLight; };
  std::mt19937 any(365703);
  const auto prose = [&](Buf& b, int x, int y, int count, uint32_t on, int letter) {
    std::string text = std::to_string(100 + any() % 900) + " ";
    for (int k = 0; k < count; ++k) text += std::string(words[any() % 14]) + " ";
    drawLetters(b, x, y, text, ink(on), letter, letter + letter / 2);
  };
  Buf page{W, kEnd, std::vector<uint8_t>(size_t(W) * size_t(kEnd) * 4, 255)};
  fillBox(page, 0, 0, W, kEnd, kGutterCol);
  fillBox(page, kGutter, 0, W - kGutter, kEnd, kWhite);
  // Tall dark section inside the white content column (taller than the viewport).
  fillBox(page, kGutter, 1000, W - kGutter, 2600, kBlack);
  for (int y = 40, k = 0; y < kEnd - 80; ++k) {
    if (y > 900 && y < 1000) {
      y = 1040;
      continue;
    }
    if (y > 2500 && y < 2600) {
      y = 2640;
      continue;
    }
    const uint32_t on = (y >= 1000 && y < 2600) ? kBlack : kWhite;
    prose(page, kGutter + 40, y, 2 + k % 2, on, 16);
    y += 50;
    for (int n = 2 + k * 3 % 4; n > 0 && y < kEnd - 80; --n, y += 26) prose(page, kGutter + 40, y, 6 + n % 3, on, 8);
    y += 30 + k * 29 % 60;
  }

  // Fixed bars in the outer gutter colour: once a broken switch adopts the
  // gutter grey as the page background, these bars stop being held back and
  // paint grey blocks over the resumed white content column.
  Buf header{W, 60, std::vector<uint8_t>(size_t(W) * 60 * 4, 255)};
  fillBox(header, 0, 0, W, 60, kGutterCol);
  prose(header, 60, 22, 5, kGutterCol, 8);
  fillBox(header, W - 180, 14, W - 60, 46, 0x3366cc);
  fillBox(header, 0, 59, W, 60, 0x555555);

  Buf foot{W, 130, std::vector<uint8_t>(size_t(W) * 130 * 4, 255)};
  fillBox(foot, 0, 0, W, 130, kGutterCol);
  for (int n = 0; n < 3; ++n) prose(foot, 60, 20 + 34 * n, 6, kGutterCol, 8);
  fillBox(foot, W - 180, 48, W - 60, 84, 0x3366cc);
  fillBox(foot, 0, 0, W, 1, 0x555555);

  MemoryCanvas canvas(W);
  ScrollTracker tracker(canvas);
  long long at = 0;
  bool followed = true;
  int placed = 0, frames = 0;
  for (int y = 0, n = 0;; ++n) {
    Buf f = cropFrame(page, y, H);
    std::memcpy(f.px.data(), header.px.data(), header.px.size());
    std::memcpy(&f.px[size_t(H - 130) * W * 4], foot.px.data(), foot.px.size());
    const TrackResult r = tracker.addFrame(f.view(), {}, at += 100);
    placed += r.status == TrackStatus::Placed;
    ++frames;
    followed &= r.status != TrackStatus::Placed || r.position == y;
    if (y == kEnd - H) break;
    y = std::min(kEnd - H, y + steps[size_t(n) % steps.size()]);
  }
  const TrackTotals t = tracker.finish();
  const std::string name = "a boxed layout with grey gutters (steps of " + std::to_string(steps[0]) + "): ";
  const bool whole = followed && 4 * placed >= 3 * frames && t.top == 0 && t.bottom == kEnd;
  check((name + "followed, " + std::to_string(placed) + " of " + std::to_string(frames)).c_str(), whole);
  if (!whole) return;
  const std::vector<uint8_t> image = canvas.image(0, kEnd);
  // Check that the resumed white content column [2640, kEnd - H) stays clean
  // (the grey gutters never took over as the page colour and caused white bars
  // to punch holes into the white content).
  int wrongWhite = 0, first = -1, last = -1;
  for (int y = 2640; y < kEnd - H; ++y)
    for (int c = kGutter / 8; c < (W - kGutter) / 8; ++c) {
      bool same = true;
      for (int x = c * 8; x < c * 8 + 8 && same; ++x)
        for (size_t k = 0; k < 3; ++k) {
          const size_t i = (size_t(y) * W + size_t(x)) * 4 + k;
          same &= std::abs(int(image[i]) - int(page.px[i])) <= 24;
        }
      if (same) continue;
      ++wrongWhite;
      if (first < 0) first = y;
      last = y;
    }
  check((name + "resumed white column stays whole, " + std::to_string(wrongWhite) + " pieces of 8 pixels wrong, rows " +
         std::to_string(first) + " to " + std::to_string(last)).c_str(), wrongWhite <= 40);
}

// #3657: when a white product page turns full-width black, thick white heading
// strokes and bright white keycap details can still contribute 10-35% white
// samples to stepBg while moving rows' outer edges are already 100% black.
// The page must still switch promptly so sticky white bars do not stamp white
// bands across the black section.
void testWhiteToBlackWithBrightHeadings(const std::vector<int>& steps) {
  constexpr int W = 960, H = 600, kTurn = 1800, kEnd = 4600;
  constexpr uint32_t kWhite = 0xffffff, kBlack = 0x000001, kLight = 0xebebeb, kDark = 0x191919;
  static const char* const words[] = {"lantern", "morning", "wooden", "garden", "ladder", "button", "silver",
                                      "quiet",   "sandy",   "stone",  "kettle", "beach",  "copper", "paper"};
  const auto ink = [](uint32_t on) { return (on & 0xff) > 0x80 ? kDark : kLight; };
  std::mt19937 any(365704);
  const auto prose = [&](Buf& b, int x, int y, int count, uint32_t on, int letter) {
    std::string text = std::to_string(100 + any() % 900) + " ";
    for (int k = 0; k < count; ++k) text += std::string(words[any() % 14]) + " ";
    drawLetters(b, x, y, text, ink(on), letter, letter + letter / 2);
  };
  Buf page{W, kEnd, std::vector<uint8_t>(size_t(W) * size_t(kEnd) * 4, 255)};
  fillBox(page, 0, 0, W, kTurn, kWhite);
  fillBox(page, 0, kTurn, W, kEnd, kBlack);
  for (int y = 40, k = 0; y < kTurn - 140; ++k) {
    prose(page, 80, y, 2 + k % 2, kWhite, 16);
    y += 48;
    for (int n = 2 + k % 3; n > 0 && y < kTurn - 140; --n, y += 24) prose(page, 80, y, 7, kWhite, 8);
    y += 36;
  }
  // Dark section with bold headings whose thick horizontal white bars enclose
  // dark letter counters (creating plain white rows immediately above and below
  // textured cells) and small white keycap badges alongside regular white prose.
  for (int y = kTurn + 60, k = 0; y < kEnd - 180; ++k) {
    // Thick white heading block with dark interior slits (mimics large bold white
    // display headings / white keycaps with black legends on a black section).
    for (int col = 0; col < 5; ++col) {
      const int bx = 180 + col * 112;
      fillBox(page, bx, y, bx + 84, y + 40, kWhite);
      prose(page, bx + 8, y + 12, 1, kWhite, 8);
    }
    y += 58;
    for (int n = 0; n < 3 && y < kEnd - 180; ++n, y += 24) prose(page, 120, y, 7, kBlack, 8);
    y += 44;
  }

  Buf header{W, 60, std::vector<uint8_t>(size_t(W) * 60 * 4, 255)};
  fillBox(header, 0, 0, W, 60, kWhite);
  prose(header, 60, 22, 5, kWhite, 8);
  fillBox(header, W - 180, 14, W - 60, 46, 0x3366cc);
  fillBox(header, 0, 59, W, 60, 0xd7d7d7);

  Buf foot{W, 76, std::vector<uint8_t>(size_t(W) * 76 * 4, 255)};
  fillBox(foot, 0, 0, W, 76, kWhite);
  prose(foot, 60, 26, 5, kWhite, 8);
  fillBox(foot, W - 180, 18, W - 60, 56, 0x3366cc);
  fillBox(foot, 0, 0, W, 1, 0xd7d7d7);

  MemoryCanvas canvas(W);
  ScrollTracker tracker(canvas);
  long long at = 0;
  bool followed = true;
  int placed = 0, frames = 0;
  for (int y = 0, n = 0;; ++n) {
    Buf f = cropFrame(page, y, H);
    std::memcpy(f.px.data(), header.px.data(), header.px.size());
    std::memcpy(&f.px[size_t(H - 76) * W * 4], foot.px.data(), foot.px.size());
    const TrackResult r = tracker.addFrame(f.view(), {}, at += 100);
    placed += r.status == TrackStatus::Placed;
    ++frames;
    followed &= r.status != TrackStatus::Placed || r.position == y;
    if (y == kEnd - H) break;
    y = std::min(kEnd - H, y + steps[size_t(n) % steps.size()]);
  }
  const TrackTotals t = tracker.finish();
  const std::string name = "white to black with bright white headings (steps of " + std::to_string(steps[0]) + "): ";
  const bool whole = followed && 4 * placed >= 3 * frames && t.top == 0 && t.bottom == kEnd;
  check((name + "followed, " + std::to_string(placed) + " of " + std::to_string(frames)).c_str(), whole);
  if (!whole) return;
  const std::vector<uint8_t> image = canvas.image(0, kEnd);
  int wrong = 0, first = -1, last = -1;
  for (int y = kTurn + 80; y < kEnd - H; ++y)
    for (int c = 0; c < W / 8; ++c) {
      bool same = true;
      for (int x = c * 8; x < c * 8 + 8 && same; ++x)
        for (size_t k = 0; k < 3; ++k) {
          const size_t i = (size_t(y) * W + size_t(x)) * 4 + k;
          same &= std::abs(int(image[i]) - int(page.px[i])) <= 24;
        }
      if (same) continue;
      ++wrong;
      if (first < 0) first = y;
      last = y;
    }
  check((name + "dark section stays whole, " + std::to_string(wrong) + " pieces of 8 pixels wrong, rows " +
         std::to_string(first) + " to " + std::to_string(last)).c_str(), wrong <= 40);
}

// #3657 (non-switching controls): a dark hero photo, a tall dark card and a
// tall dark code block on a white page must not switch the page colour away
// from white and let a dark sticky banner bleed across the white content.
void testWhitePageDarkBlocksKeepPageColour(const std::vector<int>& steps) {
  constexpr int W = 960, H = 600, kEnd = 4600;
  constexpr uint32_t kWhite = 0xffffff, kDark = 0x16181d, kCode = 0x16181d, kLight = 0xebebeb, kInk = 0x191919;
  static const char* const words[] = {"lantern", "morning", "wooden", "garden", "ladder", "button", "silver",
                                      "quiet",   "sandy",   "stone",  "kettle", "beach",  "copper", "paper"};
  std::mt19937 any(365705);
  const auto prose = [&](Buf& b, int x, int y, int count, uint32_t fg, int letter) {
    std::string text = std::to_string(100 + any() % 900) + " ";
    for (int k = 0; k < count; ++k) text += std::string(words[any() % 14]) + " ";
    drawLetters(b, x, y, text, fg, letter, letter + letter / 2);
  };
  Buf page{W, kEnd, std::vector<uint8_t>(size_t(W) * size_t(kEnd) * 4, 255)};
  fillBox(page, 0, 0, W, kEnd, kWhite);
  // White intro so initial page colour is white.
  for (int y = 40; y < 560; y += 36) prose(page, 80, y, 7, kInk, 8);
  // 1) Full-bleed dark photographic hero (textured gradient edges, not flat colour).
  for (int y = 620; y < 1260; ++y)
    for (int x = 0; x < W; ++x) {
      const int g = ((x * 3 + y * 5) % 23) + (x * 24) / W;
      uint8_t* px = &page.px[(size_t(y) * W + size_t(x)) * 4];
      px[0] = uint8_t(0x10 + g);
      px[1] = uint8_t(0x14 + g);
      px[2] = uint8_t(0x1a + g);
      px[3] = 255;
    }
  for (int y = 680; y < 1200; y += 52) prose(page, 100, y, 6, kLight, 14);
  for (int y = 1320; y < 1640; y += 34) prose(page, 80, y, 7, kInk, 8);
  // 2) Tall centered dark card on white outer margins.
  fillBox(page, 96, 1680, W - 96, 2420, kDark);
  prose(page, 132, 1716, 3, kLight, 16);
  for (int y = 1776; y < 2380; y += 32) prose(page, 132, y, 7, kLight, 8);
  for (int y = 2480; y < 2800; y += 34) prose(page, 80, y, 7, kInk, 8);
  // 3) Tall centered dark code block on white outer margins.
  fillBox(page, 96, 2840, W - 96, 3660, kCode);
  for (int y = 2876; y < 3620; y += 26) prose(page, 124, y, 8, 0xd8dee9, 8);
  for (int y = 3720; y < kEnd - 80; y += 34) prose(page, 80, y, 7, kInk, 8);

  // Dark sticky banner matching the card/code-block colour: if any of the three
  // dark blocks wrongly switched activeBgColour_ to kDark, this banner would
  // stop being held back and stamp dark stripes over the white prose below.
  Buf foot{W, 100, std::vector<uint8_t>(size_t(W) * 100 * 4, 255)};
  fillBox(foot, 0, 0, W, 100, kDark);
  for (int n = 0; n < 2; ++n) prose(foot, 60, 22 + 36 * n, 6, kLight, 8);
  fillBox(foot, W - 180, 28, W - 60, 68, 0x3366cc);
  fillBox(foot, 0, 0, W, 1, 0x444444);

  MemoryCanvas canvas(W);
  ScrollTracker tracker(canvas);
  long long at = 0;
  bool followed = true;
  int placed = 0, frames = 0;
  for (int y = 0, n = 0;; ++n) {
    Buf f = cropFrame(page, y, H);
    if (y >= 1100) std::memcpy(&f.px[size_t(H - 100) * W * 4], foot.px.data(), foot.px.size());
    const TrackResult r = tracker.addFrame(f.view(), {}, at += 100);
    placed += r.status == TrackStatus::Placed;
    ++frames;
    followed &= r.status != TrackStatus::Placed || r.position == y;
    if (y == kEnd - H) break;
    y = std::min(kEnd - H, y + steps[size_t(n) % steps.size()]);
  }
  const TrackTotals t = tracker.finish();
  const std::string name = "white page with dark hero photo, card and code block (steps of " + std::to_string(steps[0]) + "): ";
  const bool whole = followed && 4 * placed >= 3 * frames && t.top == 0 && t.bottom == kEnd;
  check((name + "followed, " + std::to_string(placed) + " of " + std::to_string(frames)).c_str(), whole);
  if (!whole) return;
  const std::vector<uint8_t> image = canvas.image(0, kEnd);
  int wrong = 0, first = -1, last = -1;
  for (int y = H; y < kEnd - H; ++y)
    for (int c = 0; c < W / 8; ++c) {
      bool same = true;
      for (int x = c * 8; x < c * 8 + 8 && same; ++x)
        for (size_t k = 0; k < 3; ++k) {
          const size_t i = (size_t(y) * W + size_t(x)) * 4 + k;
          same &= std::abs(int(image[i]) - int(page.px[i])) <= 24;
        }
      if (same) continue;
      ++wrong;
      if (first < 0) first = y;
      last = y;
    }
  check((name + "white page stays whole, " + std::to_string(wrong) + " pieces of 8 pixels wrong, rows " +
         std::to_string(first) + " to " + std::to_string(last)).c_str(), wrong <= 40);
}

void testPagesThatChangeColour() {
  constexpr uint32_t kWhite = 0xffffff, kBlack = 0x000001, kNavy = 0x0d1738, kTeal = 0x1a6b70;
  const std::vector<int> slow{23, 31, 27, 36}, mid{90, 71, 104, 83};
  for (const auto& steps : {slow, mid}) {
    testPageTurns({"white to black, white bars", kWhite, kBlack, 0, kWhite, kWhite, false, 0}, steps);
    testPageTurns({"black to white, black bars", kBlack, kWhite, 0, kBlack, kBlack, false, 0}, steps);
    testPageTurns({"white to black, a white banner that opens late", kWhite, kBlack, 0, 0, kWhite, true, 0}, steps);
    testPageTurns({"white to black, a white bar and a black button", kWhite, kBlack, 0, kWhite, 0, false, kBlack}, steps);
    // These come out whole without a rule for it, and have to go on doing so.
    testPageTurns({"white to black, a black button", kWhite, kBlack, 0, 0, 0, false, kBlack}, steps);
    testPageTurns({"black to white, a white button", kBlack, kWhite, 0, 0, 0, false, kWhite}, steps);
    testPageTurns({"white to black, a navy banner that opens late", kWhite, kBlack, 0, 0, kNavy, true, 0}, steps);
    testPageTurns({"white to navy, a navy banner that opens late", kWhite, kNavy, kNavy, 0, kNavy, true, 0}, steps);
    testPageTurns({"white throughout, teal cards and a teal banner that opens late", kWhite, kWhite, kTeal, 0, kTeal, true, 0}, steps);
    testFramedCardsKeepPageColour(steps);
    testBoxedLayoutDoesNotSwitchToGutter(steps);
    testWhiteToBlackWithBrightHeadings(steps);
    testWhitePageDarkBlocksKeepPageColour(steps);
  }
}

void testEditorWindows() {
  std::vector<int> wheel100, wheel125;
  for (int k = 0; k <= 65; k += 3) wheel100.push_back(k * 18);
  for (int k = 0; k <= 77; k += 3) wheel125.push_back(int(std::lround(k * 22.5)));
  testEditorLineNumbers(kEditor100, "by hand", wheel100);
  testEditorLineNumbers(kEditor100, "auto-scroll", {0, 72, 558, 972, 1170});
  testEditorLineNumbers(kEditor100, "auto-scroll again", {0, 90, 414, 810, 1170});
  testEditorLineNumbers(kEditor125, "by hand", wheel125);
  testEditorLineNumbers(kEditor125, "auto-scroll", {0, 90, 495, 900, 1305, 1710, 1733});
}

// #3658 Part 1: a sticky slideshow beside scrolling text changes slide width
// into margins already saved as plain white. observeDynamic must not mark
// those rows dynamic and paint the later slide halfway down the page.
void testSideSlideshowDoesNotOverwriteSavedRows() {
  constexpr int W = 960, H = 560, kStep = 64, kFrames = 18;
  const int pageH = (kFrames - 1) * kStep + H;
  Buf page = makeProse(W, pageH);
  fillBox(page, 0, 0, 360, pageH, 0xFFFFFFu);
  const auto drawPhoto = [](Buf& dst, int x0, int y0, int x1, int y1, uint32_t seed) {
    for (int y = std::max(0, y0); y < std::min(dst.h, y1); ++y)
      for (int x = std::max(0, x0); x < std::min(dst.w, x1); ++x) {
        const uint32_t h = (uint32_t(x / 3) * 2654435761u) ^ (uint32_t(y / 3) * 2246822519u) ^ (seed * 3266489917u);
        uint8_t* p = &dst.px[(size_t(y) * size_t(dst.w) + size_t(x)) * 4];
        p[0] = uint8_t(30 + (h & 127));
        p[1] = uint8_t(50 + ((h >> 8) & 127));
        p[2] = uint8_t(80 + ((h >> 16) & 127));
        p[3] = 255;
      }
  };
  MemoryCanvas canvas(W);
  ScrollTracker tracker(canvas);
  bool followed = true;
  for (int k = 0; k < kFrames; ++k) {
    const int pos = k * kStep;
    Buf f = cropFrame(page, pos, H);
    // Frames 0..9: narrow centre slideshow [120, 240) x [48, 420) plus a fixed
    // slideshow caption/dots strip [24, 336) x [440, 472) so outer bands hold
    // interior pinned blocks while margins [24, 112) and [248, 336) stay plain
    // white and get saved. At frames 10..12 three wide animated frames expand
    // into [24, 336) x [48, 420) over those already-saved white margin rows,
    // before returning to a narrow slide.
    if (k < 4) drawPhoto(f, 120, 48, 240, 420, 1);
    else if (k < 10) drawPhoto(f, 120, 48, 240, 420, 2);
    else if (k == 10) drawPhoto(f, 24, 48, 336, 420, 3);
    else if (k == 11) drawPhoto(f, 24, 48, 336, 420, 4);
    else if (k == 12) drawPhoto(f, 24, 48, 336, 420, 5);
    else drawPhoto(f, 120, 48, 240, 420, 6);
    drawPhoto(f, 24, 440, 336, 472, 99);
    const TrackResult r = tracker.addFrame(f.view(), {}, static_cast<long long>(k) * 100);
    followed &= r.status == TrackStatus::Placed && r.position == pos;
  }
  const TrackTotals t = tracker.finish();
  check("side slideshow: followed every frame", followed && t.top == 0 && t.bottom == pageH);
  if (t.bottom - t.top != pageH) return;
  const auto image = canvas.image(t.top, t.bottom);
  int mainBad = 0, marginScraps = 0;
  for (int y = 0; y < pageH; ++y) {
    for (int x = 368; x < W; ++x) {
      const size_t o = (size_t(y) * W + size_t(x)) * 4;
      mainBad += image[o] != page.px[o] || image[o + 1] != page.px[o + 1] || image[o + 2] != page.px[o + 2];
    }
    // Rows [688, 960) were already saved as plain white by frames 4..9 before
    // the wide animated transition at frames 10..12. observeDynamic must not
    // overwrite them.
    if (y >= 688 && y < 960) {
      for (int x = 24; x < 104; ++x) {
        const size_t o = (size_t(y) * W + size_t(x)) * 4;
        marginScraps += image[o] < 245 || image[o + 1] < 245 || image[o + 2] < 245;
      }
      for (int x = 256; x < 336; ++x) {
        const size_t o = (size_t(y) * W + size_t(x)) * 4;
        marginScraps += image[o] < 245 || image[o + 1] < 245 || image[o + 2] < 245;
      }
    }
  }
  check("side slideshow: main text stays identical", mainBad == 0);
  // Without Part 1, observeDynamic/snapshotDynamic overwrites >5,400 saved
  // margin pixels; with Part 1, those dynamic overwrites stay blocked.
  check("side slideshow: no scraps painted over saved margins", marginScraps < 2000);
}

// #3658 Part 3: a sticky photo advert beside scrolling prose above a fixed
// bottom bar leaves holes on larger scroll steps. finish() must not smear the
// advert's textured pixels down as vertical stripes, and must keep main text
// and the full-width dark footer intact.
void testStickyAdvertDoesNotSmearStripes() {
  constexpr int W = 800, H = 560, kStep = 180, kFrames = 14, kFooterH = 120;
  const int pageH = (kFrames - 1) * kStep + H;
  Buf page = makeProse(W, pageH);
  fillBox(page, 544, 0, W, pageH - kFooterH, 0xFFFFFFu);
  // Full-width dark footer at the end of the page.
  fillBox(page, 0, pageH - kFooterH, W, pageH, 0x1A2030u);
  drawLetters(page, 40, pageH - kFooterH + 36, "Footer Copyright Notice", 0xE6ECF5u, 10, 14);
  const auto drawAd = [](Buf& dst, int x0, int y0, int x1, int y1, uint32_t seed) {
    for (int y = std::max(0, y0); y < std::min(dst.h, y1); ++y)
      for (int x = std::max(0, x0); x < std::min(dst.w, x1); ++x) {
        const uint32_t h = (uint32_t(x) * 2654435761u) ^ (uint32_t(y) * 2246822519u) ^ (seed * 3266489917u);
        uint8_t* p = &dst.px[(size_t(y) * size_t(dst.w) + size_t(x)) * 4];
        p[0] = uint8_t(30 + (h & 180));
        p[1] = uint8_t(25 + ((h >> 8) & 170));
        p[2] = uint8_t(45 + ((h >> 16) & 190));
        p[3] = 255;
      }
  };
  MemoryCanvas canvas(W);
  ScrollTracker tracker(canvas);
  bool followed = true;
  for (int k = 0; k < kFrames; ++k) {
    const int pos = k * kStep;
    Buf f = cropFrame(page, pos, H);
    // Sticky top header y = [0, 48), sticky animated photo advert in right
    // column [560, 768), y = [48, 464), and fixed bottom cookie bar
    // y = [464, 560) so holes span directly below the advert down to the footer.
    fillBox(f, 0, 0, W, 48, 0xF2F2F2u);
    drawLetters(f, 40, 16, "Daily News   World   Live", 0x202020u, 10, 14);
    drawAd(f, 560, 48, 768, 464, uint32_t(k / 3 + 1));
    fillBox(f, 0, 464, W, H, 0x1B1F3Bu);
    drawLetters(f, 40, 496, "Accept Cookies   Reject", 0xFFFFFFu, 10, 14);
    const TrackResult r = tracker.addFrame(f.view(), {}, static_cast<long long>(k) * 100);
    followed &= r.status == TrackStatus::Placed && r.position == pos;
  }
  const TrackTotals t = tracker.finish();
  check("sticky advert: followed every frame", followed && t.top == 0 && t.bottom == pageH);
  if (t.bottom - t.top != pageH) return;
  const auto image = canvas.image(t.top, t.bottom);
  int mainBad = 0, holeScraps = 0, footerDark = 0;
  for (int y = 56; y < pageH - kFooterH - 16; ++y) {
    for (int x = 0; x < 528; ++x) {
      const size_t o = (size_t(y) * W + size_t(x)) * 4;
      mainBad += image[o] != page.px[o] || image[o + 1] != page.px[o + 1] || image[o + 2] != page.px[o + 2];
    }
    // Below the initial warmup steps, holes under the sticky advert must fill
    // with white page background instead of vertical stripes of advert pixels.
    if (y >= H + 3 * kStep && y < pageH - kFooterH - 80) {
      for (int x = 560; x < 768; ++x) {
        const size_t o = (size_t(y) * W + size_t(x)) * 4;
        holeScraps += image[o] < 245 || image[o + 1] < 245 || image[o + 2] < 245;
      }
    }
  }
  for (int y = pageH - kFooterH + 16; y < pageH - 88; ++y)
    for (int x = 40; x < 520; ++x) {
      const size_t o = (size_t(y) * W + size_t(x)) * 4;
      footerDark += image[o] < 100 && image[o + 1] < 100 && image[o + 2] < 100;
    }
  check("sticky advert: main text stays identical", mainBad == 0);
  check("sticky advert: dark footer preserved", footerDark > 1000);
  // Without Part 3, all 332,800 hole pixels fill with smeared advert stripes;
  // with Part 3, holes fill with plain white (>99% clean).
  check("sticky advert: no vertical stripes smeared into holes", holeScraps < 4096);
}

// #3658 regression guard: an in-page playing video (scrolling with the page,
// surrounded by prose) is still recognized as dynamic and written cleanly from
// a single frame rather than mixed across frames or blanked.
void testInPageVideoNotBrokenBySideColumnGuard() {
  constexpr int W = 800, H = 560, kStep = 64, kFrames = 16;
  constexpr int vx0 = 560, vx1 = 768, vy0 = 640, vy1 = 840;
  const int pageH = (kFrames - 1) * kStep + H;
  Buf page = makePage(W, pageH);
  const auto paintVideo = [](Buf& dst, int pos, int frameIdx) {
    // Distinct solid colour + moving bars per frame so any frame mixing shows
    // up immediately as mixed hues across rows.
    const uint8_t r = uint8_t(40 + (frameIdx * 37) % 180);
    const uint8_t g = uint8_t(60 + (frameIdx * 73) % 160);
    const uint8_t b = uint8_t(90 + (frameIdx * 53) % 140);
    for (int py = vy0; py < vy1; ++py) {
      const int y = py - pos;
      if (y < 0 || y >= dst.h) continue;
      for (int x = vx0; x < vx1; ++x) {
        const bool bar = ((py - vy0) / 8 + (x - vx0) / 8 + frameIdx) % 3 == 0;
        uint8_t* p = &dst.px[(size_t(y) * size_t(dst.w) + size_t(x)) * 4];
        p[0] = bar ? uint8_t(b / 2) : b;
        p[1] = bar ? uint8_t(g / 2) : g;
        p[2] = bar ? uint8_t(r / 2) : r;
        p[3] = 255;
      }
    }
  };
  MemoryCanvas canvas(W);
  ScrollTracker tracker(canvas);
  bool followed = true;
  for (int k = 0; k < kFrames; ++k) {
    const int pos = k * kStep;
    Buf f = cropFrame(page, pos, H);
    paintVideo(f, pos, k);
    const TrackResult r = tracker.addFrame(f.view(), {}, static_cast<long long>(k) * 100);
    followed &= r.status == TrackStatus::Placed && r.position == pos;
  }
  const TrackTotals t = tracker.finish();
  check("in-page side video: followed every frame", followed && t.top == 0 && t.bottom == pageH);
  if (t.bottom - t.top != pageH) return;
  const auto image = canvas.image(t.top, t.bottom);
  int bestMismatch = INT_MAX;
  for (int k = 0; k < kFrames; ++k) {
    Buf ref = page;
    paintVideo(ref, 0, k);
    int bad = 0;
    for (int y = vy0 + 8; y < vy1 - 8; ++y)
      for (int x = vx0 + 8; x < vx1 - 8; ++x) {
        const size_t o = (size_t(y) * W + size_t(x)) * 4;
        bad += image[o] != ref.px[o] || image[o + 1] != ref.px[o + 1] || image[o + 2] != ref.px[o + 2];
      }
    bestMismatch = std::min(bestMismatch, bad);
  }
  check("in-page side video: rendered cleanly from one frame", bestMismatch == 0);

  // Second scenario (R1-2 / R1-3): an in-page main-column video sharing a
  // band with a narrow 16 px sticky strip while a sticky changing slideshow
  // occupies the left rail (so skipBand, pinSideBand, wandBand, and stillBand
  // are all active on moving steps).
  {
    constexpr int W2 = 1040, svx0 = 560, svx1 = 768;
    Buf page2 = makePage(W2, pageH);
    const auto paintVideo2 = [](Buf& dst, int pos, int frameIdx) {
      const uint8_t r = uint8_t(40 + (frameIdx * 37) % 180);
      const uint8_t g = uint8_t(60 + (frameIdx * 73) % 160);
      const uint8_t b = uint8_t(90 + (frameIdx * 53) % 140);
      for (int py = vy0; py < vy1; ++py) {
        const int y = py - pos;
        if (y < 0 || y >= dst.h) continue;
        for (int x = svx0; x < svx1; ++x) {
          const bool bar = ((py - vy0) / 8 + (x - svx0) / 8 + frameIdx) % 3 == 0;
          uint8_t* p = &dst.px[(size_t(y) * size_t(dst.w) + size_t(x)) * 4];
          p[0] = bar ? uint8_t(b / 2) : b;
          p[1] = bar ? uint8_t(g / 2) : g;
          p[2] = bar ? uint8_t(r / 2) : r;
          p[3] = 255;
        }
      }
    };
    MemoryCanvas canvas2(W2);
    ScrollTracker tracker2(canvas2);
    bool followed2 = true;
    for (int k = 0; k < kFrames; ++k) {
      const int pos = k * kStep;
      Buf f = cropFrame(page2, pos, H);
      paintVideo2(f, pos, k);
      // Sticky changing slideshow in left rail [0, 224) (pins over k=0..3, then alternates).
      const bool bright = (k < 4 ? 1 : k) & 1;
      for (int y = 0; y < H; ++y)
        for (int x = 0; x < 224; ++x) {
          const bool stripe = (((x / 8) + y) & 1) != 0;
          const uint32_t col = bright ? (stripe ? 0xF0D050u : 0xD88030u) : (stripe ? 0x182858u : 0x285848u);
          uint8_t* p = &f.px[(size_t(y) * size_t(W2) + size_t(x)) * 4];
          p[0] = uint8_t(col & 0xFFu);
          p[1] = uint8_t((col >> 8) & 0xFFu);
          p[2] = uint8_t((col >> 16) & 0xFFu);
          p[3] = 255;
        }
      // Narrow 16 px sticky strip adjacent to the video inside the same voting band.
      fillBox(f, svx0 - 16, 120, svx0, 440, 0x334455u);
      const TrackResult r = tracker2.addFrame(f.view(), {}, static_cast<long long>(k) * 100);
      followed2 &= r.status == TrackStatus::Placed && r.position == pos;
    }
    const TrackTotals t2 = tracker2.finish();
    check("in-page video beside sticky slideshow and narrow strip: followed",
          followed2 && t2.top == 0 && t2.bottom == pageH);
    if (t2.bottom - t2.top == pageH) {
      const auto img2 = canvas2.image(t2.top, t2.bottom);
      int best2 = INT_MAX;
      for (int k = 0; k < kFrames; ++k) {
        Buf ref2 = page2;
        paintVideo2(ref2, 0, k);
        int bad = 0;
        for (int y = vy0 + 8; y < vy1 - 8; ++y)
          for (int x = svx0 + 8; x < svx1 - 8; ++x) {
            const size_t o = (size_t(y) * W2 + size_t(x)) * 4;
            bad += img2[o] != ref2.px[o] || img2[o + 1] != ref2.px[o + 1] || img2[o + 2] != ref2.px[o + 2];
          }
        best2 = std::min(best2, bad);
      }
      check("in-page video beside sticky slideshow and narrow strip: rendered cleanly from one frame", best2 == 0);
    }
  }
}

// #3658 regression guard: dark and coloured UI sidebars keep their uniform
// background colour when holes below them are filled by finish(), instead of
// turning into pageColour_.
void testDarkAndColouredSidebarsKeepBackground() {
  struct Case {
    const char* name;
    uint32_t pageBg, barBg, textFg;
  };
  const Case cases[] = {
      {"dark sidebar on light page", 0xFFFFFFu, 0x2B303Au, 0xE8ECF2u},
      {"coloured sidebar on off-white page", 0xF5F5F5u, 0x1D4E89u, 0xFFFFFFu},
  };
  for (const Case& tc : cases) {
    constexpr int W = 800, H = 560, kBarW = 224, kStep = 140, kFrames = 16;
    const int pageH = (kFrames - 1) * kStep + H;
    Buf page = makeProse(W, pageH);
    fillBox(page, 0, 0, kBarW, pageH, tc.pageBg);
    // Sidebar has a uniform background with menu labels; it sticks until the
    // final frames where it comes loose above a footer, leaving holes in
    // [H, barEnd - H) below its first-screen copy.
    Buf bar{kBarW, H, std::vector<uint8_t>(size_t(kBarW) * size_t(H) * 4, 255)};
    fillBox(bar, 0, 0, kBarW, H, tc.barBg);
    for (int i = 0; i < 10; ++i) drawLetters(bar, 20, 28 + 48 * i, "Menu Item", tc.textFg, 10, 14);
    MemoryCanvas canvas(W);
    ScrollTracker tracker(canvas);
    bool followed = true;
    const int barEnd = pageH - 180;
    for (int k = 0; k < kFrames; ++k) {
      const int pos = k * kStep;
      Buf f = cropFrame(page, pos, H);
      const int top = std::min(0, barEnd - H - pos);
      for (int y = std::max(0, top); y < std::min(H, top + H); ++y)
        std::memcpy(&f.px[size_t(y) * W * 4], &bar.px[size_t(y - top) * kBarW * 4], size_t(kBarW) * 4);
      // Small animated status badge (>= 4 blocks tall, < 10% of the sidebar) so
      // changingCol is active in those columns and isUniformSidebarGroup() must
      // recognize the uniform sidebar background rather than falling back to pageBg.
      if (top == 0) {
        const bool bright = (k < 4 ? 1 : k) & 1;
        for (int y = 8; y < 56; ++y)
          for (int x = 24; x < 56; ++x) {
            const bool stripe = (((x / 8) + y) & 1) != 0;
            const uint32_t col = bright ? (stripe ? 0xF0D050u : 0xD88030u) : (stripe ? 0x182858u : 0x285848u);
            uint8_t* p = &f.px[(size_t(y) * size_t(W) + size_t(x)) * 4];
            p[0] = uint8_t(col & 0xFFu);
            p[1] = uint8_t((col >> 8) & 0xFFu);
            p[2] = uint8_t((col >> 16) & 0xFFu);
            p[3] = 255;
          }
      }
      const TrackResult r = tracker.addFrame(f.view(), {}, static_cast<long long>(k) * 100);
      followed &= r.status == TrackStatus::Placed && r.position == pos;
    }
    const TrackTotals t = tracker.finish();
    check(tc.name, followed && t.top == 0 && t.bottom == pageH);
    if (t.bottom - t.top != pageH) continue;
    const auto image = canvas.image(t.top, t.bottom);
    int wrongBg = 0;
    for (int y = H + 40; y < barEnd - H - 40; ++y)
      for (int x = 16; x < kBarW - 16; ++x) {
        const size_t o = (size_t(y) * W + size_t(x)) * 4;
        const uint32_t got = uint32_t(image[o]) | (uint32_t(image[o + 1]) << 8) | (uint32_t(image[o + 2]) << 16);
        wrongBg += got != tc.barBg;
      }
    check(tc.name, wrongBg == 0);
  }
}

// #3658 regression guard: lazy-loaded pictures in a side column that start
// blank when entering the viewport and appear on subsequent frames are still
// captured cleanly rather than left blank or smeared.
void testLazyLoadedPicturesInSideColumn() {
  constexpr int W = 800, H = 560, kStep = 100, kFrames = 16;
  const int pageH = (kFrames - 1) * kStep + H;
  Buf page = makeProse(W, pageH);
  fillBox(page, 560, 0, W, pageH, 0xFFFFFFu);
  const int picsY[] = {680, 1080, 1480};
  Buf loaded = page;
  for (int i = 0; i < 3; ++i) fillNoise(loaded, 592, picsY[i], 752, picsY[i] + 120, uint32_t(10 + i));
  MemoryCanvas canvas(W);
  ScrollTracker tracker(canvas);
  bool followed = true;
  for (int k = 0; k < kFrames; ++k) {
    const int pos = k * kStep;
    Buf f = cropFrame(page, pos, H);
    // Each picture stays blank on the first frame it enters the viewport,
    // then finishes loading once its top is >= 160 px inside the viewport.
    for (int i = 0; i < 3; ++i) {
      if (picsY[i] <= pos + H - 160) {
        for (int py = picsY[i]; py < picsY[i] + 120; ++py) {
          const int y = py - pos;
          if (y >= 0 && y < H)
            std::memcpy(&f.px[(size_t(y) * W + 592) * 4], &loaded.px[(size_t(py) * W + 592) * 4], 160 * 4);
        }
      }
    }
    const TrackResult r = tracker.addFrame(f.view(), {}, static_cast<long long>(k) * 100);
    followed &= r.status == TrackStatus::Placed && r.position == pos;
  }
  const TrackTotals t = tracker.finish();
  check("lazy-loaded side pictures: followed every frame", followed && t.top == 0 && t.bottom == pageH);
  if (t.bottom - t.top != pageH) return;
  const auto image = canvas.image(t.top, t.bottom);
  int picBad = 0;
  for (int i = 0; i < 3; ++i)
    for (int y = picsY[i] + 8; y < picsY[i] + 112; ++y)
      for (int x = 600; x < 744; ++x) {
        const size_t o = (size_t(y) * W + size_t(x)) * 4;
        picBad += image[o] != loaded.px[o] || image[o + 1] != loaded.px[o + 1] || image[o + 2] != loaded.px[o + 2];
      }
  check("lazy-loaded side pictures: captured whole", picBad == 0);
}

// #3658 regression guard (25% vs 50% flat-background cutoff): dense monospace
// code on a light-grey code block (#EDEEF0) and dense bold words on a grey
// sidebar (#EEEEEE) leave ~35-49% exact background pixels in the 16 written
// rows above a hole. Even when those columns also held a changing header
// widget, finish() must keep the flat grey fill instead of cutting white
// stripes through the box (fails with a 50% cutoff, passes at 25%).
void testGreyCodeBlockAndSidebarKeepBackground() {
  struct Case {
    const char* name;
    int x0, x1;
    uint32_t boxBg;
  };
  const Case cases[] = {
      {"grey code block keeps background below dense text", 320, 512, 0xF0EEEDu},
      {"grey sidebar keeps background below bold words", 0, 192, 0xEEEEEEu},
  };
  const auto drawTicker = [](Buf& dst, int x0, int y0, int x1, int y1, uint32_t seed) {
    // Alternating dark/bright per-row-striped frames so every row has strong
    // vertical cellTex (8/8 rows per block), pinning over k=0..3 then marking
    // everWandering_ across 100% of [0, 128) on k>=4.
    const bool bright = (seed & 1u) != 0;
    for (int y = std::max(0, y0); y < std::min(dst.h, y1); ++y)
      for (int x = std::max(0, x0); x < std::min(dst.w, x1); ++x) {
        const bool stripe = (((x - x0) / 8 + (y - y0)) & 1) != 0;
        const uint32_t col = bright ? (stripe ? 0xF0D050u : 0xD88030u) : (stripe ? 0x182858u : 0x285848u);
        uint8_t* p = &dst.px[(size_t(y) * size_t(dst.w) + size_t(x)) * 4];
        p[0] = uint8_t(col & 0xFFu);
        p[1] = uint8_t((col >> 8) & 0xFFu);
        p[2] = uint8_t((col >> 16) & 0xFFu);
        p[3] = 255;
      }
  };
  constexpr int W = 1120, H = 512;
  // Twelve 45 px steps (45 % 4 == 1 so the 4-row text cycle never aliases at
  // d = 0) establish both the pinned changing header widget [0, 128) and page
  // motion across [128, 352), followed by a 240 px jump (495 -> 735, < H/2)
  // that leaves an unwritten hole band [839, 871) directly below dense text.
  const int positions[] = {0, 45, 90, 135, 180, 225, 270, 315, 360, 405, 450, 495, 735, 780, 825, 870, 915, 960, 1005};
  const int pageH = positions[std::size(positions) - 1] + H;
  for (const Case& tc : cases) {
    Buf page = makeProse(W, pageH);
    // Dense antialiased text rows over the flat grey box in a 4-row luminance
    // cycle so every row has vertical cellTex (pageMoved_ fires across the
    // whole scrolling band) while any 16-row (8x16 = 128 px) cell sample has
    // 56/128 (43.75%) exact boxBg (strictly modal: 56 vs 32 dark, 24 mid AA,
    // 16 light AA) — failing a 50% cutoff and passing at 25%.
    for (int y = 128; y < pageH - 64; ++y) {
      const int rm = y & 3;
      for (int x = tc.x0; x < tc.x1; ++x) {
        const uint32_t shift = (((uint32_t(y) * 2654435761u) ^ (uint32_t(x / 8) * 2246822519u)) >> 24) & 7u;
        const uint32_t m = (uint32_t(x & 7) + shift) & 7u;
        uint32_t col = tc.boxBg;
        if (rm == 0) {
          col = m < 6 ? tc.boxBg : 0xB2ACA6u;
        } else if (rm == 1) {
          col = m < 2 ? tc.boxBg : (m < 6 ? 0x221E1Au : 0x7A746Eu);
        } else if (rm == 2) {
          col = m < 4 ? tc.boxBg : (m < 6 ? 0x221E1Au : 0xB2ACA6u);
        } else {
          col = m < 2 ? tc.boxBg : (m < 4 ? 0x221E1Au : 0x7A746Eu);
        }
        uint8_t* p = &page.px[(size_t(y) * size_t(W) + size_t(x)) * 4];
        p[0] = uint8_t(col & 0xFFu);
        p[1] = uint8_t((col >> 8) & 0xFFu);
        p[2] = uint8_t((col >> 16) & 0xFFu);
        p[3] = 255;
      }
    }
    MemoryCanvas canvas(W);
    ScrollTracker tracker(canvas);
    bool followed = true;
    for (size_t k = 0; k < std::size(positions); ++k) {
      const int pos = positions[k];
      Buf f = cropFrame(page, pos, H);
      // Tall changing widget in [0, 128) pins over k=0..3 then alternates on
      // k>=4 so everWandering_ marks these columns as having held a changing
      // part, while a static sticky card in [352, 512) (< H/3) leaves a real
      // hole band [839, 871) across the 495 -> 735 scroll jump.
      drawTicker(f, tc.x0, 0, tc.x1, 128, uint32_t(k < 4 ? 1 : k));
      fillBox(f, tc.x0, 352, tc.x1, H, 0x243040u);
      for (int i = 0; i < 4; ++i) drawLetters(f, tc.x0 + 16, 356 + 38 * i, "Notice Banner", 0xFFFFFFu, 10, 14);
      const TrackResult r = tracker.addFrame(f.view(), {}, static_cast<long long>(k) * 100);
      followed &= r.status == TrackStatus::Placed && r.position == pos;
    }
    const TrackTotals t = tracker.finish();
    check(tc.name, followed && t.top == 0 && t.bottom == pageH);
    if (t.bottom - t.top != pageH) continue;
    const auto image = canvas.image(t.top, t.bottom);
    int wrongBg = 0;
    for (int y = 847; y < 863; ++y)
      for (int x = tc.x0 + 16; x < tc.x1 - 16; ++x) {
        const size_t o = (size_t(y) * size_t(W) + size_t(x)) * 4;
        const uint32_t got = uint32_t(image[o]) | (uint32_t(image[o + 1]) << 8) | (uint32_t(image[o + 2]) << 16);
        wrongBg += got != tc.boxBg;
      }
    check(tc.name, wrongBg == 0);
  }
}

// #3862: a sticky side column whose cards have 1-px horizontal borders over
// plain padding must leave no stray horizontal lines in the empty space below
// it, while keeping the column whole once and never dropping real scrolling
// 1-px rules (repeating or not), paused scrolls, reversals or slow scrolls.
void testStickySideColumnThinBorders() {
  constexpr int W = 960, H = 640;
  constexpr int kSideX0 = 608, kSideX1 = 912;

  const auto runSticky = [&](const char* label, uint32_t bg, uint32_t border, uint32_t text,
                             const std::vector<int>& stops, int stickAt) {
    int maxPos = 0;
    for (int s : stops) maxPos = std::max(maxPos, s);
    const int pageH = maxPos + H;
    Buf page = makeProse(W, pageH);
    // Repaint background/text for dark mode; clear the right side column.
    if (bg == 0x000000u) {
      for (size_t i = 0; i < page.px.size(); i += 4) {
        const bool isBg = page.px[i] > 200 && page.px[i + 1] > 200 && page.px[i + 2] > 200;
        const uint32_t col = isBg ? bg : text;
        page.px[i] = uint8_t(col & 0xFFu);
        page.px[i + 1] = uint8_t((col >> 8) & 0xFFu);
        page.px[i + 2] = uint8_t((col >> 16) & 0xFFu);
      }
    }
    fillBox(page, kSideX0 - 16, 0, W, pageH, bg);
    const auto drawCard = [&](Buf& dst, int y0, int y1, const char* title, int padTop = 24, bool rounded = false) {
      fillBox(dst, kSideX0, y0, kSideX1, y1, bg);
      // 1-px top and bottom borders separated from card text by padTop px plain padding.
      const int inset = rounded ? 4 : 0;
      fillBox(dst, kSideX0 + inset, y0, kSideX1 - inset, y0 + 1, border);
      fillBox(dst, kSideX0 + inset, y1 - 1, kSideX1 - inset, y1, border);
      drawLetters(dst, kSideX0 + 20, y0 + padTop, title, text, 8, 12);
      drawLetters(dst, kSideX0 + 20, y0 + padTop + 40, "Ada Quill", text, 8, 12);
      drawLetters(dst, kSideX0 + 20, y0 + padTop + 80, "Juno Blythe", text, 8, 12);
    };
    MemoryCanvas canvas(W);
    ScrollTracker tracker(canvas);
    bool followed = true;
    Buf firstFrame;
    for (size_t k = 0; k < stops.size(); ++k) {
      const int pos = stops[k];
      Buf f = cropFrame(page, pos, H);
      const int shift = std::min(pos, stickAt);
      drawCard(f, 200 - shift, 390 - shift, "Card One", 24, true);
      drawCard(f, 420 - shift, 610 - shift, "Who to follow", 24, true);
      if (k == 0) firstFrame = f;
      const TrackResult r = tracker.addFrame(f.view(), {}, static_cast<long long>(k) * 100);
      if (k > 0 && stops[k] == stops[k - 1])
        followed &= r.status == TrackStatus::NoMovement || r.status == TrackStatus::Placed;
      else
        followed &= r.status == TrackStatus::Placed && r.position == pos;
    }
    const TrackTotals t = tracker.finish();
    check((std::string(label) + ": followed every frame").c_str(), followed && t.top == 0 && t.bottom == pageH);
    if (t.bottom - t.top != pageH) return;
    const auto image = canvas.image(t.top, t.bottom);
    // Main column text stays intact.
    int mainBad = 0;
    for (int y = 24; y < pageH - 24; ++y)
      for (int x = 16; x < kSideX0 - 32; ++x) {
        const size_t o = (size_t(y) * W + size_t(x)) * 4;
        mainBad += image[o] != page.px[o] || image[o + 1] != page.px[o + 1] || image[o + 2] != page.px[o + 2];
      }
    check((std::string(label) + ": main prose intact").c_str(), mainBad == 0);
    // Sticky cards and their 1-px top/bottom borders are present once at the top.
    int cardInk = 0, borderHits = 0;
    for (int y = 200; y < 610; ++y)
      for (int x = kSideX0 + 16; x < kSideX1 - 16; ++x) {
        const size_t o = (size_t(y) * W + size_t(x)) * 4;
        const int diff = std::abs(int(image[o]) - int(bg & 0xFFu)) +
                         std::abs(int(image[o + 1]) - int((bg >> 8) & 0xFFu)) +
                         std::abs(int(image[o + 2]) - int((bg >> 16) & 0xFFu));
        cardInk += diff > 30;
      }
    for (int y : {200, 389, 420, 609}) {
      int matched = 0;
      for (int x = kSideX0 + 8; x < kSideX1 - 8; ++x) {
        const size_t o = (size_t(y) * W + size_t(x)) * 4;
        matched += image[o] == firstFrame.px[o] && image[o + 1] == firstFrame.px[o + 1] &&
                   image[o + 2] == firstFrame.px[o + 2];
      }
      borderHits += matched >= (kSideX1 - kSideX0 - 24);
    }
    check((std::string(label) + ": sticky column kept whole").c_str(), cardInk > 1000 && borderHits == 4);
    // No loose horizontal border lines anywhere below the sticky column (including the last frame).
    int looseLines = 0;
    for (int y = 640; y < pageH; ++y) {
      int nonBg = 0;
      for (int x = kSideX0 + 8; x < kSideX1 - 8; ++x) {
        const size_t o = (size_t(y) * W + size_t(x)) * 4;
        const int diff = std::abs(int(image[o]) - int(bg & 0xFFu)) +
                         std::abs(int(image[o + 1]) - int((bg >> 8) & 0xFFu)) +
                         std::abs(int(image[o + 2]) - int((bg >> 16) & 0xFFu));
        nonBg += diff > 24;
      }
      if (nonBg >= 8) ++looseLines;
    }
    check((std::string(label) + ": zero loose lines below sticky column").c_str(), looseLines == 0);
  };

  // 1. Dark sticky feed column (models #3862), scrolling 160 px then sticking.
  {
    std::vector<int> stops;
    for (int k = 0; k < 18; ++k) stops.push_back(k * 160);
    runSticky("sticky thin borders dark", 0x000000u, 0x2F3336u, 0xE7E9EAu, stops, 160);
  }
  // 2. Light sticky docs/news column, scrolling 160 px then sticking.
  {
    std::vector<int> stops;
    for (int k = 0; k < 18; ++k) stops.push_back(k * 160);
    runSticky("sticky thin borders light", 0xFFFFFFu, 0xCFD9DEu, 0x1A1E24u, stops, 160);
  }
  // 3. Down, pause, and straight back up to the top in one capture.
  {
    std::vector<int> stops;
    for (int k = 0; k < 12; ++k) stops.push_back(k * 140);
    stops.push_back(11 * 140);
    stops.push_back(11 * 140);
    for (int k = 10; k >= 0; --k) stops.push_back(k * 140);
    runSticky("sticky thin borders down-pause-up", 0x000000u, 0x2F3336u, 0xE7E9EAu, stops, 140);
  }
  // 4. Real scrolling side column with 1-px card borders + real 1-px table row
  //    rules in an otherwise empty side area: tested with normal steps,
  //    repeating-pitch steps, pause-and-resume, and slow 2-px steps.
  const auto runScrollingRules = [&](const char* label, const std::vector<int>& stops) {
    int maxPos = 0;
    for (int s : stops) maxPos = std::max(maxPos, s);
    const int pageH = maxPos + H;
    Buf page = makeProse(W, pageH);
    fillBox(page, kSideX0 - 16, 0, W, pageH, 0xFFFFFFu);
    // 1-px table rules every 40 px across the empty side area.
    for (int y = 40; y < pageH - 20; y += 40) fillBox(page, kSideX0, y, kSideX1, y + 1, 0xB8C2CCu);
    // Also a real scrolling bordered card in the side column.
    fillBox(page, kSideX0, 200, kSideX1, 201, 0x606870u);
    fillBox(page, kSideX0, 420, kSideX1, 421, 0x606870u);
    drawLetters(page, kSideX0 + 20, 260, "Scrolling Card", 0x1A1E24u, 8, 12);
    MemoryCanvas canvas(W);
    ScrollTracker tracker(canvas);
    bool followed = true;
    for (size_t k = 0; k < stops.size(); ++k) {
      Buf f = cropFrame(page, stops[k], H);
      const TrackResult r = tracker.addFrame(f.view(), {}, static_cast<long long>(k) * 100);
      if (k > 0 && stops[k] == stops[k - 1])
        followed &= r.status == TrackStatus::NoMovement || r.status == TrackStatus::Placed;
      else
        followed &= r.status == TrackStatus::Placed && r.position == stops[k];
    }
    const TrackTotals t = tracker.finish();
    check((std::string(label) + ": followed").c_str(), followed && t.top == 0 && t.bottom == pageH);
    if (t.bottom - t.top != pageH) return;
    const auto image = canvas.image(t.top, t.bottom);
    int ruleBad = 0;
    for (int y = 40; y < pageH - 20; y += 40)
      for (int x = kSideX0 + 8; x < kSideX1 - 8; ++x) {
        const size_t o = (size_t(y) * W + size_t(x)) * 4;
        ruleBad += image[o] != page.px[o] || image[o + 1] != page.px[o + 1] || image[o + 2] != page.px[o + 2];
      }
    check((std::string(label) + ": all 1-px table rules kept").c_str(), ruleBad == 0);
  };
  {
    std::vector<int> nonRepeat;
    for (int k = 0; k < 16; ++k) nonRepeat.push_back(k * 100);
    runScrollingRules("scrolling 1-px rules non-repeating", nonRepeat);
  }
  {
    // Exact multiple of 40-px rule pitch (d = 120), plus a mid-capture pause.
    std::vector<int> repeatPause;
    for (int k = 0; k < 8; ++k) repeatPause.push_back(k * 120);
    repeatPause.push_back(7 * 120);
    repeatPause.push_back(7 * 120);
    for (int k = 8; k < 16; ++k) repeatPause.push_back(k * 120);
    runScrollingRules("scrolling 1-px rules repeating pitch + pause", repeatPause);
  }
  {
    // Slow scrolling: both 2 px/frame (< learnMinStep) and 5 px/frame (>= learnMinStep
    // so learn() and thinStayed_ actually execute on every step).
    std::vector<int> slow2;
    for (int k = 0; k < 80; ++k) slow2.push_back(k * 2);
    runScrollingRules("scrolling 1-px rules slow 2px/frame", slow2);
    std::vector<int> slow5;
    for (int k = 0; k < 60; ++k) slow5.push_back(k * 5);
    runScrollingRules("scrolling 1-px rules slow 5px/frame", slow5);
  }
  // 5. Page-coloured bottom composer with a 1-px top border (both >= 8 px and
  //    < 8 px padding above its text, with plain middle between left label and
  //    right button): border must stay intact at the image's end with no stray
  //    lines in the body above it (Opus 5.5 review B1 & N4).
  for (int pad : {12, 4}) {
    constexpr int kCompH = 72;
    std::vector<int> stops;
    for (int k = 0; k < 16; ++k) stops.push_back(k * 140);
    const int pageH = stops.back() + H;
    Buf page = makeProse(W, pageH);
    MemoryCanvas canvas(W);
    ScrollTracker tracker(canvas);
    bool followed = true;
    for (size_t k = 0; k < stops.size(); ++k) {
      Buf f = cropFrame(page, stops[k], H);
      const int cy = H - kCompH;
      fillBox(f, 0, cy, W, H, 0xFFFFFFu);
      fillBox(f, 0, cy, W, cy + 1, 0xB8C2CCu);
      drawLetters(f, 24, cy + pad, "Write a reply...", 0x20262Eu, 8, 12);
      drawLetters(f, W - 96, cy + pad, "Send", 0x20262Eu, 8, 12);
      const TrackResult r = tracker.addFrame(f.view(), {}, static_cast<long long>(k) * 100);
      followed &= r.status == TrackStatus::Placed && r.position == stops[k];
    }
    const TrackTotals t = tracker.finish();
    const std::string tag = "bottom composer 1-px border pad=" + std::to_string(pad);
    check((tag + ": followed").c_str(), followed && t.top == 0 && t.bottom == pageH);
    if (t.bottom - t.top != pageH) continue;
    const auto image = canvas.image(t.top, t.bottom);
    const int endBorderY = pageH - kCompH;
    int borderPx = 0;
    for (int x = 32; x < W - 32; ++x) {
      const size_t o = (size_t(endBorderY) * W + size_t(x)) * 4;
      borderPx += image[o] == 0xCCu && image[o + 1] == 0xC2u && image[o + 2] == 0xB8u;
    }
    // Check no stray composer border stamped into the body above the composer.
    int strayInBody = 0;
    for (int k = 1; k + 1 < int(stops.size()); ++k) {
      const int sy = stops[size_t(k)] + (H - kCompH);
      int match = 0;
      for (int x = 32; x < W - 32; ++x) {
        const size_t o = (size_t(sy) * W + size_t(x)) * 4;
        match += image[o] == 0xCCu && image[o + 1] == 0xC2u && image[o + 2] == 0xB8u;
      }
      if (match > W / 2) ++strayInBody;
    }
    check((tag + ": end border preserved").c_str(), borderPx >= W - 96);
    check((tag + ": no stray lines in body").c_str(), strayInBody == 0);
  }
}

void testSidebars() {
  testStickySideColumnThinBorders();
  testSideSlideshowDoesNotOverwriteSavedRows();
  testStickyAdvertDoesNotSmearStripes();
  testInPageVideoNotBrokenBySideColumnGuard();
  testDarkAndColouredSidebarsKeepBackground();
  testLazyLoadedPicturesInSideColumn();
  testGreyCodeBlockAndSidebarKeepBackground();
  testEditorWindows();
  testSideMenuComesLoose();
  testLoosePartReSticksAtNewRow();
  testBarsReachTheirPlace();
  for (const Beside beside : {Beside::Nothing, Beside::List, Beside::Bar}) testPicturesSeenOnce(beside);
  testBoxScrollsOnInAMovingPage(150);
  testBoxScrollsOnInAMovingPage(380);
  testChatHighlight(true);
  testChatHighlight(false);
  testSidebarMarkerAndBarcodeBoundary();
  testSidebarFlushTextAndDividerBoundary();
  testSidebarStickyHeaderFooterEdges();
  testGenuineFixedColumnAndFloatingBoxBorders();
  testSidebarEdgeExclusionsReversalAndCap();
  testChatBars(24, {2, 6, 12, 14, 16, 16, 14, 12, 6, 2});
  // A longer first step carries the topic edge into the next block.
  testChatBars(12, {11, 3, 14, 16, 16, 14, 12, 8, 6});
}

// #3037: after a fast drag of the scrollbar Firefox shows the page with its
// top or its bottom still blank, and the whole page 25 to 80 ms later. The person scrolls,
// so nothing says how far the page went.
void testHalfDrawnFrames() {
  using namespace putgd::record;
  struct Shown {
    int64_t at;
    Buf frame;
  };
  struct Desktop : RunFrames, RunClock, RunInjector, SessionCanvas {
    MemoryCanvas canvas{800};
    std::vector<Shown> shown;
    size_t next = 0;
    int64_t time = 0, doneAt = 0;
    std::atomic<bool> stop{false}, discard{false};
    int64_t nowMs() override { return time; }
    void sleepMs(int ms) override { time += ms; }
    bool scroll(int) override { return true; }
    bool movePointer(int, int) override { return true; }
    std::optional<RunFrame> nextFrame(int ms) override {
      const int64_t until = time + ms;
      const bool comes = next < shown.size() && shown[next].at <= until;
      time = comes ? std::max(time, shown[next].at) : until;
      if (time >= doneAt) stop = true;
      if (!comes) return {};
      const Shown& s = shown[next++];
      return RunFrame{s.frame.view(), s.at};
    }
    void clear() override { canvas = MemoryCanvas(800); }
    long long top() const override { return canvas.top(); }
    long long bottom() const override { return canvas.bottom(); }
    bool readRow(long long y, uint8_t* p) const override { return canvas.readRow(y, p); }
    void writeSpan(long long y, int a, int b, const uint8_t* p) override { canvas.writeSpan(y, a, b, p); }
  };
  constexpr int H = 600;
  Buf page = makePage(800, 3000);
  // The page at y, with so many rows at the top still blank (less than 0: at the bottom).
  const auto at = [&](int y, int blank = 0) {
    Buf f = cropFrame(page, y, H);
    fillRect(f, 0, blank < 0 ? H + blank : 0, f.w, blank < 0 ? H : blank, 255, 255, 255);
    return f;
  };
  // Whether the image is the page from the highest place shown to the lowest,
  // and how many frames were held back.
  struct Outcome {
    bool exact = false;
    int held = 0;
    long long rows = 0;
    SessionEnd end = SessionEnd::Finished;
    long long byUser = 0, byPutgd = 0;
  };
  SessionOptions opts;
  const auto capture = [&](std::vector<Shown> shown, int first, int highest, int lowest, int64_t doneAt, int64_t autoAt = -1) {
    Desktop desktop;
    desktop.shown = std::move(shown);
    desktop.doneAt = doneAt;
    Outcome out;
    opts.onFrame = [&](const TrackResult& r, const TrackerHint&, int64_t) { out.held += r.reason == SkipReason::HalfDrawn; };
    if (autoAt >= 0) opts.request = [&] { const bool on = desktop.time >= autoAt; return std::pair<unsigned, bool>(on, on); };
    ScrollSession session(desktop, desktop, desktop, desktop, opts);
    out.end = session.run(desktop.stop, desktop.discard);
    out.byUser = session.stats().movedByUser;
    out.byPutgd = session.stats().movedByPutgd;
    const long long top = desktop.canvas.top(), bottom = desktop.canvas.bottom();
    out.rows = bottom - top;
    if (top != highest - first || bottom != lowest + H - first) return out;
    const auto image = desktop.canvas.image(top, bottom);
    out.exact = std::memcmp(image.data(), &page.px[size_t(highest) * size_t(page.w) * 4], image.size()) == 0;
    return out;
  };

  {
    // One to three such frames, then the whole page.
    std::vector<Shown> shown{{0, at(1000)}, {500, at(1120, 80)}, {545, at(1120)}};
    Outcome o = capture(shown, 1000, 1000, 1120, 1000);
    check("a half-drawn frame is not in the image", o.exact && o.held == 1);
    shown = {{0, at(1000)}, {500, at(740, 300)}, {525, at(740, 200)}, {550, at(740, 200)}, {575, at(740)}};
    o = capture(shown, 1000, 740, 1000, 1000);
    check("nor are three in a row", o.exact && o.held == 3);
    // The same place again, and only something else in the view has changed.
    shown = {{0, at(1000)}, {500, at(740, 300)}, {525, at(740, 300)}, {550, at(740)}};
    fillRect(shown[2].frame, 300, 450, 340, 470, 200, 30, 30);
    o = capture(shown, 1000, 740, 1000, 1000);
    check("nor two that differ elsewhere", o.exact && o.held == 2);
    // Below a header that stays, 72 rows high: its own rows are not blank ones.
    shown.clear();
    for (int y = 1000, n = 0; n < 10; y += 40, ++n) shown.push_back({n * 16, at(y)});
    shown.push_back({500, at(1200, 200)});
    shown.push_back({545, at(1200)});
    for (Shown& s : shown) {
      fillRect(s.frame, 0, 0, s.frame.w, 72, 41, 64, 99);
      fillNoise(s.frame, 40, 20, 400, 50, 1);
    }
    o = capture(shown, 1000, 1000, 1360, 1000);
    check("nor one below a header", o.held == 1 && o.rows == 960);
    for (const int blank : {-80, -300}) {
      shown = {{0, at(1000)}, {500, at(1120, blank)}, {545, at(1120)}};
      o = capture(shown, 1000, 1000, 1120, 1000);
      check("nor one with its bottom blank", o.exact && o.held == 1);
      shown = {{0, at(1000)}, {500, at(740, blank)}, {545, at(740)}};
      o = capture(shown, 1000, 740, 1000, 1000);
      check("nor above the last place", o.exact && o.held == 1);
    }
    // With a view between them in which nothing is drawn yet.
    shown = {{0, at(1000)}, {500, at(740, 300)}, {525, at(740, H)}, {550, at(740)}};
    o = capture(shown, 1000, 740, 1000, 1000);
    check("nor before a view without anything drawn", o.exact && o.held == 2);
    // Nor when the page went on to where nothing says how far it is.
    shown = {{0, at(1000)}, {500, at(740, 300)}, {527, at(2300)}};
    o = capture(shown, 1000, 1000, 1000, 1000);
    check("nor one the page left for good", o.exact && o.held == 1);
  }
  const Buf plain = page;
  {
    // The page has a gap as high as the part still blank, or begins with one.
    fillRect(page, 0, 1300, page.w, 1380, 255, 255, 255);
    check("a gap of the page is not the blank part",
          capture({{0, at(1000)}, {500, at(880, 80)}, {545, at(880)}}, 1000, 880, 1000, 1000).exact);
    page = plain;
    fillRect(page, 0, 1000, page.w, 1080, 255, 255, 255);
    check("nor is the page's own margin",
          capture({{0, at(1000)}, {500, at(1120, 144)}, {525, at(1120, 120)}, {550, at(1120)}}, 1000, 1000, 1120, 1000).exact);
    page = plain;
    fillRect(page, 0, 970, page.w, 1000, 255, 255, 255);
    const Outcome o = capture({{0, at(970)}, {500, at(1070, 90)}, {545, at(1070)}}, 970, 970, 1070, 1000);
    check("a blank part is not the margin the last frame had there", o.exact && o.held == 1);
    page = plain;
    // The part that is drawn begins below the space between two paragraphs, and the next frame begins in it.
    fillRect(page, 0, 984, page.w, 1000, 255, 255, 255);
    check("nor the space the next frame begins with",
          capture({{0, at(1000)}, {500, at(750, 234)}, {533, at(990)}}, 1000, 990, 1000, 1000).exact);
    page = plain;
  }
  // The page really is blank there.
  fillRect(page, 0, 700, page.w, 1000, 255, 255, 255);
  {
    const std::vector<Shown> jumped{{0, at(1000)}, {500, at(740)}};
    check("a blank part jumped to is in the image", capture(jumped, 1000, 740, 1000, 1000).exact);
    check("also when Done comes at once", capture(jumped, 1000, 740, 1000, 510).exact);
    // The page rests there and goes back: a desktop that sends only changes, and one that sends every frame.
    std::vector<Shown> back = jumped;
    back.push_back({1400, at(1000)});
    check("also when the page rested there", capture(back, 1000, 740, 1000, 2000).exact);
    back = jumped;
    for (int n = 1; n < 28; ++n) back.push_back({500 + n * 33, at(740)});
    back.push_back({1400, at(1000)});
    check("the same with every frame sent", capture(back, 1000, 740, 1000, 2000).exact);
    // Below a header the next view may have nothing else in it.
    const Buf gap = page;
    fillRect(page, 0, 300, page.w, 1000, 255, 255, 255);
    std::vector<Shown> under{{0, at(1000)}, {500, at(860)}, {516, at(380)}};
    page = gap;
    for (Shown& s : under) {
      fillRect(s.frame, 0, 0, s.frame.w, 72, 41, 64, 99);
      fillNoise(s.frame, 40, 20, 400, 50, 1);
    }
    check("a header alone drops nothing", capture(under, 1000, 860, 1000, 1000).rows == 740);
    // The second jump has only the first one's rows in common with the page before it.
    const std::vector<Shown> fast{{0, at(1200)}, {500, at(850)}, {516, at(560)}};
    const Outcome o = capture(fast, 1200, 560, 1200, 2000);
    check("a blank part passed quickly loses no rows", o.exact && o.held == 1);
    // The page turns round at once: the next frame shows only where the blank part begins.
    const Outcome turned = capture({{0, at(1000)}, {500, at(850)}, {516, at(960)}, {533, at(1100)}}, 1000, 850, 1100, 2000);
    check("nor does one left again at once", turned.exact && turned.held == 1);
  }
  {
    // The person rests there, then drags on: that a blank part was real says nothing about the next.
    const Outcome o = capture({{0, at(1000)}, {500, at(850)}, {1100, at(1300, 200)}, {1130, at(1300)}}, 1000, 850, 1300, 2000);
    check("after a rest the next blank part waits too", o.exact && o.held == 2);
    // Nor does it wait again and again where it can't be placed.
    std::vector<Shown> far{{0, at(1000)}};
    for (int n = 0; n < 12; ++n) far.push_back({500 + n * 33, at(2300, 200)});
    check("a blank part waits once", capture(far, 1000, 1000, 1000, 1000).held == 4);
    // Without a word from the caller that time went by.
    MemoryCanvas canvas(800);
    ScrollTracker tracker(canvas);
    tracker.addFrame(at(1000).view(), {}, 0);
    tracker.addFrame(at(740).view(), {}, 500);
    tracker.addFrame(at(1000).view(), {}, 650);
    tracker.finish();
    // Auto-scroll turns the wheel itself and waits for the page.
    MemoryCanvas other(800);
    ScrollTracker driven(other);
    TrackerHint hint;
    hint.driven = true;
    driven.addFrame(at(1000).view(), hint, 0);
    check("auto-scroll's frames never wait", driven.addFrame(at(740).view(), hint, 500).status == TrackStatus::Placed);
    check("a late next frame does not drop it", canvas.top() == -260 && tracker.takeWaited().has_value());
  }
  {
    // Forgotten is a capture in which nothing moved.
    opts.idleLimitMs = 5000;
    Outcome o = capture({{0, at(1000)}, {4950, at(740)}}, 1000, 740, 1000, 9000);
    check("a frame that waits is movement", o.exact && o.end == SessionEnd::Finished && o.byUser == 1);
    opts = {};
    // Auto-scroll starts while it waits: the movement was the person's.
    o = capture({{0, at(1000)}, {500, at(740)}}, 1000, 740, 1000, 600, 520);
    check("not auto-scroll's", o.byUser == 1 && o.byPutgd == 0);
    opts = {};
  }
  for (int step : {-12, -40, -90, 12, 40, 90}) {
    const int first = step < 0 ? 1000 : 600, last = first + 500 / std::abs(step) * step;
    std::vector<Shown> shown;
    for (int y = first, n = 0; y != last + step; y += step, ++n) shown.push_back({n * 16, at(y)});
    const Outcome o = capture(shown, first, std::min(first, last), std::max(first, last), 3000);
    check("a blank part scrolled through is in the image", o.exact);
    // Going down, the frame before has shown it. Going up, only 64 rows at once
    // are new, and the second frame shows that they move with the page.
    check("without waiting", o.held == (step == -90));
  }
  // Whatever waits, a page that really is blank in places comes out as if no frame ever waited.
  const auto same = [&](const char* name, const std::vector<int>& path, int ms) {
    std::vector<Shown> shown;
    for (const int y : path) shown.push_back({int64_t(shown.size()) * ms, at(y)});
    const auto [low, high] = std::minmax_element(path.begin(), path.end());
    opts.tracker.halfDrawnRows = 1 << 20;
    const Outcome without = capture(shown, path[0], *low, *high, 3000);
    opts = {};
    const Outcome with = capture(shown, path[0], *low, *high, 3000);
    check(name, without.exact && with.exact && !without.held && with.held);
  };
  page = plain;
  fillRect(page, 0, 680, page.w, 1010, 255, 255, 255);
  same("fast up into a blank part", {1240, 940, 680, 500}, 16);
  same("fast down into one", {100, 330, 560, 760, 1000}, 16);
  page = plain;
  fillRect(page, 0, 400, page.w, 1000, 255, 255, 255);
  same("up into a blank part as high as the view", {1000, 900, 800, 640, 500}, 16);
  page = plain;
  for (int y = 1000; y < 1600; y += 40)
    for (int row = 0; row < 40; ++row) std::memcpy(&page.px[size_t(y + row) * size_t(page.w) * 4], &page.px[size_t(1000 + row) * size_t(page.w) * 4], size_t(page.w) * 4);
  // The page went on in the dropped frame too: two steps, not one.
  check("a dropped frame's step is not forgotten",
        capture({{0, at(1270)}, {16, at(1180)}, {32, at(1090)}, {48, at(1000, 100)}, {64, at(910)}}, 1270, 1090, 1270, 3000).exact);
  fillRect(page, 0, 700, page.w, 1000, 255, 255, 255);
  same("at a steady pace over equal rows", {1270, 1180, 1090, 1000, 910}, 16);
  // Every frame sent, also when nothing changed: the page rests, or goes on.
  same("and rests there", {1270, 1180, 1090, 1000, 910, 910, 910, 910, 910, 910, 910, 910}, 16);
  std::vector<Shown> twice;
  for (const int y : {1270, 1180, 1090, 1000, 910, 910, 820, 730, 640, 550, 460, 370}) twice.push_back({int64_t(twice.size()) * 16, at(y)});
  check("the same view twice drops nothing", capture(twice, 1270, 370, 1270, 3000).exact);
  // White rows elsewhere say nothing about a blank part beside a very light grey.
  page = plain;
  fillRect(page, 0, 600, page.w, 720, 255, 255, 255);
  fillRect(page, 0, 1000, page.w, 1060, 246, 248, 250);
  check("a light grey is not blank",
        capture({{0, at(550)}, {500, at(800, 200)}, {530, at(800)}}, 550, 550, 800, 1000).exact);
  check("nor is it for the next frame",
        capture({{0, at(1000)}, {500, at(800, 200)}, {530, at(580)}}, 1000, 580, 1000, 1000).exact);
}

// Text at a fractional display scale (#2832): a line is 22.5 rows high, and the
// editor draws every line on whole rows. After an odd number of lines half of
// the lines on the screen moved a row further than the others.
struct UnevenText {
  double pitch = 22.5;
  int w = 900, h = 600;
  int header = 0, side = 0;  // rows and columns that stand still
  int footer = 0;            // rows at the bottom that do too, with short lines close together
  TrackerRect bar;           // put.gd's own bar over the page
  bool shade = false;        // the header is a shade lighter in every other frame
  bool terminal = false;     // every line begins with the same digit, beside a mark that comes and goes
  int markW = 4;             // width in pixels of the left-edge terminal scroll mark
  int prefix = 0;            // repeated timestamp/log prefix width beyond the first digit
  int lines = 400;
  // The text from its first line on, with line `first` at the top of `rows` rows.
  Buf at(int first, int rows) const {
    Buf f{w, rows, std::vector<uint8_t>(size_t(w) * size_t(rows) * 4, 255)};
    for (int i = first; i < lines; ++i) {
      const int y = int(std::lround((i - first) * pitch));
      if (y >= rows) break;
      if (i % 7 == 5) continue;  // an empty line
      const uint32_t seed = uint32_t(i + 1) * 2654435761u;
      const int charStart = side + markW + 1;
      const int bodyStart = charStart + std::max(9, prefix);
      for (int k = 0; k < 14 && y + 4 + k < rows; ++k) {
        uint8_t* row = &f.px[size_t(y + 4 + k) * size_t(w) * 4];
        if (terminal) drawSparseText(row, w, k / 2, 0, charStart, bodyStart - 1, 0xFFFFFFFFu, 40, 30, 20);
        drawSparseText(row, w, k / 2, 0, bodyStart, bodyStart + 186 + int(seed >> 23), seed, 40, 30, 20);
      }
    }
    return f;
  }
  Buf screen(int first) const {
    Buf f{w, h, std::vector<uint8_t>(size_t(w) * size_t(h) * 4, 255)};
    const Buf text = at(first, h - header);
    std::memcpy(&f.px[size_t(header) * size_t(w) * 4], text.px.data(), text.px.size());
    if (header) std::memset(f.px.data(), 225 + (shade ? first % 2 : 0), size_t(header) * size_t(w) * 4);
    drawLines(f, 12, 500, 8, header - 8, 26, 0, 0, 77u);
    for (int y = header; y < h && side; ++y) std::memset(&f.px[size_t(y) * size_t(w) * 4], 240, size_t(side) * 4);
    drawLines(f, 12, side - 12, header + 6, header + 300, 31, 0, 0, 91u);
    for (int y = h - (first % 4 + 3) * 60; y < h && terminal; ++y)
      std::memset(&f.px[(size_t(y) * size_t(w) + size_t(side)) * 4], 120, size_t(markW) * 4);
    for (int y = h - footer; y < h; ++y) std::memset(&f.px[size_t(y) * size_t(w) * 4], 235, size_t(w) * 4);
    drawLines(f, 12, 120, h - footer + 6, h, 16, 0, 0, 55u);
    for (int y = bar.y; y < bar.y + bar.h; ++y)  // no two of its rows are the same
      std::memset(&f.px[(size_t(y) * size_t(w) + size_t(bar.x)) * 4], 60 + y % 16 * 9, size_t(bar.w) * 4);
    return f;
  }
};

// Every line once and whole, on the rows its number gives it: compared pixel by
// pixel with the text drawn in one piece. `spare` pixels may differ.
void checkUnevenText(const char* name, const UnevenText& text, const std::vector<int>& firstLines, long long spare = 0) {
  MemoryCanvas canvas(text.w);
  ScrollTracker tracker(canvas);
  tracker.setExcluded(text.bar);
  int most = 0, placed = 0;
  long long at = 0, last = 0;
  Buf screen;
  for (int first : firstLines) {
    screen = text.screen(first);
    placed += tracker.addFrame(screen.view(), {}, at += 100).status != TrackStatus::Skipped;
    last = tracker.addFrame(screen.view(), {}, at += 100).position;  // the screen at rest
    most = std::max(most, first);
  }
  const FrameView shown = screen.view();
  const TrackTotals totals = tracker.finish(&shown);
  const long long rows = std::lround(most * text.pitch) + text.h;
  check((std::string(name) + ": every step is followed").c_str(), placed == int(firstLines.size()));
  // A row off is the rounding; it must not add up.
  check((std::string(name) + ": the place doesn't drift").c_str(), std::llabs(last - std::lround(firstLines.back() * text.pitch)) <= 1);
  check((std::string(name) + ": nothing is reported as doubtful").c_str(), totals.mismatched == 0);
  const std::vector<uint8_t> got = canvas.image(0, rows);
  const Buf want = text.at(0, int(rows) - text.header);
  const auto hidden = [&](long long y, int x) {  // by the bar on the last screen
    y -= rows - text.h;
    return y >= text.bar.y && y < text.bar.y + text.bar.h && x >= text.bar.x && x < text.bar.x + text.bar.w;
  };
  long long wrong = 0;
  for (int y = text.header; y < rows - text.footer; ++y)
    for (int x = text.side + (text.terminal ? text.markW : 0); x < text.w; ++x)
      wrong += !hidden(y, x) && std::memcmp(&got[(size_t(y) * size_t(text.w) + size_t(x)) * 4],
                                            &want.px[(size_t(y - text.header) * size_t(text.w) + size_t(x)) * 4], 3) != 0;
  check((std::string(name) + ": every line is there once and whole").c_str(), wrong <= spare && totals.bottom == rows);
  if (wrong > spare || totals.bottom != rows)
    std::fprintf(stderr, "  %lld pixels differ, %lld rows instead of %lld\n", wrong, totals.bottom, rows);
}

// The first screen's top shows again at the second screen's bottom, or the other
// way round: an advertisement, a heading (#2804). The strip fits in every cell and
// puts the second screen on the wrong side of the first. The place stays as it is,
// but the image may be in the wrong order, and that is said. Not where the step is
// right: there the page repeats, or nothing does.
void testRepeatedStrip() {
  constexpr int w = 400, h = 800;
  const Buf page = makePage(w, 2200);
  Buf rows{w, 2200, std::vector<uint8_t>(size_t(w) * 2200 * 4)};  // every 400 rows alike but for the first 120 of each
  for (int y = 0; y < rows.h; ++y)
    std::memcpy(&rows.px[size_t(y) * w * 4], &page.px[size_t(y % 400 < 120 ? y : y % 400) * w * 4], size_t(w) * 4);
  struct Case {
    const char* name;
    const Buf* page;
    double from, to;
    int strip;  // rows that both screens' far ends show
    TrackerHint hint;
    int placed;
    bool warned;
  };
  const TrackerHint none;
  const std::vector<Case> cases = {
      {"down, the strip reaches into the common rows", &page, 400, 486, 100, none, -700, true},
      {"up, the strip reaches into the common rows", &page, 486, 400, 100, none, 700, true},
      {"down by a part of a row", &page, 400, 507.5, 80, none, -720, true},
      {"up by a part of a row", &page, 507.5, 400, 80, none, 720, true},
      {"down with the driver's step", &page, 400, 486, 100, {true, 86, 34}, -700, true},
      {"up for real, a narrow rest in common", &page, 1100, 400, 0, none, -700, false},
      {"down for real, a narrow rest in common", &page, 400, 1100, 0, none, 700, false},
      {"down for real on a page that repeats", &rows, 100, 600, 0, none, 500, false},
      {"up for real on a page that repeats", &rows, 600, 100, 0, none, -500, false},
  };
  for (const Case& c : cases) {
    const Buf first = cropFrameFractional(*c.page, c.from, h);
    Buf second = cropFrameFractional(*c.page, c.to, h);
    const size_t row = size_t(w) * 4;
    const bool down = c.to > c.from;
    if (c.strip)
      std::memcpy(&second.px[down ? size_t(h - c.strip) * row : 0], &first.px[down ? 0 : size_t(h - c.strip) * row], size_t(c.strip) * row);
    MemoryCanvas canvas(w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(first.view(), {}, 0);
    const TrackResult r = tracker.addFrame(second.view(), c.hint, 100);
    const TrackTotals totals = tracker.finish();
    const auto named = [&](const char* what) { return std::string("a strip shown again, ") + c.name + ": " + what; };
    check(named("placed as before").c_str(), r.status == TrackStatus::Placed && r.offset == c.placed);
    check(named(c.warned ? "said" : "nothing is said").c_str(), (totals.orderUnsure > 0) == c.warned);
    if (r.offset != c.placed || (totals.orderUnsure > 0) != c.warned)
      std::fprintf(stderr, "  %s: %s at %lld, order %d\n", c.name, toString(r.status), r.position, totals.orderUnsure);
  }
}

void testUnevenLines() {
  const auto steps = [](int lines, int count) {
    std::vector<int> v;
    for (int i = 0; i <= count; ++i) v.push_back(i * lines);
    return v;
  };
  const std::vector<int> back = {0, 3, 6, 9, 14, 19, 16, 13, 8, 3, 0, 5, 12, 19, 26};
  UnevenText plain, chrome, terminal, panel, bar;
  chrome.header = 44;
  chrome.side = 160;
  terminal.terminal = true;
  panel.footer = 260;
  bar.bar = {300, 480, 240, 48};
  UnevenText even = plain, quarter = plain, shade = chrome;
  shade.shade = true;
  even.pitch = 22;
  quarter.pitch = 18.75;
  checkUnevenText("lines of 22.5 rows, a notch at a time", plain, steps(3, 100));
  checkUnevenText("lines of 22.5 rows, 13 lines at a time", plain, steps(13, 20));
  checkUnevenText("lines of 22.5 rows, one line at a time", plain, steps(1, 60));
  checkUnevenText("lines of 22.5 rows, down and up", plain, back);
  checkUnevenText("lines of 22.5 rows beside a side bar, under a header", chrome, steps(3, 60));
  // One row of such a header is left in the page, as at whole line heights.
  checkUnevenText("lines of 22.5 rows under a header that changes its shade", shade, steps(3, 60), 400);
  checkUnevenText("lines of 22.5 rows that all begin with the same digit", terminal, steps(3, 60));
  // #3257: auto-scroll steps in a terminal where every line starts with the
  // same digit or log timestamp beside Konsole's left scroll-highlight mark.
  checkUnevenText("lines of 22.5 rows that all begin with the same digit, 13 lines at a time", terminal, steps(13, 20));
  UnevenText terminal18 = terminal;
  terminal18.pitch = 18.75;
  terminal18.markW = 5;
  checkUnevenText("lines of 18.75 rows that all begin with the same digit, 15 lines at a time", terminal18, steps(15, 20));
  UnevenText terminalLog22 = terminal;
  terminalLog22.pitch = 22;
  terminalLog22.prefix = 80;
  checkUnevenText("lines of 22 rows with a repeated log prefix beside a mark, 13 lines at a time", terminalLog22, steps(13, 20));
  UnevenText terminalLog18 = terminal18;
  terminalLog18.prefix = 80;
  checkUnevenText("lines of 18.75 rows with a repeated log prefix beside a mark, 15 lines at a time", terminalLog18, steps(15, 20));
  checkUnevenText("lines of 22.5 rows above a panel with more lines than the page", panel, steps(3, 60));
  checkUnevenText("lines of 22.5 rows under put.gd's bar", bar, steps(3, 60));
  checkUnevenText("lines of 18.75 rows", quarter, steps(3, 60));
  checkUnevenText("lines of 22 rows", even, steps(3, 60));

  // Dolphin icon view (#3447): identical icons fill most of every row while unique
  // filenames occupy less than kClear of the shown rows. During smooth scroll,
  // icons and labels round 1 px apart on mid-animation frames.
  struct IconGrid {
    int w = 393, h = 443, pitch = 121, textRows = 16;
    bool identical = false;
    bool mixedLines = false;
    Buf frame(int yIcon, int yText) const {
      Buf f{w, h, std::vector<uint8_t>(size_t(w) * size_t(h) * 4, 255)};
      const int colX[3] = {20, 148, 276};
      for (int y = 0; y < h; ++y) {
        const int gi = yIcon + y;
        const int rIcon = gi % pitch;
        if (rIcon >= 10 && rIcon < 84) {
          uint8_t* row = &f.px[size_t(y) * size_t(w) * 4];
          const bool border = rIcon == 10 || rIcon == 83;
          const int k = rIcon - 10;
          const bool line = (k % 5 == 0) || (k % 7 == 2);
          const uint8_t fill = uint8_t(245 - k / 2);
          for (int c = 0; c < 3; ++c) {
            const int x0 = colX[c], x1 = x0 + 88;
            for (int x = x0; x < x1; ++x) {
              const bool edge = border || x == x0 || x == x1 - 1;
              const uint8_t v = edge ? 90 : (line && x >= x0 + 8 && x < x1 - (k < 12 ? 28 : 8) ? 140 : fill);
              row[size_t(x) * 4] = v;
              row[size_t(x) * 4 + 1] = v;
              row[size_t(x) * 4 + 2] = v;
            }
          }
        }
        const int gt = yText + y;
        const int rText = gt % pitch;
        const int itemRow = gt / pitch;
        const int tr = (mixedLines && (itemRow == 5 || itemRow == 8)) ? 20 : textRows;
        if (rText >= 88 && rText < 88 + tr) {
          const int sub = (rText - 88) / 9;
          const int ly = (rText - 88) % 9;
          if (ly < 7) {
            uint8_t* row = &f.px[size_t(y) * size_t(w) * 4];
            for (int c = 0; c < 3; ++c) {
              const uint32_t seed =
                  uint32_t((identical ? 1 : itemRow * 3 + c + 1)) * 2654435761u ^ uint32_t(sub * 1315423911u);
              drawSparseText(row, w, ly, 0, colX[c], colX[c] + 92, seed, 30, 30, 30);
            }
          }
        }
      }
      return f;
    }
  };
  const auto toCellRows = [](const Buf& b, std::vector<uint16_t>& cell, std::vector<uint16_t>& tex) {
    constexpr int P = 8, kTex = 256;
    const int C = (b.w + P - 1) / P;
    cell.assign(size_t(b.h) * size_t(C), 0);
    tex.assign(size_t(b.h) * size_t(C), 0);
    for (int y = 0; y < b.h; ++y) {
      const uint8_t* row = &b.px[size_t(y) * size_t(b.w) * 4];
      for (int c = 0; c < C; ++c) {
        const int x0 = c * P, x1 = std::min(b.w, x0 + P);
        unsigned sum = 0;
        for (int x = x0; x < x1; ++x) sum += unsigned(row[4 * x]) + 2u * row[4 * x + 1] + row[4 * x + 2];
        cell[size_t(y) * size_t(C) + size_t(c)] = uint16_t(sum * 16u / unsigned(x1 - x0));
      }
    }
    for (int y = 0; y < b.h; ++y)
      for (int c = 0; c < C; ++c) {
        const int v = int(cell[size_t(y) * size_t(C) + size_t(c)]);
        bool t = (y > 0 && std::abs(v - int(cell[size_t(y - 1) * size_t(C) + size_t(c)])) >= kTex) ||
                 (y + 1 < b.h && std::abs(v - int(cell[size_t(y + 1) * size_t(C) + size_t(c)])) >= kTex) ||
                 (c > 0 && std::abs(v - int(cell[size_t(y) * size_t(C) + size_t(c - 1)])) >= kTex) ||
                 (c + 1 < C && std::abs(v - int(cell[size_t(y) * size_t(C) + size_t(c + 1)])) >= kTex);
        tex[size_t(y) * size_t(C) + size_t(c)] = t ? 1 : 0;
      }
    return C;
  };
  const auto checkSplitPair = [&](const char* name, const IconGrid& grid, int y0, int step, int split) {
    const Buf f0 = grid.frame(y0, y0);
    const Buf f1 = grid.frame(y0 + step, y0 + step + split);
    MemoryCanvas canvas(grid.w);
    ScrollTracker tracker(canvas);
    tracker.addFrame(f0.view(), {}, 0);
    TrackerHint h;
    h.known = true;
    h.driven = true;
    h.offset = step;
    h.uncertainty = 6;
    h.sentNotches = 1;
    h.notchPixels = 110;
    const TrackResult r = tracker.addFrame(f1.view(), h, 16);
    const bool ok = r.status == TrackStatus::Placed && std::abs(r.offset - step) <= 1 && r.confidence >= 0.99;
    check(name, ok);
    if (!ok)
      std::fprintf(stderr, "  %s: status=%s offset=%d (want %d) conf=%.4f\n", name, toString(r.status), r.offset, step,
                   r.confidence);
  };
  const IconGrid icons;
  IconGrid shortNames;
  shortNames.textRows = 7;
  // y0=244 puts the bottom 66 px of f0 strictly inside one icon band (no labels),
  // so +3*pitch (377/389/369) matches 100% on icons alone unless UnevenLines straightens f1.
  checkSplitPair("icon grid 1 px split at step 14 does not jump +3 rows", icons, 244, 14, 1);
  checkSplitPair("icon grid 1 px split at step 26 does not jump +3 rows", icons, 244, 26, 1);
  checkSplitPair("icon grid 1 px split at small ease-out step 6", icons, 244, 6, 1);
  checkSplitPair("icon grid 1 px split at small upward step -6", icons, 250, -6, 1);
  checkSplitPair("icon grid short 1-line filenames 1 px split at step 26", shortNames, 244, 26, 1);
  {
    // Multi-frame smooth-scroll notch with mid-animation 1 px icon/text splits
    // (including a small ease-out step of 6 px) must land at the exact total height.
    const std::vector<std::pair<int, int>> seq = {
        {244, 244}, {246, 246}, {267, 268}, {314, 314}, {340, 341}, {358, 358}, {364, 365}, {368, 368}};
    MemoryCanvas canvas(icons.w);
    ScrollTracker tracker(canvas);
    long long t = 0;
    int prevY = seq[0].first;
    bool allExact = true;
    for (size_t i = 0; i < seq.size(); ++i) {
      const Buf f = icons.frame(seq[i].first, seq[i].second);
      TrackerHint h;
      if (i > 0) {
        h.known = true;
        h.driven = true;
        h.offset = seq[i].first - prevY;
        h.uncertainty = 6;
        h.sentNotches = 1;
        h.notchPixels = 110;
      }
      const TrackResult r = tracker.addFrame(f.view(), h, t);
      t += 16;
      allExact &= r.status == TrackStatus::Placed && (i == 0 || r.confidence >= 0.99);
      prevY = seq[i].first;
    }
    const TrackTotals totals = tracker.finish();
    const long long wantH = (seq.back().first - seq.front().first) + icons.h;
    const bool seqOk = allExact && std::llabs((totals.bottom - totals.top) - wantH) <= 1 && totals.mismatched == 0 &&
                       totals.orderUnsure == 0;
    check("icon grid smooth-scroll sequence with 1 px splits keeps exact height", seqOk);
    if (!seqOk)
      std::fprintf(stderr, "  seq: allExact=%d gotH=%lld wantH=%lld mis=%d ord=%d\n", int(allExact),
                   totals.bottom - totals.top, wantH, totals.mismatched, totals.orderUnsure);
  }
  const auto checkUnevenRefused = [&](const char* name, const Buf& f0, const Buf& f1, const Buf* onScr = nullptr) {
    std::vector<uint16_t> c0, t0, c1, t1, cs, ts;
    const int C = toCellRows(f0, c0, t0);
    toCellRows(f1, c1, t1);
    const uint16_t* onScreen = c0.data();
    if (onScr) {
      toCellRows(*onScr, cs, ts);
      onScreen = cs.data();
    }
    const int side = int(std::lround(0.05 * f0.w));
    const int lo = std::min(C - 1, (side + 7) / 8);
    const int hi = std::max(lo + 1, (f0.w - side) / 8);
    const std::vector<uint8_t> zeros(size_t((f0.h + 7) / 8) * size_t(C), 0);
    const auto shift = unevenLines({{c1.data(), t1.data(), f1.h, C}, {c0.data(), t0.data(), f0.h, C}, c0.data(), onScreen},
                                   lo, hi, zeros, zeros, 8);
    check(name, !shift.has_value());
    if (shift) std::fprintf(stderr, "  %s: unexpectedly straightened offset=%d\n", name, shift->offset);
  };
  {
    IconGrid same = icons;
    same.identical = true;
    checkUnevenRefused("unevenLines refuses identical repeating icon rows", same.frame(244, 244), same.frame(270, 271));
  }
  {
    // Wide numbered rows (Dolphin Details-style 52 px pitch, <= kSameMax rows in view)
    // where >95% of cells repeat across rows so a shifted-period rival stays within
    // kEach of pick.both() and must be refused even when pick is 100% exact.
    constexpr int W = 800, H = 443, P = 52;
    const auto makeNumbered = [&](int yEven, int yOdd) {
      Buf f{W, H, std::vector<uint8_t>(size_t(W) * size_t(H) * 4, 255)};
      for (int y = 0; y < H; ++y) {
        const int g = (((y / P) & 1) ? yOdd : yEven) + y;
        const int r = g % P;
        if (r < 12 || r >= 38) continue;
        const int idx = g / P;
        const int sub = (r - 12) / 9;
        const int ly = (r - 12) % 9;
        uint8_t* row = &f.px[size_t(y) * size_t(W) * 4];
        const uint32_t subSalt = uint32_t(sub) * 1315423911u;
        drawSparseText(row, W, ly, 0, 48, 64, (uint32_t(idx + 1) * 2654435761u) ^ subSalt, 30, 30, 30);
        drawSparseText(row, W, ly, 0, 80, 740, 0x12345678u ^ subSalt, 30, 30, 30);
      }
      return f;
    };
    checkUnevenRefused("unevenLines refuses numbered rows differing in under 5% of cells",
                       makeNumbered(100, 100), makeNumbered(126, 127));
  }
  {
    // 1 px settle at rest (d=0/+1 or d=-1/0): must be refused both when onScreen
    // equals before and when onScreen differs (so the nonZero guard itself is hit).
    const Buf prev = icons.frame(300, 300);
    checkUnevenRefused("unevenLines refuses 1 px settle at rest (d=0/+1)", icons.frame(244, 244), icons.frame(244, 245));
    checkUnevenRefused("unevenLines refuses 1 px settle at rest (d=-1/0)", icons.frame(244, 245), icons.frame(244, 244));
    checkUnevenRefused("unevenLines refuses 1 px settle at rest with prior onScreen (d=0/+1)",
                       icons.frame(244, 244), icons.frame(244, 245), &prev);
    checkUnevenRefused("unevenLines refuses 1 px settle at rest with prior onScreen (d=-1/0)",
                       icons.frame(244, 245), icons.frame(244, 244), &prev);
  }
  {
    // #3447: at the end of a smooth-scroll notch (hint 1+-4), an unstraightened
    // frame must not jump >H/2 backward onto a repeating icon-only sliver (-340)
    // far outside the hint. Mixed 1- and 2-line filenames break symmetry with
    // +344 so -340 wins outright at conf=1.00 unless off-hint repeating overlaps
    // are refused.
    IconGrid tight = icons;
    tight.pitch = 114;      // 3 rows = 342 px -> 103 px overlap (> sliverRows) with zero text
    tight.textRows = 12;    // rText = 88..100 -> 102 px gap+icon stretch (r = 100..113, 0..87)
    tight.mixedLines = true;
    const int y0 = 4 * tight.pitch + 100;  // top 102 px of f0 and bottom 102 px of f1 are pure icons (0 text)
    MemoryCanvas canvas(tight.w);
    ScrollTracker tracker(canvas);
    long long t = 0;
    tracker.addFrame(tight.frame(y0, y0).view(), {}, t);
    t += 16;
    // Middle filename jitter lowers both() below kExact so UnevenLines refuses
    // it while the 103-px icon-only sliver at d=-340 matches 100%.
    Buf f1 = tight.frame(y0 + 2, y0 + 1);
    const Buf f1Jitter = tight.frame(y0 + 2, y0 + 4);
    for (int y = 120; y < 320; ++y) {
      const int r = (y0 + 2 + y) % tight.pitch;
      if (r >= 88 && r < 108)
        std::memcpy(&f1.px[size_t(y) * size_t(tight.w) * 4],
                    &f1Jitter.px[size_t(y) * size_t(tight.w) * 4], size_t(tight.w) * 4);
    }
    TrackerHint hEnd;
    hEnd.known = true;
    hEnd.driven = true;
    hEnd.offset = 1;
    hEnd.uncertainty = 4;
    hEnd.sentNotches = 1;
    hEnd.notchPixels = 114;
    const TrackResult r = tracker.addFrame(f1.view(), hEnd, t);
    t += 16;
    const bool noWrongJump = r.status == TrackStatus::Skipped && r.reason == SkipReason::Ambiguous;
    check("off-hint repeating icon-only sliver (-340 at hint 1+-4) is refused", noWrongJump);
    if (!noWrongJump)
      std::fprintf(stderr, "  off-hint icon sliver: status=%s offset=%d pos=%lld conf=%.4f reason=%d\n",
                   toString(r.status), r.offset, r.position, r.confidence, int(r.reason));
    // Next clean notch recovers and keeps exact final height.
    TrackerHint hNext;
    hNext.known = true;
    hNext.driven = true;
    hNext.offset = 53;
    hNext.uncertainty = 20;
    hNext.sentNotches = 1;
    hNext.notchPixels = 114;
    const TrackResult rNext = tracker.addFrame(tight.frame(y0 + 55, y0 + 55).view(), hNext, t);
    const TrackTotals totals = tracker.finish();
    const long long wantH = 55 + tight.h;
    check("recovery after refused off-hint icon sliver keeps exact height",
          rNext.status == TrackStatus::Placed && totals.top == 0 && totals.bottom == wantH &&
              totals.mismatched == 0 && totals.orderUnsure == 0);
  }
  {
    // Control: a genuine -342 px jump against auto-scroll's 1+-4 hint on a
    // non-repeating page (user turns the wheel back) must still be followed.
    const Buf page = makePage(icons.w, 1400);
    MemoryCanvas canvas(icons.w);
    ScrollTracker tracker(canvas);
    long long t = 0;
    const int primeYs[] = {0, 100, 200, 300, 400, 490};
    int prevY = 0;
    for (int y : primeYs) {
      TrackerHint h;
      if (y > 0) {
        h.known = true;
        h.driven = true;
        h.offset = y - prevY;
        h.uncertainty = 6;
        h.sentNotches = 1;
        h.notchPixels = 114;
      }
      tracker.addFrame(cropFrame(page, y, icons.h).view(), h, t);
      t += 16;
      prevY = y;
    }
    TrackerHint hEnd;
    hEnd.known = true;
    hEnd.driven = true;
    hEnd.offset = 1;
    hEnd.uncertainty = 4;
    hEnd.sentNotches = 1;
    hEnd.notchPixels = 114;
    const TrackResult r = tracker.addFrame(cropFrame(page, 490 - 342, icons.h).view(), hEnd, t);
    check("genuine -342 px jump against hint 1+-4 on non-repeating page still follows",
          r.status == TrackStatus::Placed && r.offset == -342 && r.position == 490 - 342);
    if (r.status != TrackStatus::Placed || r.offset != -342)
      std::fprintf(stderr, "  genuine -342 jump: status=%s offset=%d pos=%lld conf=%.4f\n",
                   toString(r.status), r.offset, r.position, r.confidence);
  }
}

// #2721: an off-hint pair match overlapping less than half the frame must meet
// recoverCells across the whole overlap (c.cells), not just the kept columns
// (c.cellsKept). A repeating right side with disagreeing row identifiers on the
// left must be refused, while a true off-hint whole-frame jump and a near-hint
// partial-layer move remain placed.
void testOffHintPairMatchRequiresWholeCells() {
  constexpr int W = 768, H = 640;
  const Buf page = makePage(W, 2400);
  const auto prime = [&](MemoryCanvas& canvas, ScrollTracker& tracker) {
    int64_t t = 0;
    for (int y : {0, 50, 100, 150, 200, 250}) {
      const Buf f = cropFrame(page, y, H);
      const TrackerHint h = y == 0 ? TrackerHint{} : TrackerHint{.known = true, .offset = 50, .uncertainty = 22, .driven = true};
      const TrackResult r = tracker.addFrame(f.view(), h, t);
      check("#2721 prime frame placed", r.status == TrackStatus::Placed);
      t += 100;
    }
    return t;
  };
  const TrackerHint smallHint{.known = true, .offset = 35, .uncertainty = 16, .driven = true};

  // 1. Off-hint partial look-alike (d = +550 > H/2, hint 35±16): the right 75%
  // matches ref at +550 (high cellsKept >= 0.95) while the left 25% disagrees
  // (whole overlap cells ~ 0.75 < recoverCells). Must be refused.
  {
    MemoryCanvas canvas(W);
    ScrollTracker tracker(canvas);
    const int64_t t = prime(canvas, tracker);
    Buf alias = cropFrame(page, 800, H);
    const Buf other = cropFrame(page, 1400, H);
    for (int y = 0; y < H; ++y)
      std::memcpy(alias.px.data() + size_t(y) * size_t(W) * 4,
                  other.px.data() + size_t(y) * size_t(W) * 4,
                  size_t(192) * 4);
    const TrackResult r = tracker.addFrame(alias.view(), smallHint, t);
    check("#2721 off-hint partial look-alike pair match is refused",
          r.status == TrackStatus::Skipped && r.position == 250);
  }

  // 2. Control: genuine off-hint jump (d = +550 > H/2, hint 35±16) where the
  // entire overlap agrees with ref at +550.
  {
    MemoryCanvas canvas(W);
    ScrollTracker tracker(canvas);
    const int64_t t = prime(canvas, tracker);
    const Buf genuine = cropFrame(page, 800, H);
    const TrackResult r = tracker.addFrame(genuine.view(), smallHint, t);
    check("#2721 genuine off-hint whole-frame jump stays placed",
          r.status == TrackStatus::Placed && r.offset == 550);
  }

  // 3. Control: near-hint step (d = +50 <= H/2, hint 35±16) where the left 25%
  // changed while the right 75% moves cleanly by +50. Nearer steps keep the
  // lenient check and stay placed.
  {
    MemoryCanvas canvas(W);
    ScrollTracker tracker(canvas);
    const int64_t t = prime(canvas, tracker);
    Buf near = cropFrame(page, 300, H);
    const Buf other = cropFrame(page, 1400, H);
    for (int y = 0; y < H; ++y)
      std::memcpy(near.px.data() + size_t(y) * size_t(W) * 4,
                  other.px.data() + size_t(y) * size_t(W) * 4,
                  size_t(192) * 4);
    const TrackResult r = tracker.addFrame(near.view(), smallHint, t);
    check("#2721 near-hint partial-layer step stays placed",
          r.status == TrackStatus::Placed && r.offset == 50);
  }
}

void testLoss() {
  testOffHintPairMatchRequiresWholeCells();
  testInvalidInputsAndHeightCap();
  testSmallMark();
  testRepeatWithChrome();
  testLostOverlap();
  testLostRepeatedPicture(700);  // The last position can look stationary.
  testLostRepeatedPicture(440, Label::Added);
  testLostRepeatedPicture(440, Label::Removed);
  testLostOverlay();
  testLostBarEdge();
  testLostMostlyMatchingRows();
  testLostRepeatedPicture(440);  // Entirely inside the saved image.
  testLostRepeatedPicture(780);  // A second moving frame would extend it.
  testFollowingRepeatedPictureReversal();
  testHalfDrawnFrames();
}

void testSnapping() {
  testHintedSnap();
  testClampedSnap();
  testSplitSnap();
  testBoxedSnap();
  testLateStep();
  testStepAfterTheWheel();
  testExactStepAmongLookAlikes();
  testPaneMargins();
  testPanelOverlap();
  testPaneGutters();
  for (Split split : {Split::Whole, Split::Partial, Split::Reverse, Split::Takeover})
    testSnapScroll(false, false, split);
  testSnapScroll(false, false, Split::None, true);
  testSnapScroll(false);
  testSnapScroll(true);
  testSnapScroll(false, true);
  testVideoBesideLookAlikes();
  testInsufficientOverlapAndFractionalGuards();
}

void testAliases() {
  testJumpInNumberedFiles();
  testFirstStepLookAlikeRows();
  testNumberedFilesAtRest();
  testNumberedFilesBehindWhatStays();
  testRepeatPageAliases();
  testJumpToLookAlikeRows();
  testRepeatedStrip();
  testImageMismatch();
  testColourSwitchWarning();
}

// #3229: a Qt view that is busy while the pointer comes, turns the wheel and
// leaves drops the wheel. Two such steps looked like the end of the page.
struct LostWheelHarness {
  struct Page : putgd::record::RunFrames, putgd::record::RunClock, putgd::record::RunInjector, putgd::record::SessionCanvas {
    Buf page = makePage(320, 1800), shot;
    MemoryCanvas canvas{320};
    int64_t time = 0, wheeled = -1000, grewAt = 0, firstUpAt = -1;
    int height = 480, from = 0, to = 0, steps = 0, ups = 0, more = 0, film = 0;
    int rail = 0, over = 0;            // the page's left part that takes no wheel, and where the pointer is
    bool plays = false;                // a video that stays in place
    bool glows = false;                // a part lights up under the pointer, and goes out 100 ms after it left
    int64_t litUntil = -1;
    bool onDamage = false;             // the stream sends a frame only when the picture changed
    double glide = 120;                // how long a step takes, in ms
    std::vector<uint8_t> sent;
    int64_t answerAt = 0;              // when the desktop says whether the pointer is still there
    std::shared_ptr<std::atomic<putgd::record::PointerCheck>> reply;
    int slack = 0;                     // how far past its end it can be pulled (GTK 4 on Plasma)
    bool here = true, header = false, up = false;
    std::function<int(int)> readAfter;  // when the page reads this step, in ms; never if less than 0
    std::function<void()> tick;
    std::vector<std::pair<int64_t, int>> due;
    std::atomic<bool> stop{false};
    int end() const { return page.h - height; }
    int64_t nowMs() override { return time; }
    void sleepMs(int ms) override { time += ms; }
    bool movePointer(int x, int y) override {
      over = x;
      if (here) litUntil = time + 100;
      here = x >= 0 && y >= 0 && x < page.w && y < height;
      read();
      if (!here) due.clear();
      return true;
    }
    bool rest() override {
      to = std::min(to, end());
      from = std::min(from, end());
      return slack > 0;
    }
    bool scroll(int n) override {
      ++steps;
      if (n < 0 && ups++ == 0) firstUpAt = time;
      if (const int ms = readAfter ? readAfter(steps) : 0; ms >= 0 && over >= rail) due.push_back({time + ms, n});
      return true;
    }
    int offset() const { return from + int(std::lround((to - from) * std::clamp((time - wheeled) / glide, 0.0, 1.0))); }
    void read() {
      while (!due.empty() && due.front().first <= time) {
        up = due.front().second < 0;
        turn(90 * due.front().second);
        due.erase(due.begin());
      }
    }
    void turn(int by) {
      from = offset();
      to = std::clamp(to + by, 0, end() + slack);
      wheeled = time;
    }
    putgd::record::RunFrame frame() {
      read();
      if (tick) tick();
      // More of the page loads once its end has been seen for a while.
      if (more && offset() >= end() && time - wheeled > 900) {
        page = makePage(320, page.h + more);
        more = 0;
      }
      shot = cropFrame(page, std::min(offset(), end()), height);
      if (header && up) fillRect(shot, 0, 0, shot.w, 40, 30, 60, 90);
      if (film && offset() >= end() - 100 && offset() <= end()) fillFilm(shot, 80, film + end() - offset(), 240, film + 80 + end() - offset(), int(time / 40));
      if (plays) fillFilm(shot, 80, 200, 240, 280, int(time / 40));
      if (glows && (here || time < litUntil)) fillRect(shot, 40, 200, 280, 240, 200, 220, 255);
      return {shot.view(), time};
    }
    std::optional<putgd::record::RunFrame> nextFrame(int ms) override {
      time += std::min(ms, 30);
      if (reply && time >= answerAt) std::exchange(reply, nullptr)->store(putgd::record::PointerCheck::Clear);
      const putgd::record::RunFrame now = frame();
      if (onDamage && shot.px == sent) return {};
      sent = shot.px;
      return now;
    }
    std::optional<putgd::record::RunFrame> freshFrame(int) override { time += 20; return frame(); }
    void clear() override { canvas = MemoryCanvas(320); }
    long long top() const override { return canvas.top(); }
    long long bottom() const override { return canvas.bottom(); }
    bool readRow(long long y, uint8_t* p) const override { return canvas.readRow(y, p); }
    void writeSpan(long long y, int a, int b, const uint8_t* p) override { canvas.writeSpan(y, a, b, p); }
  };

  struct Outcome {
    putgd::record::SessionEnd end = putgd::record::SessionEnd::Finished;
    putgd::record::HandBack by = putgd::record::HandBack::None;
    bool reached = false, whole = false, top = false;
    int64_t topMs = 0;
    int64_t endMs = 0;
    int ups = 0, steps = 0;
  };

  static Outcome run(const char* name, const std::function<void(Page&, putgd::record::SessionOptions&)>& set) {
    using namespace putgd::record;
    Page page;
    std::atomic<bool> discard{false};
    SessionOptions opts;
    opts.autoScroll = opts.pointer = true;
    opts.away = RunPoint{16, -34};
    set(page, opts);
    Outcome out;
    opts.onProgress = [&](const SessionProgress& p) {
      if (p.pausedBy != HandBack::None) out.by = p.pausedBy;
      if (p.pausedBy != HandBack::None || page.time > 120000) page.stop = true;
    };
    opts.onFrame = [&](const TrackResult& r, const TrackerHint&, int64_t) { if (r.addedBottom > 0) page.grewAt = page.time; };
    ScrollSession session(page, page, page, page, opts);
    out.end = session.run(page.stop, discard);
    out.reached = session.stats().reachedEnd;
    out.top = session.stats().topReached;
    out.topMs = session.stats().toTopMs;
    out.whole = page.bottom() - page.top() == page.page.h && page.canvas.image(page.top(), page.bottom()) == page.page.px;
    out.endMs = page.time - page.grewAt;
    out.ups = page.ups;
    out.steps = page.steps;
    if (std::getenv("PUTGD_TEST_VERBOSE"))
      std::printf("%-44s %s by '%s' reached %d whole %d, %lld ms after the last row, %d steps, %d up, %lld ms, top %d after %lld ms\n", name, toString(out.end), toString(out.by), out.reached, out.whole,
                  static_cast<long long>(out.endMs), out.steps, out.ups, static_cast<long long>(page.time), out.top, static_cast<long long>(out.topMs));
    return out;
  }

  static bool ended(const Outcome& o) {
    return o.end == putgd::record::SessionEnd::PageEnd && o.reached && o.by == putgd::record::HandBack::None;
  }

  static bool handedBack(const Outcome& o) {
    return !o.reached && o.by == putgd::record::HandBack::NoMovement;
  }
};

void testLostWheelStepsBusy() {
  using namespace putgd::record;
  using Page = LostWheelHarness::Page;
  using Outcome = LostWheelHarness::Outcome;

  // Where no step gets lost nothing is new: no step up, and no longer an end.
  const Outcome plain = LostWheelHarness::run("a page that takes every step", [](Page&, SessionOptions&) {});
  check("a page's end is its end", LostWheelHarness::ended(plain) && plain.whole);
  check("without a step up, and in the same time", plain.ups == 0 && plain.endMs <= 4200);
  const Outcome atEnd = LostWheelHarness::run("already at its end", [](Page& p, SessionOptions&) { p.from = p.to = p.end(); });
  check("a page at its end from the start is handed back as before", LostWheelHarness::handedBack(atEnd) && atEnd.ups == 0 && atEnd.steps == 8);
  const Outcome small = LostWheelHarness::run("a page that fits", [](Page& p, SessionOptions&) { p.page = makePage(320, 480); });
  check("so is one that fits the region", LostWheelHarness::handedBack(small) && small.ups == 0 && small.steps == 8);

  // The page reads a step only after it was busy, and has lost it if the pointer is gone by then.
  for (int busy : {60, 250, 700}) {
    const Outcome two = LostWheelHarness::run("busy at two steps", [&](Page& p, SessionOptions&) { p.readAfter = [busy](int step) { return step == 6 || step == 7 ? busy : 0; }; });
    check("two steps a busy page lost are not its end", LostWheelHarness::ended(two) && two.whole);
    const Outcome often = LostWheelHarness::run("busy at two steps of three", [&](Page& p, SessionOptions&) { p.readAfter = [busy](int step) { return step > 1 && step % 3 ? busy : 0; }; });
    check("nor where most steps get lost", LostWheelHarness::ended(often) && often.whole);
    const Outcome always = LostWheelHarness::run("always busy", [&](Page& p, SessionOptions&) { p.readAfter = [busy](int step) { return step > 1 ? busy : 0; }; });
    check("nor where all do", LostWheelHarness::ended(always) && always.whole);
  }
}

void testLostWheelStepsAtEnd() {
  using namespace putgd::record;
  using Page = LostWheelHarness::Page;
  using Outcome = LostWheelHarness::Outcome;

  // Steps that never reach the page at all, and a page that stops for good.
  const auto lose = [](Page& p, int from, int count) { p.readAfter = [=](int step) { return step == 4 || (step >= from && step < from + count) ? -1 : 0; }; };
  for (int count = 2; count <= 9; ++count) {
    const Outcome o = LostWheelHarness::run("loses one step, then some", [&](Page& p, SessionOptions&) { lose(p, 9, count); });
    check("a page that lost a step before must answer at its end", LostWheelHarness::ended(o) && o.whole);
  }
  // The proof's step down is lost, and then two more: the answer before counts no longer.
  const Outcome again = LostWheelHarness::run("answers once, then loses three", [&](Page& p, SessionOptions&) {
    p.readAfter = [](int step) { return step == 4 || (step >= 9 && step <= 12) || (step >= 14 && step <= 16) ? -1 : 0; };
  });
  check("an earlier answer does not prove a later end", LostWheelHarness::ended(again) && again.whole);
  const Outcome dead = LostWheelHarness::run("loses one step, then all", [&](Page& p, SessionOptions&) { lose(p, 9, 100000); });
  check("one that stops answering is handed back, not called done", LostWheelHarness::handedBack(dead) && !dead.whole);
  check("within twelve seconds", dead.endMs <= 12000);
  const Outcome playing = LostWheelHarness::run("loses one step, then all, beside a video", [&](Page& p, SessionOptions&) { p.plays = true; lose(p, 9, 100000); });
  check("a video that plays on is no answer", !playing.reached && !playing.whole);
  const Outcome lit = LostWheelHarness::run("loses one step, then all, and lights up", [&](Page& p, SessionOptions&) { p.glows = true; lose(p, 9, 100000); });
  check("nor is what lights up under the pointer", !lit.reached && !lit.whole);
  // A side bar that sticks once the page has moved takes the wheel at the first wheel point.
  const Outcome bar = LostWheelHarness::run("a side bar sticks", [](Page& p, SessionOptions&) { p.tick = [&p] { p.rail = p.offset() > 300 ? 80 : 0; }; });
  check("a wheel point that stops scrolling lost no step", LostWheelHarness::ended(bar) && bar.whole && bar.ups == 0);

  // What a page may do on the way up and back down.
  for (int height : {200, 480}) {
    const Outcome o = LostWheelHarness::run("pulled past its end", [&](Page& p, SessionOptions&) { p.slack = 100; p.height = height; lose(p, 0, 0); });
    check("a page pulled past its end answers", LostWheelHarness::ended(o) && o.whole && o.ups > 0);
  }
  const Outcome header = LostWheelHarness::run("a header comes back", [&](Page& p, SessionOptions&) { p.header = true; lose(p, 0, 0); });
  check("a header that comes back on the way up is not in the image", LostWheelHarness::ended(header) && header.whole && header.ups > 0);
  const Outcome stays = LostWheelHarness::run("a header comes back and stays", [&](Page& p, SessionOptions&) {
    p.header = true;
    lose(p, 0, 0);
    p.tick = [&p] { p.up = p.ups > 0; };
  });
  check("nor one that stays, and it is tried once", (LostWheelHarness::ended(stays) || LostWheelHarness::handedBack(stays)) && stays.whole && stays.ups == 1);
  const Outcome more = LostWheelHarness::run("more of the page loads", [&](Page& p, SessionOptions&) { p.more = 700; lose(p, 0, 0); });
  check("what loads at the end is captured", LostWheelHarness::ended(more) && more.whole && more.ups > 0);
  const Outcome film = LostWheelHarness::run("a video at the end", [&](Page& p, SessionOptions&) { p.film = 250; lose(p, 0, 0); });
  check("a video at the end does not hold it up", (LostWheelHarness::ended(film) || LostWheelHarness::handedBack(film)) && film.ups >= 1 && film.ups <= 3 && film.endMs <= 12000);

  // The person wins at any time.
  for (int after : {10, 150, 400}) {
    bool paused = false;
    const Outcome o = LostWheelHarness::run("the mouse moves meanwhile", [&](Page& p, SessionOptions& opts) {
      lose(p, 0, 0);
      p.tick = [&p, &paused, after] { paused = p.firstUpAt >= 0 && p.time - p.firstUpAt >= after; };
      opts.paused = [&paused] { return paused; };
    });
    check("the mouse stops the check", o.by == HandBack::Pointer && !o.reached);
    bool pressed = false;
    const Outcome key = LostWheelHarness::run("Home is pressed meanwhile", [&](Page& p, SessionOptions&) {
      lose(p, 0, 0);
      p.tick = [&p, &pressed, after] {
        if (!pressed && p.firstUpAt >= 0 && p.time - p.firstUpAt >= after) { pressed = true; p.turn(-900); }
      };
    });
    check("so does a key that scrolls the page away", key.by == HandBack::Scrolled && !key.reached);
  }
}

void testLostWheelStepsToTop() {
  using namespace putgd::record;
  using Page = LostWheelHarness::Page;
  using Outcome = LostWheelHarness::Outcome;

  // #2725: the way to the top, from the middle of a chat with a rail beside it that takes no wheel. The first two
  // steps go to the rail, and then each other wheel point gets one, which a busy page may lose.
  const auto toTop = [](Page& p, SessionOptions& opts) {
    opts.fromTop = true;
    p.rail = 80;
    p.from = p.to = 600;
  };
  const Outcome calm = LostWheelHarness::run("to the top", toTop);
  check("the way to the top finds the pane that scrolls", calm.top && LostWheelHarness::ended(calm) && calm.whole);
  check("with no step more than it needs", calm.ups == 6);
  for (int busy : {60, 250}) {
    const Outcome lost = LostWheelHarness::run("to the top, busy", [&](Page& p, SessionOptions& opts) {
      toTop(p, opts);
      p.readAfter = [busy](int step) { return step <= 5 ? busy : 0; };
    });
    check("a step a busy page lost is not its top", lost.top && LostWheelHarness::ended(lost) && lost.whole);
    const Outcome way = LostWheelHarness::run("to the top, busy on the way", [&](Page& p, SessionOptions& opts) {
      toTop(p, opts);
      p.page = makePage(320, 7000);
      p.from = p.to = 6000;
      p.rail = 0;
      p.readAfter = [busy](int step) { return step % 3 ? busy : 0; };
    });
    check("nor are two on the way", way.top && LostWheelHarness::ended(way) && way.whole);
  }
  // The first lost step is a plain one, or the larger one that follows a step that moved the page.
  for (int first : {1, 2}) {
    const Outcome three = LostWheelHarness::run("to the top, three lost in a row", [&](Page& p, SessionOptions& opts) {
      toTop(p, opts);
      p.page = makePage(320, 7000);
      p.from = p.to = 6000;
      p.rail = 0;
      p.readAfter = [first](int step) { return step == first || (step >= first + 2 && step <= first + 5) ? -1 : 0; };
    });
    check("nor are three in a row, once one was lost", three.top && LostWheelHarness::ended(three) && three.whole);
  }
  // What lights up under the pointer goes out only when it has left. That is no movement.
  for (int from : {0, 600}) {
    const Outcome lit = LostWheelHarness::run("to the top, lights up", [&](Page& p, SessionOptions& opts) { toTop(p, opts); p.from = p.to = from; p.glows = true; p.here = false; opts.toTopRestlessMs = 2500; });
    check("a part that lights up is no movement on the way", lit.top && LostWheelHarness::ended(lit) && lit.whole);
    check("and holds up nothing", lit.ups <= (from ? 7 : 6) && lit.topMs <= 5500);
  }
  // Hyprland and Budgie: frames with the pointer in them are left out, and a page that jumps sends no other.
  for (int answer : {0, 100, 250}) for (double glide : {1.0, 120.0}) {
    int checks = 0;
    const Outcome blind = LostWheelHarness::run("to the top, frames left out", [&](Page& p, SessionOptions& opts) {
      toTop(p, opts);
      p.page = makePage(320, 7000);
      p.from = p.to = 6000;
      p.onDamage = opts.blindVisits = true;
      p.glide = glide;
      if (answer) opts.checkPointer = [&p, &checks, answer](std::shared_ptr<std::atomic<PointerCheck>> reply) {
        p.answerAt = p.time + (++checks % 3 ? 0 : answer);  // the third is the one after the wheel
        p.reply = std::move(reply);
      };
    });
    check("a step seen only in a frame left out counts on the way", blind.top && LostWheelHarness::ended(blind) && blind.whole);
    check("in as many steps", blind.ups == 8);
  }
  const Outcome atTop = LostWheelHarness::run("at its top already", [&](Page& p, SessionOptions& opts) { toTop(p, opts); p.from = p.to = 0; });
  check("a page at its top takes no longer", atTop.top && atTop.ups == 5 && atTop.topMs <= 4100 && LostWheelHarness::ended(atTop) && atTop.whole);
  const Outcome gone = LostWheelHarness::run("to the top, then never again", [&](Page& p, SessionOptions& opts) {
    toTop(p, opts);
    p.readAfter = [](int step) { return step > 3 ? -1 : 0; };
  });
  check("a page that stops answering on the way is not called done", LostWheelHarness::handedBack(gone));
}

// #3674: a playing video that fills the first screen. Going back doesn't find
// the page there, so the session says why it is lost. No other loss is called that.
struct OpeningVideoOutcome {
  bool lost = false, ended = false;
  int64_t saidAt = -1;
  long long height = 0;
};

OpeningVideoOutcome runOpeningVideo(int film, bool autoScroll, std::function<int(int64_t)> hand, int sky = 0) {
  using namespace putgd::record;
  struct Page : RunFrames, RunClock, RunInjector, SessionCanvas {
    Buf page = makePage(480, 3600), shot, still, next;
    MemoryCanvas canvas{480};
    int64_t time = 0, picture = -1;
    int height = 360, film = 0, sky = 0, offset = 0;  // rows of the film, and of plain sky at its top
    std::function<int(int64_t)> hand;  // where the person has the page
    int64_t nowMs() override { return time; }
    void sleepMs(int ms) override { time += ms; }
    bool movePointer(int, int) override { return true; }
    bool scroll(int n) override { offset = std::clamp(offset + 60 * n, 0, page.h - height); return true; }
    RunFrame frame() {
      if (hand) offset = hand(time);
      shot = cropFrame(page, offset, height);
      play();
      return {shot.view(), time};
    }
    // One still picture fades into the next within 150 ms.
    void play() {
      if (film <= offset) return;
      if (still.w == 0 || picture != time / 150) {
        picture = time / 150;
        still = next = Buf{480, film, std::vector<uint8_t>(size_t(480) * size_t(film) * 4)};
        fillNoise(still, 0, 0, 480, film, uint32_t(picture));
        fillNoise(next, 0, 0, 480, film, uint32_t(picture + 1));
      }
      const int part = int(time % 150);
      for (int y = offset; y < std::min(film, offset + height); ++y)
        for (int x = 0; x < 480 * 4; ++x) {
          const size_t at = size_t(y) * 480 * 4 + size_t(x);
          shot.px[at - size_t(offset) * 480 * 4] = y < sky ? 228 : uint8_t((still.px[at] * (150 - part) + next.px[at] * part) / 150);
        }
    }
    std::optional<RunFrame> nextFrame(int ms) override { time += std::min(ms, 33); return frame(); }
    std::optional<RunFrame> freshFrame(int) override { time += 20; return frame(); }
    void clear() override { canvas = MemoryCanvas(480); }
    long long top() const override { return canvas.top(); }
    long long bottom() const override { return canvas.bottom(); }
    bool readRow(long long y, uint8_t* p) const override { return canvas.readRow(y, p); }
    void writeSpan(long long y, int a, int b, const uint8_t* p) override { canvas.writeSpan(y, a, b, p); }
  };
  Page page;
  page.film = film;
  page.sky = sky;
  page.hand = std::move(hand);
  std::atomic<bool> stop{false}, discard{false};
  SessionOptions opts;
  opts.autoScroll = autoScroll;
  OpeningVideoOutcome out;
  opts.onProgress = [&](const SessionProgress& p) {
    if (p.lostToVideo && out.saidAt < 0) out.saidAt = page.time;
    if (p.lostToVideo) check("only a lost page is lost to a video", p.state == SessionState::Lost);
  };
  opts.onFrame = [&](const TrackResult&, const TrackerHint&, int64_t t) { if (t > 20000) stop = true; };
  ScrollSession session(page, page, page, page, opts);
  session.run(stop, discard);
  out.lost = session.stats().endedLost;
  out.ended = session.stats().lostToVideo;
  out.height = session.stats().bottom - session.stats().top;
  return out;
}

void testOpeningVideo() {
  // Two seconds at the top, then down in steps the tracker follows on any page.
  const auto slowly = [](int64_t t) { return int(std::clamp<int64_t>((t - 2000) / 33 * 20, 0, 1500)); };
  const OpeningVideoOutcome byHand = runOpeningVideo(360, false, slowly);
  check("a video that fills the screen is said by hand", byHand.lost && byHand.ended && byHand.saidAt > 0 && byHand.saidAt < 1500);
  check("and the image is the first screen", byHand.height == 360);
  const OpeningVideoOutcome byItself = runOpeningVideo(360, true, {});
  check("and with auto-scroll", byItself.lost && byItself.ended && byItself.saidAt > 0);
  const OpeningVideoOutcome lowerHalf = runOpeningVideo(360, false, slowly, 190);
  check("and where only the lower half of the video moves", lowerHalf.lost && lowerHalf.ended && lowerHalf.saidAt > 0);
  const OpeningVideoOutcome below = runOpeningVideo(360, false, [&](int64_t t) { return 360 + slowly(t); });
  check("a capture that starts below the video is whole", !below.lost && !below.ended && below.height == 360 + 1500);
}

void testOpeningVideoFastScroll() {
  // Lost for another reason: past more than a screen at once, and on like that.
  for (int start : {0, 2000}) {
    const auto jumps = [start](int64_t t) { return t < start + 50 ? 0 : 400 + int(t / 33 % 5) * 500; };
    for (int film : {0, 120, 160}) {
      const OpeningVideoOutcome fast = runOpeningVideo(film, false, jumps);
      check("a page scrolled too fast is not lost to a video", fast.lost && !fast.ended && fast.saidAt < 0);
    }
  }
}

// #3842: a bar that stays on the screen while the page passes under it, blurred
// and see-through as on X: only its labels and its line are pinned. The page
// between them changes there, but is not a video, and no blurred copy of a line
// may take the place of the clear one, whichever of the two came first.
enum class Under { Text, Video, NewText };
void testSeeThroughBar(const char* name, bool dark, bool foot, bool up, int fromFrame, int slow, Under under) {
  constexpr int W = 800, H = 900, kBar = 54, kSpread = 9;
  constexpr int vx0 = 240, vx1 = 560, vy0 = 1100, vy1 = 1300;
  Buf page = makeProse(W, 2800, 3);
  if (dark)
    for (size_t i = 0; i < page.px.size(); ++i)
      if (i % 4 != 3) page.px[i] = uint8_t(255 - page.px[i]);
  const int ground = dark ? 0 : 255;
  // Its first rows as only the first picture shows them.
  Buf before = page;
  if (under == Under::NewText) {
    const Buf other = makeProse(W, 400, 11);
    for (size_t i = 0; i < other.px.size(); ++i) before.px[i] = i % 4 == 3 || !dark ? other.px[i] : uint8_t(255 - other.px[i]);
  }
  const auto shown = [&](int picture) {
    Buf p = picture ? page : before;
    if (under == Under::Video) fillFilm(p, vx0, vy0, vx1, vy1, picture);
    return p;
  };
  const auto draw = [&](int pos, int picture) {
    Buf f = cropFrame(shown(picture), pos, H);
    if (picture < fromFrame) return f;
    const int y0 = foot ? H - kBar : 0, y1 = y0 + kBar;
    // The mean of the pixels around each, only of those under the bar, then a
    // third of it on the page's own ground.
    std::vector<std::array<int, 3>> across(size_t(W) * kBar);
    for (int y = 0; y < kBar; ++y)
      for (int x = 0; x < W; ++x)
        for (int c = 0; c < 3; ++c) {
          int sum = 0;
          for (int k = -kSpread; k <= kSpread; ++k)
            sum += f.px[(size_t(y0 + y) * W + size_t(std::clamp(x + k, 0, W - 1))) * 4 + size_t(c)];
          across[size_t(y) * W + size_t(x)][size_t(c)] = sum;
        }
    for (int y = 0; y < kBar; ++y)
      for (int x = 0; x < W; ++x)
        for (int c = 0; c < 3; ++c) {
          int sum = 0;
          for (int k = -kSpread; k <= kSpread; ++k)
            sum += across[size_t(std::clamp(y + k, 0, kBar - 1)) * W + size_t(x)][size_t(c)];
          const int mean = sum / ((2 * kSpread + 1) * (2 * kSpread + 1));
          f.px[(size_t(y0 + y) * W + size_t(x)) * 4 + size_t(c)] = uint8_t((mean * 35 + ground * 65) / 100);
        }
    const uint32_t ink = dark ? 0xE7E9EAu : 0x0F1419u;
    drawLetters(f, 100, y0 + 20, "First", ink, 10, 14);
    drawLetters(f, 370, y0 + 20, "Second", ink, 10, 14);
    drawLetters(f, 640, y0 + 20, "Third", ink, 10, 14);
    fillBox(f, 0, foot ? y0 : y1 - 1, W, foot ? y0 + 1 : y1, dark ? 0x2F3336u : 0xCFD9DEu);
    return f;
  };
  MemoryCanvas canvas(W);
  ScrollTracker tracker(canvas);
  std::vector<int> stops;
  constexpr std::array<int, 8> eased = {12, 22, 26, 23, 17, 11, 5, 4};
  for (int pos = up ? 1700 : 0, k = 0; k < 14 * 8 / slow; ++k) {
    stops.push_back(pos);
    int step = 0;
    for (int j = 0; j < slow; ++j) step += eased[size_t(k * slow + j) % eased.size()];
    pos += up ? -step : step;
  }
  bool followed = true;
  for (size_t k = 0; k < stops.size(); ++k) {
    const TrackResult r = tracker.addFrame(draw(stops[k], int(k)).view(), {}, 40LL * int(k));
    followed &= r.status == TrackStatus::Placed && r.position == stops[k] - stops[0];
  }
  const TrackTotals t = tracker.finish();
  check((std::string(name) + ": every frame placed").c_str(), followed);
  const int lo = std::min(stops.front(), stops.back()), hi = std::max(stops.front(), stops.back()) + H;
  if (t.bottom - t.top != hi - lo) return check(name, false);
  const auto image = canvas.image(t.top, t.bottom);
  // Not the bar's own place in the picture, nor what no frame showed without it.
  // Downwards the rows beside it count: they go under it first, and only the
  // capture's first frame shows them clear.
  const bool down = !foot && !up;
  // Where the text changed, from the first row that two pictures show clear.
  const int y0 = lo + (foot ? 0 : under == Under::NewText ? kBar + stops[2] + 4 : down ? kBar : 2 * kBar), y1 = hi - (foot ? 2 * kBar : 0);
  int film = INT_MAX;
  std::vector<int> off(size_t(W / 8) * size_t((y1 - y0) / 8 + 1), 0);
  for (int y = y0; y < y1; ++y)
    for (int x = 0; x < W; ++x) {
      if (under == Under::Video && y >= vy0 - 8 && y < vy1 + 8 && x >= vx0 - 48 && x < vx1 + 48) continue;
      const uint8_t *a = &image[(size_t(y - lo) * W + size_t(x)) * 4], *b = &page.px[(size_t(y) * W + size_t(x)) * 4];
      off[size_t((y - y0) / 8) * (W / 8) + size_t(x / 8)] += std::abs(a[0] - b[0]) > 24;
    }
  // Pieces of letters, 8 pixels each way; not a line a row high at the bar's edge.
  const auto bad = std::count_if(off.begin(), off.end(), [](int n) { return n >= 12; });
  for (size_t k = 0; under == Under::Video && k < stops.size(); ++k) {
    const Buf p = shown(int(k));
    int other = 0;
    for (int y = vy0 + 8; y < vy1 - 8; ++y)
      for (int x = vx0 + 8; x < vx1 - 8; ++x)
        other += std::memcmp(&image[(size_t(y - lo) * W + size_t(x)) * 4], &p.px[(size_t(y) * W + size_t(x)) * 4], 3) != 0;
    film = std::min(film, other);
  }
  if (bad) std::fprintf(stderr, "  %s: %d pieces of text off\n", name, int(bad));
  // A few are left where the first frames showed the bar's place only through
  // it, and, where the text changed, in rows only one frame showed clear.
  check(name, bad <= (under == Under::NewText ? 18 : down ? 5 : 12));
  if (under == Under::Video) check((std::string(name) + ": one picture of the video").c_str(), film == 0);
}

// #3942: a hide-on-scroll-down top header that slides back into view during a
// pause or slight upward nudge must not stamp itself over already-saved page
// rows, whether it returns in place (observeDynamic/snapshotDynamic) or during
// a small upward step (compose/flushPending). An in-page playing video or
// late-loading picture must still be updated as before.
void testReturningTopHeader() {
  constexpr int W = 960, H = 720, kHdr = 80;
  // Build a white prose page with a dark section in the middle (like Logitech)
  // and blank white gaps between prose lines (like Headroom.js).
  Buf page = makeProse(W, 2600, 3);
  for (int y = 900; y < 1400; ++y)
    for (int x = 0; x < W; ++x) {
      uint8_t* p = &page.px[(size_t(y) * size_t(W) + size_t(x)) * 4];
      // Invert into dark teal background with light text.
      p[0] = uint8_t(p[0] > 200 ? 48 : 235);
      p[1] = uint8_t(p[1] > 200 ? 52 : 240);
      p[2] = uint8_t(p[2] > 200 ? 18 : 240);
      p[3] = 255;
    }
  const auto drawLightHeader = [&](Buf& f, int visH) {
    if (visH <= 0) return;
    const int topBar = std::min(visH, 28);
    fillBox(f, 0, 0, W, topBar, 0xD8F5ECu);
    if (visH > 28) {
      fillBox(f, 0, 28, W, visH, 0xFFFFFFu);
      if (visH >= 64) {
        drawLetters(f, 60, 42, "Brand", 0x111111u, 10, 14);
        drawLetters(f, 240, 42, "Shop", 0x111111u, 10, 14);
        drawLetters(f, 380, 42, "Deals", 0x111111u, 10, 14);
        fillBox(f, 680, 38, 860, std::min(visH, 68), 0xE6ECF5u);
      }
      if (visH >= kHdr - 2) fillBox(f, 0, visH - 2, W, visH, 0xDCE0E4u);
    }
  };
  const auto drawDarkHeader = [&](Buf& f, int visH) {
    if (visH <= 0) return;
    fillBox(f, 0, 0, W, visH, 0x292F36u);
    if (visH >= 40) {
      drawLetters(f, 180, 18, "Header", 0x4ECDC4u, 10, 14);
      drawLetters(f, 540, 18, "Links", 0xE6E6E6u, 10, 14);
    }
  };

  // Case 1: pause in place (d == 0) over an already-saved dark section while a
  // light hide-on-scroll-down header slides back in and hides again.
  {
    MemoryCanvas canvas(W);
    ScrollTracker tracker(canvas);
    long long ts = 0;
    const auto send = [&](int pos, int hdrVis) {
      Buf f = cropFrame(page, pos, H);
      drawLightHeader(f, hdrVis);
      tracker.addFrame(f.view(), {}, ts);
      ts += 33;
    };
    // Header visible at top of page, hides as we scroll down.
    send(0, kHdr);
    for (int pos = 60; pos <= 960; pos += 60) send(pos, pos <= 120 ? std::max(0, kHdr - pos) : 0);
    // Pause at pos=960 (rows 960..1040 are already saved dark section):
    // header slides back in during d == 0, sits while scrolling resumes a few
    // pixels (triggering snapshotDynamic on nightly), then slides out.
    for (int vis : {18, 38, 58, 72, kHdr, kHdr, kHdr, kHdr}) send(960, vis);
    send(968, kHdr);
    send(980, 52);
    send(996, 20);
    // Continue scrolling down.
    for (int pos = 1020; pos <= 1560; pos += 60) send(pos, 0);
    const TrackTotals t = tracker.finish();
    const auto img = canvas.image(t.top, t.bottom);
    int wrong = 0;
    for (int y = 960; y < 960 + kHdr + 16; ++y)
      for (int x = 0; x < W; ++x) {
        const size_t o = (size_t(y - t.top) * size_t(W) + size_t(x)) * 4;
        const size_t p = (size_t(y) * size_t(W) + size_t(x)) * 4;
        wrong += std::abs(int(img[o]) - int(page.px[p])) > 24 ||
                 std::abs(int(img[o + 1]) - int(page.px[p + 1])) > 24 ||
                 std::abs(int(img[o + 2]) - int(page.px[p + 2])) > 24;
      }
    check("returning light header on pause does not stamp saved dark section",
          t.bottom - t.top == 1560 + H && wrong == 0);
  }

  // Case 2: slight upward nudge (d < 0) over an already-saved white section
  // while a dark header slides down and sits, then hides on scroll down.
  {
    MemoryCanvas canvas(W);
    ScrollTracker tracker(canvas);
    long long ts = 0;
    const auto send = [&](int pos, int hdrVis) {
      Buf f = cropFrame(page, pos, H);
      drawDarkHeader(f, hdrVis);
      tracker.addFrame(f.view(), {}, ts);
      ts += 33;
    };
    send(0, 64);
    for (int pos = 60; pos <= 660; pos += 60) send(pos, pos <= 120 ? std::max(0, 64 - pos) : 0);
    // Nudge slightly up while dark header slides in, pause, then scroll down.
    send(644, 24);
    send(632, 48);
    for (int i = 0; i < 6; ++i) send(632, 64);
    send(650, 32);
    send(690, 0);
    for (int pos = 750; pos <= 1050; pos += 60) send(pos, 0);
    const TrackTotals t = tracker.finish();
    const auto img = canvas.image(t.top, t.bottom);
    int wrong = 0;
    for (int y = 632; y < 632 + 72; ++y)
      for (int x = 0; x < W; ++x) {
        const size_t o = (size_t(y - t.top) * size_t(W) + size_t(x)) * 4;
        const size_t p = (size_t(y) * size_t(W) + size_t(x)) * 4;
        wrong += std::abs(int(img[o]) - int(page.px[p])) > 24 ||
                 std::abs(int(img[o + 1]) - int(page.px[p + 1])) > 24 ||
                 std::abs(int(img[o + 2]) - int(page.px[p + 2])) > 24;
      }
    check("returning dark header on upward nudge does not stamp saved white section",
          t.bottom - t.top == 1050 + H && wrong == 0);
  }

  // Case 3: negative control — an in-page playing video (not a top-edge bar)
  // paused in view still updates cleanly from one frame.
  {
    constexpr int vx0 = 240, vx1 = 720, vy0 = 700, vy1 = 880;
    MemoryCanvas canvas(W);
    ScrollTracker tracker(canvas);
    long long ts = 0;
    const auto drawFrame = [&](int pos, int anim) {
      Buf f = cropFrame(page, pos, H);
      for (int py = vy0; py < vy1; ++py) {
        const int y = py - pos;
        if (y < 0 || y >= H) continue;
        for (int x = vx0; x < vx1; ++x) {
          const bool bar = ((py - vy0) / 8 + (x - vx0) / 8 + anim) % 3 == 0;
          uint8_t* p = &f.px[(size_t(y) * size_t(W) + size_t(x)) * 4];
          p[0] = uint8_t(bar ? 40 : 180);
          p[1] = uint8_t(bar ? (60 + anim * 17) % 200 : 120);
          p[2] = uint8_t(bar ? 200 : (80 + anim * 23) % 200);
          p[3] = 255;
        }
      }
      return f;
    };
    int anim = 0;
    for (int pos = 0; pos <= 600; pos += 60) {
      tracker.addFrame(drawFrame(pos, anim++).view(), {}, ts);
      ts += 33;
    }
    for (int i = 0; i < 6; ++i) {
      tracker.addFrame(drawFrame(600, anim++).view(), {}, ts);
      ts += 33;
    }
    for (int pos = 660; pos <= 1080; pos += 60) {
      tracker.addFrame(drawFrame(pos, anim++).view(), {}, ts);
      ts += 33;
    }
    const TrackTotals t = tracker.finish();
    const auto img = canvas.image(t.top, t.bottom);
    int best = INT_MAX;
    for (int k = 0; k < anim; ++k) {
      Buf ref = drawFrame(vy0, k);
      int bad = 0;
      for (int y = vy0 + 8; y < vy1 - 8; ++y)
        for (int x = vx0 + 8; x < vx1 - 8; ++x) {
          const size_t o = (size_t(y - t.top) * size_t(W) + size_t(x)) * 4;
          const size_t r = (size_t(y - vy0) * size_t(W) + size_t(x)) * 4;
          bad += img[o] != ref.px[r] || img[o + 1] != ref.px[r + 1] || img[o + 2] != ref.px[r + 2];
        }
      best = std::min(best, bad);
    }
    check("in-page video during pause is still captured from one frame",
          t.bottom - t.top == 1080 + H && best == 0);
  }
}

void testSeeThroughBars() {
  testReturningTopHeader();
  testSeeThroughBar("text under a see-through bar", true, false, false, 0, 1, Under::Text);
  testSeeThroughBar("text under a see-through bar, light", false, false, false, 0, 1, Under::Text);
  testSeeThroughBar("text under a see-through bar, quickly", true, false, false, 0, 3, Under::Text);
  testSeeThroughBar("text under a see-through bar at the foot", true, true, false, 0, 1, Under::Text);
  testSeeThroughBar("text that comes out from under a see-through bar", true, false, true, 0, 1, Under::Text);
  testSeeThroughBar("a see-through bar that comes later", true, false, false, 24, 1, Under::Text);
  testSeeThroughBar("a video that passes under a see-through bar", true, false, false, 0, 1, Under::Video);
  testSeeThroughBar("a video that passes under one quickly", true, false, false, 0, 3, Under::Video);
  testSeeThroughBar("a video that comes out from under one", true, false, true, 0, 1, Under::Video);
  testSeeThroughBar("text that changes after the first picture", true, false, false, 0, 1, Under::NewText);
}

struct Group {
  const char* name;
  void (*run)();
};

constexpr Group groups[] = {
    {"lostbusy", testLostWheelStepsBusy},
    {"redraw", testPointerAndRedraw},
    {"lostend", testLostWheelStepsAtEnd},
    {"losttop", testLostWheelStepsToTop},
    {"aliases", testAliases},
    {"videofast", testOpeningVideoFastScroll},
    {"colour", testPagesThatChangeColour},
    {"liststeps", testListUnderRestingPointerSteps},
    {"listsmooth", testListUnderRestingPointerSmooth},
    {"video", testOpeningVideo},
    {"sidebars", testSidebars},
    {"snapping", testSnapping},
    {"uneven", testUnevenLines},
    {"stripes", testWideStripedPages},
    {"loss", testLoss},
    {"tables", testFollowingRepeatingTable},
    {"kwin", testKwinWatchRestAndFallbackVisits},
    {"controls", testWideStripedControls},
    {"veil", testSeeThroughBars},
};
}  // namespace

int main(int argc, char** argv) {
  // Running the executable directly still exercises the complete workload.
  bool ran = false;
  for (const auto& group : groups) {
    if (argc == 1 || (argc == 2 && std::strcmp(argv[1], group.name) == 0)) {
      group.run();
      ran = true;
    }
  }
  if (!ran) return 2;
  if (g_fail) return 1;
  std::puts("PASS scroll_tracker_contract (bounded memory-safety workload)");
  return 0;
}
