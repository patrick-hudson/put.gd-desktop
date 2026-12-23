#pragma once
#include "core/ScrollTracker.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

namespace putgd::record {
// A person's scrolling where the desktop paints the pointer into the frames
// (#2831). The tracker keeps the place of the pointer out of the image and
// takes those cells from frames that show them clear. What no frame showed
// clear it draws in a plain colour, which hides more of the page than the
// pointer did. The tracker writes through this, so it is known which cells it
// had; the others are put back at the end as the frames showed them.
class ScrollPointerVeil final : public scroll::TrackerCanvas {
public:
    ScrollPointerVeil(scroll::TrackerCanvas& image, const scroll::TrackerOptions& options) : image_(image), cell_(options.cellPx), block_(options.blockRows) {}

    void writeSpan(long long row, int x0, int x1, const uint8_t* bgrx) override {
        image_.writeSpan(row, x0, x1, bgrx);
        if (finishing_ || words_ == 0) return;
        auto& side = drawn_[row < 0];
        const size_t at = size_t(row < 0 ? -1 - row : row) * words_;
        if (side.size() < at + words_) side.resize(at + words_, 0);
        const int to = x1 >= width_ ? cells_ : x1 / cell_;
        for (int c = (x0 + cell_ - 1) / cell_; c < to; ++c) side[at + size_t(c >> 6)] |= 1ull << (c & 63);
    }
    bool readRow(long long row, uint8_t* bgrx) const override { return image_.readRow(row, bgrx); }
    long long top() const override { return image_.top(); }
    long long bottom() const override { return image_.bottom(); }

