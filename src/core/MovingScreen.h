// Whether the screen a scrolling capture opens with keeps changing by itself
// over most of its area, as one filled by a playing video does (#3674). The
// tracker finds a page by what stayed the same, so it loses that screen, and
// scrolling back doesn't help. This tells such a loss from every other one. It
// only looks at the frames: where they are joined never depends on it.
#pragma once

#include "ScrollTracker.h"

#include <cstdint>
#include <vector>

namespace putgd::scroll {

class MovingScreen {
 public:
  // Every frame from the capture's first until the page has moved. A page that
  // scrolls too fast to follow changes everywhere too, but shows another picture
  // with each frame, and a video nearly the same one.
  // lost: the tracker has lost its place with this frame or before. From then on
  // the page may be anywhere, so only the capture's first second still counts.
  void frame(const FrameView& frame, long long atMs, bool lost);
  // Holds from then on.
  bool seen() const { return verdict_ == Verdict::Moving; }

 private:
  enum class Verdict { Open, Moving, Unknown };
  Verdict verdict_ = Verdict::Open;
  // The brightness of every fourth pixel: this frame, the one before and the last look's.
  std::vector<uint8_t> now_, before_, look_;
  int width_ = 0, height_ = 0;
  long long lookedAt_ = 0, frameAt_ = 0;
  long long looks_ = 0;
  // The last looks in a row that found a large part of the screen changed, or nearly all of it.
  int large_ = 0, full_ = 0;
  int changes_ = 0, alike_ = 0;  // frames during them that changed, and those of them still like the one before
};

}  // namespace putgd::scroll
