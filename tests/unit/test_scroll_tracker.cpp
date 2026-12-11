// Bounded ScrollTracker + MemoryCanvas memory-safety workload for ASan/UBSan.
// Exercises forward scrolling, excluded regions, scroll-back, static frames,
// invalid inputs, height caps, and finish() composition without synthetic matrices.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "core/ScrollTracker.h"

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

}  // namespace

int main() {
  testForwardAndStaticAndScrollBack();
  testExcludedBarAndStickyHeader();
  testInvalidInputsAndHeightCap();
  if (g_fail) return 1;
  std::puts("PASS scroll_tracker_contract (bounded memory-safety workload)");
  return 0;
}