    // Before the first frame goes to the tracker.
    void setWidth(int width) {
        width_ = width;
        cells_ = (width + cell_ - 1) / cell_;
        words_ = size_t(cells_ + 63) / 64;
    }
    // The place of the pointer, rounded out to the tracker's blocks as the
    // tracker rounds it. Empty: nothing to keep out.
    scroll::TrackerRect cover(scroll::TrackerRect box, int width, int height) const {
        const int x0 = std::max(0, box.x) / cell_ * cell_, y0 = std::max(0, box.y) / block_ * block_;
        const int x1 = std::min(width, roundUp(box.x + box.w, cell_)), y1 = std::min(height, roundUp(box.y + box.h, block_));
        // A pointer that crossed much of the picture between two frames leaves
        // too little to follow the page by, and rows covered from side to side
        // at an end are not the page's to the tracker.
        if (x1 <= x0 || y1 <= y0 || (x0 == 0 && x1 == width) || 4LL * (x1 - x0) * (y1 - y0) > (long long)width * height) return {};
        return {x0, y0, x1 - x0, y1 - y0};
    }
    // A frame the tracker drew from at page row `pos`, with `box` kept out of it.
    void placed(const scroll::FrameView& frame, long long pos, const scroll::TrackerRect& box) {
        if (!first_ || pos <= first_->pos) first_ = End{pos, box};
        if (!last_ || pos >= last_->pos) last_ = End{pos, box};
        const auto drawn = std::remove_if(patches_.begin(), patches_.end(), [this](const Patch& patch) { return allDrawn(patch.top, patch.box); });
        for (auto it = drawn; it != patches_.end(); ++it) bytes_ -= it->px.size();
        patches_.erase(drawn, patches_.end());
        if (box.empty() || allDrawn(pos + box.y, box)) return;
        Patch patch{pos, pos + box.y, box, std::vector<uint8_t>(size_t(box.w) * box.h * 4)};
        for (int i = 0; i < box.h; ++i) std::memcpy(patch.row(i), frame.row(box.y + i) + box.x * 4, size_t(box.w) * 4);
        bytes_ += patch.px.size();
        patches_.push_back(std::move(patch));
        // Over a side bar no row is ever drawn from under the pointer. The
        // image has that bar as its end frames show it: those between can go.
        while (patches_.size() > 2 && (patches_.size() > maxPatches || bytes_ > maxBytes)) {
            bytes_ -= patches_[1].px.size();
            patches_.erase(patches_.begin() + 1);
        }
    }
    // A frame that shows the page where it was. The tracker draws nothing from
    // it, so what the pointer uncovered is kept here.
    void still(const scroll::FrameView& frame, long long pos, const scroll::TrackerRect& box) {
        for (auto& patch : patches_) {
            if (patch.pos != pos) continue;
            for (int i = 0; i < patch.box.h; ++i) {
                const int y = patch.box.y + i;
                const bool beside = box.empty() || y < box.y || y >= box.y + box.h;
                for (int x = patch.box.x; x < patch.box.x + patch.box.w; x += cell_)
                    if (beside || x < box.x || x >= box.x + box.w)
                        std::memcpy(patch.row(i) + (x - patch.box.x) * 4, frame.row(y) + x * 4, size_t(std::min(cell_, patch.box.x + patch.box.w - x)) * 4);
            }
        }
    }
    // What is written from here on is the tracker's finish.
    void finishing() { finishing_ = true; }
    // After it: the cells it could only draw in one colour, as they were seen.
    void restore(const scroll::ScrollTracker& tracker, long long top, long long bottom, int height) {
        if (!first_ || patches_.empty()) return;
        int columns = 0, rows = 0;
        const auto pinned = tracker.pinnedMask(columns, rows);
        // Beside a pinned part it is that part the pointer lies on. The image has
        // such a part once, as the first and the last frame show it.
        const auto onPinned = [&](const Patch& patch, int y) {
            const int from = std::max(0, patch.box.x / cell_ - near), to = std::min(columns, (patch.box.x + patch.box.w) / cell_ + near);
            for (int c = from; y / block_ < rows && c < to; ++c)
                if (pinned[size_t(y / block_) * columns + c]) return true;
            return false;
        };
        const auto shows = [&](const End& end, long long row, int x, bool lower) {
            const long long y = row - end.pos;
            if (y < (lower ? height / 2 : 0) || y >= height) return false;
            return end.box.empty() || y < end.box.y || y >= end.box.y + end.box.h || x < end.box.x || x >= end.box.x + end.box.w;
        };
        std::vector<uint8_t> line(size_t(width_) * 4);
        // The end frames first: a header or a footer is in the image as they show it.
        for (const int turn : {0, 1, 2})
            for (auto patch = patches_.rbegin(); patch != patches_.rend(); ++patch) {
                if (turn != (patch->pos == first_->pos ? 0 : patch->pos == last_->pos ? 1 : 2)) continue;
                for (int i = 0; i < patch->box.h; ++i) {
                    const long long row = patch->top + i;
                    if (row < top || row >= bottom || (turn == 2 && onPinned(*patch, patch->box.y + i)) || !image_.readRow(row, line.data())) continue;
                    for (int x = patch->box.x; x < patch->box.x + patch->box.w; x += cell_) {
                        const int w = std::min(cell_, patch->box.x + patch->box.w - x);
                        const uint8_t* now = &line[size_t(x) * 4];
                        // One colour from side to side: filled in, not seen.
                        if (drawn(row, x / cell_) || shows(*first_, row, x, false) || shows(*last_, row, x, true) || std::memcmp(now, now + 4, size_t(w - 1) * 4) != 0) continue;
                        image_.writeSpan(row, x, x + w, patch->row(i) + (x - patch->box.x) * 4);
                        mark(row, x / cell_);
                    }
                }
            }
    }

private:
    static constexpr size_t maxPatches = 128, maxBytes = 64u << 20;
    static constexpr int near = 8;  // cells
    struct End { long long pos; scroll::TrackerRect box; };
    struct Patch {
        long long pos, top;  // of the frame, and of the box in the page
        scroll::TrackerRect box;
        std::vector<uint8_t> px;  // BGRx
        uint8_t* row(int i) { return px.data() + size_t(i) * size_t(box.w) * 4; }
    };
    static int roundUp(int v, int unit) { return (std::max(0, v) + unit - 1) / unit * unit; }
    bool drawn(long long row, int c) const {
        const auto& side = drawn_[row < 0];
        const size_t at = size_t(row < 0 ? -1 - row : row) * words_ + size_t(c >> 6);
        return at < side.size() && (side[at] >> (c & 63) & 1);
    }
    void mark(long long row, int c) {
        auto& side = drawn_[row < 0];
        const size_t at = size_t(row < 0 ? -1 - row : row) * words_;
        if (side.size() < at + words_) side.resize(at + words_, 0);
        side[at + size_t(c >> 6)] |= 1ull << (c & 63);
    }
    bool allDrawn(long long top, const scroll::TrackerRect& box) const {
        for (int i = 0; i < box.h; ++i)
            for (int x = box.x; x < box.x + box.w; x += cell_)
                if (!drawn(top + i, x / cell_)) return false;
        return true;
    }
    scroll::TrackerCanvas& image_;
    int cell_, block_, width_ = 0, cells_ = 0;
    size_t words_ = 0, bytes_ = 0;
    bool finishing_ = false;
    std::array<std::vector<uint64_t>, 2> drawn_;  // a bit per cell; rows from 0 down, and above it up
    std::optional<End> first_, last_;             // the topmost and the bottommost frame, as seen last
    std::vector<Patch> patches_;
};
}
