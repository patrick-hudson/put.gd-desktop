// Bounded ScrollTracker + MemoryCanvas memory-safety workload for ASan/UBSan.
// Exercises forward scrolling, excluded regions, scroll-back, static frames,
// invalid inputs, height caps, and finish() composition without synthetic matrices.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "core/ScrollTracker.h"
#include "record/ScrollSession.h"
#include "record/ScrollPointerHistory.h"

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
  auto runExact = [&](const char* label, const Buf& page, const std::vector<int>& ys, long long expectedH) {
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
    runExact("repeating table +700 narrow jump anchored by unique header placed", anchoredNarrow, {0, 700}, 1500);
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
      bool noWrong = true;
      for (int i = 0; i <= 10; ++i) {
        const int y = i * 246;
        const auto res = tracker.addFrame(cropFrame(p, y, 480).view());
        if (res.status == TrackStatus::Placed && res.position != y) noWrong = false;
      }
      check("rejected repeating step does not jump far back in saved image", noWrong);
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
  check("wheel jump spans both sides", track(before, after, wheel) == 400);
  check("stationary ruler stays put", track(before, before, wheel) == 0);
  check("off-hint box stays put", track(before, after, {true, 80, 32}) == 0);
  Buf repeated = after;
  std::memcpy(repeated.px.data() + 720 * page.w * 4, before.px.data(), 80 * page.w * 4);
  check("second overlap stays put", track(before, repeated, wheel) == 0);
  for (int x : {0, 316}) {
    Buf a = before, b = after;
    for (Buf* frame : {&a, &b})
      std::memset(frame->px.data() + 4 * (100 * page.w + x), 0, 32);
    check("fixed detail stays put", track(a, b, wheel) == 0);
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
    check("inner pane stays put", track(a, b, wheel) == 0);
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
  trial(48, 1088, 192, -1, {true, 272, 143, 64, 5}, false);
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
        if (time > 3000) stop = true;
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
          if (elapsed < (doneAtReturn ? 100 : 15)) return;
          if (doneAtReturn) page.stop = true;
          if (trial == Trial::CancelAtReturn) page.discard = true;
          if (trial == Trial::RestartAtReturn) {
            page.serial = 2;
            if (elapsed > 15) page.stop = true;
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
        if (delay < 15) return;
        if (trial == Trial::Cancel) page.discard = true;
        if (trial == Trial::Stop) page.stop = true;
        if (trial == Trial::Takeover) page.paused = true;
        if (trial == Trial::Disconnect || trial == Trial::Takeover || trial == Trial::Stop || trial == Trial::Cancel)
          reply->store(PointerCheck::Unavailable);
        if (delay == 250 && trial == Trial::LastClear) reply->store(PointerCheck::Clear);
        if (delay == 250 && trial == Trial::LastNudge) reply->store(PointerCheck::Moved);
        if (trial == Trial::Restart) {
          page.serial = 2;
          reply->store(PointerCheck::Clear);
          if (delay > 15) page.stop = true;
        }
        if (delay >= 115 && trial == Trial::Nudge) reply->store(PointerCheck::Moved);
        if (delay >= 115 && trial == Trial::Clear) reply->store(PointerCheck::Clear);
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
      check("wait for delayed clear", page.wheeled - page.asked == (trial == Trial::Clear ? 115 : 250));
      check("rest, approach, placement, return and no early retry", checks == 3 && page.moves == 4 && page.time - page.wheeled >= 500);
    } else {
      check("no placement, wheel or return on uncertainty", page.moves == 2 && page.wheeled < 0);
    }
    if (trial == Trial::Nudge || trial == Trial::LastNudge || trial == Trial::Takeover) check("hand wins", reason == HandBack::Pointer);
    if (trial == Trial::Disconnect || trial == Trial::Timeout)
      check("no invented motion", reason == HandBack::PointerUnavailable && page.time - page.asked < 400);
    if (trial == Trial::Stop) check("Done still requests the final screen on the way up", page.fresh == 1);
    if (trial == Trial::Cancel || trial == Trial::Stop || trial == Trial::Restart)
      check("interruption is not a handback", session.stats().handBacks == 0);
    if (trial == Trial::Cancel || trial == Trial::Stop)
      check("interrupt pending check", end == (trial == Trial::Cancel ? SessionEnd::Discarded : SessionEnd::Finished)
            && page.time - page.asked < 100);
  }
}

}  // namespace

int main() {
  testWheelPointerCheck();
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
    // #2635: two delayed Shell reports on Fedora 44, received after rest.
    putgd::record::ScrollPointerHistory history;
    history.sent(159143, 176, 783);
    history.sent(159182, 144, 856);
    check("delayed wheel report", history.matches(159144, 176, 783, 4));
    check("hand during visit", !history.matches(159144, 181, 783, 4));
    check("hand at old target after rest", !history.matches(159183, 176, 783, 4));
    history.sent(248011, 176, 783);
    history.sent(248078, 144, 856);
    check("same millisecond as send", history.matches(248011, 176, 783, 4));
    check("rest supersedes visit", !history.matches(248078, 176, 783, 4));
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
  testExcludedBarAndStickyHeader();
  testChatHighlight(true);
  testChatHighlight(false);
  testChatBars(24, {2, 6, 12, 14, 16, 16, 14, 12, 6, 2});
  // A longer first step carries the topic edge into the next block.
  testChatBars(12, {11, 3, 14, 16, 16, 14, 12, 8, 6});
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
  testFollowingRepeatingTable();
  testHintedSnap();
  testClampedSnap();
  testSplitSnap();
  testBoxedSnap();
  testPaneMargins();
  testPanelOverlap();
  testPaneGutters();
  for (Split split : {Split::Whole, Split::Partial, Split::Reverse, Split::Takeover})
    testSnapScroll(false, false, split);
  testSnapScroll(false, false, Split::None, true);
  testSnapScroll(false);
  testSnapScroll(true);
  testSnapScroll(false, true);
  if (g_fail) return 1;
  std::puts("PASS scroll_tracker_contract (bounded memory-safety workload)");
  return 0;
}
