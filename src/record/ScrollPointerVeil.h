#pragma once
#include "core/ScrollTracker.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace putgd::record {
// A person's scrolling where the desktop paints the pointer into the frames
// (#2831). The tracker keeps the place of the pointer out of the image and
// takes those cells from frames that show them clear. It draws cells no frame
// showed clear as plain colour, which hides more of the page than the pointer
// did: this keeps what the frames showed there and puts it back at the end.
class ScrollPointerVeil {
public:
    // The place of the pointer in this frame, rounded out to the tracker's
    // blocks as the tracker rounds it. Empty: nothing to keep out.
    scroll::TrackerRect cover(scroll::TrackerRect box, int width, int height, const scroll::TrackerOptions& options) const {
        const int x0 = std::max(0, box.x) / options.cellPx * options.cellPx, y0 = std::max(0, box.y) / options.blockRows * options.blockRows;
        const int x1 = std::min(width, roundUp(box.x + box.w, options.cellPx)), y1 = std::min(height, roundUp(box.y + box.h, options.blockRows));
        // A pointer that crossed much of the picture between two frames leaves
        // too little to follow the page by.
        if (x1 <= x0 || y1 <= y0 || 4LL * (x1 - x0) * (y1 - y0) > (long long)width * height || bytes_ > maxBytes) return {};
        return {x0, y0, x1 - x0, y1 - y0};
    }
    // A frame the tracker placed at page row `pos`, with `box` kept out of it.
    // `still`: the page stands where the frame before showed it.
    void placed(const scroll::FrameView& frame, long long pos, const scroll::TrackerRect& box, bool still) {
        for (auto& patch : patches_) {
            const bool aside = box.empty() || box.x >= patch.x + patch.w || box.x + box.w <= patch.x;
            for (int i = 0; i < patch.h; ++i) {
                const long long y = patch.top + i - pos;
                if (patch.seen[size_t(i)] || y < 0 || y >= frame.height || (!aside && y >= box.y && y < box.y + box.h)) continue;
                const bool inner = middle(y, frame.height);
                // The tracker draws nothing from a frame that stood still, so
                // the clear rows are kept here. Near the edges of another
                // place a header may lie over them.
                if (!still) patch.seen[size_t(i)] = inner;
                else if (inner || patch.pos == pos) std::memcpy(patch.row(i), frame.row(int(y)) + patch.x * 4, size_t(patch.w) * 4);
            }
        }
        const auto done = std::remove_if(patches_.begin(), patches_.end(), [this](const Patch& patch) {
            if (std::find(patch.seen.begin(), patch.seen.end(), 0) != patch.seen.end()) return false;
            bytes_ -= patch.px.size();
            return true;
        });
        patches_.erase(done, patches_.end());
        if (still) return;
        const Frame now{pos, box};
        if (frames_.empty() || !(frames_.back() == now)) frames_.push_back(now);
        if (box.empty()) return;
        // The pointer rests on the same rows: one patch holds them already.
        for (const auto& patch : patches_)
            if (patch.top == pos + box.y && patch.x == box.x && patch.w == box.w && patch.h == box.h) return;
        Patch patch{pos, pos + box.y, box.x, box.w, box.h, std::vector<uint8_t>(size_t(box.w) * box.h * 4), std::vector<uint8_t>(size_t(box.h), 0)};
        for (int i = 0; i < box.h; ++i) {
            std::memcpy(patch.row(i), frame.row(box.y + i) + box.x * 4, size_t(box.w) * 4);
            for (const Frame& f : frames_) {
                const long long y = patch.top + i - f.pos;
                if (middle(y, frame.height) && clear(f, patch, y)) {
                    patch.seen[size_t(i)] = 1;
                    break;
                }
            }
        }
        if (std::find(patch.seen.begin(), patch.seen.end(), 0) == patch.seen.end()) return;
        bytes_ += patch.px.size();
        patches_.push_back(std::move(patch));
    }
    // After the tracker's finish(): what no frame showed clear, as it was seen.
    void restore(scroll::TrackerCanvas& canvas, const scroll::ScrollTracker& tracker, long long top, long long bottom, int height) const {
        int columns = 0, rows = 0;
        const auto pinned = tracker.pinnedMask(columns, rows);
        const auto& options = tracker.options();
        long long first = 0, last = 0;
        for (const Frame& f : frames_) first = std::min(first, f.pos), last = std::max(last, f.pos);
        // Under a header or a footer a frame shows that and not the page. The
        // image has the header of its topmost frame and the footer of its
        // bottommost one.
        const auto covered = [&](long long pos, const Patch& patch, long long y) {
            if (pos == (y < height / 2 ? first : last)) return false;
            const int r = int(y) / options.blockRows;
            const int from = std::max(0, patch.x / options.cellPx - 8), to = std::min(columns, (patch.x + patch.w) / options.cellPx + 8);
            for (int c = from; r < rows && c < to; ++c)
                if (pinned[size_t(r) * columns + c]) return true;
            return false;
        };
        for (const auto& patch : patches_)
            for (int i = 0; i < patch.h; ++i) {
                const long long row = patch.top + i;
                if (patch.seen[size_t(i)] || row < top || row >= bottom || covered(patch.pos, patch, row - patch.pos)) continue;
                const bool shown = std::any_of(frames_.begin(), frames_.end(), [&](const Frame& f) {
                    const long long y = row - f.pos;
                    return y >= 0 && y < height && clear(f, patch, y) && !covered(f.pos, patch, y);
                });
                if (!shown) canvas.writeSpan(row, patch.x, patch.x + patch.w, patch.row(i));
            }
    }

private:
    static constexpr size_t maxBytes = 64u << 20;
    struct Frame {
        long long pos;
        scroll::TrackerRect box;
        bool operator==(const Frame& o) const { return pos == o.pos && box.x == o.box.x && box.y == o.box.y && box.w == o.box.w && box.h == o.box.h; }
    };
    struct Patch {
        long long pos, top;  // of the frame, and of its first row
        int x, w, h;
        std::vector<uint8_t> px;    // as the frames showed it, BGRx
        std::vector<uint8_t> seen;  // per row: a frame showed it clear
        uint8_t* row(int i) { return px.data() + size_t(i) * size_t(w) * 4; }
        const uint8_t* row(int i) const { return px.data() + size_t(i) * size_t(w) * 4; }
    };
    static int roundUp(int v, int unit) { return (std::max(0, v) + unit - 1) / unit * unit; }
    // Rows no header or footer of a usual size covers.
    static bool middle(long long y, int height) { return y >= height / 4 && y < height - height / 4; }
    static bool clear(const Frame& f, const Patch& patch, long long y) {
        return f.box.empty() || f.box.x >= patch.x + patch.w || f.box.x + f.box.w <= patch.x || y < f.box.y || y >= f.box.y + f.box.h;
    }
    std::vector<Patch> patches_;
    std::vector<Frame> frames_;
    size_t bytes_ = 0;
};
}
