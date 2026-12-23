#pragma once
#include "core/ScrollTracker.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <utility>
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
        look(frame, pos, box);
        std::erase_if(patches_, [this](const Patch& patch) {
            if (!allDrawn(patch.top, patch.box)) return false;
            bytes_ -= patch.px.size();
            return true;
        });
        if (box.empty() || allDrawn(pos + box.y, box)) return;
        Patch patch{pos, pos + box.y, box, std::vector<uint8_t>(size_t(box.w) * box.h * 4), std::vector<uint8_t>(size_t(box.h) * size_t((box.w + cell_ - 1) / cell_), 0)};
        for (int i = 0; i < box.h; ++i) std::memcpy(patch.row(i), frame.row(box.y + i) + box.x * 4, size_t(box.w) * 4);
        bytes_ += patch.px.size();
        patches_.push_back(std::move(patch));
        // Over a side bar no row is ever drawn from under the pointer. The
        // image has that bar as its end frames show it: those between can go.
        while (patches_.size() > maxPatches || bytes_ > maxBytes) {
            const auto between = std::find_if(patches_.begin(), patches_.end(), [this](const Patch& each) { return each.pos != first_->pos && each.pos != last_->pos; });
            if (between == patches_.end()) break;
            bytes_ -= between->px.size();
            patches_.erase(between);
        }
    }
    // A frame that shows the page where it was. The tracker draws nothing from
    // it, so what the pointer uncovered is kept here.
    void still(const scroll::FrameView& frame, long long pos, const scroll::TrackerRect& box) {
        look(frame, pos, box);
        for (auto& patch : patches_) {
            if (patch.pos != pos) continue;
            for (int i = 0; i < patch.box.h; ++i) {
                const int y = patch.box.y + i;
                const bool beside = box.empty() || y < box.y || y >= box.y + box.h;
                for (int x = patch.box.x; x < patch.box.x + patch.box.w; x += cell_)
                    if (beside || x < box.x || x >= box.x + box.w) {
                        std::memcpy(patch.row(i) + (x - patch.box.x) * 4, frame.row(y) + x * 4, size_t(std::min(cell_, patch.box.x + patch.box.w - x)) * 4);
                        patch.clean[patch.cell(i, x, cell_)] = 1;
                    }
            }
        }
    }
    // What is written from here on is the tracker's finish.
    void finishing() { finishing_ = true; }
    // After it: the cells it could only draw in one colour, as they were seen.
    // Only those no frame showed clear: a plain cell may well be the page's.
    void restore(const scroll::ScrollTracker& tracker, long long top, long long bottom, int height) {
        if (!first_ || patches_.empty()) return;
        int columns = 0, rows = 0;
        const auto mask = tracker.pinnedMask(columns, rows);
        // What is beside a part that stays belongs to that part.
        std::vector<uint8_t> stays(size_t(columns) * rows, 0);
        for (int r = 0; r < rows; ++r)
            for (int c = 0; c < columns; ++c)
                if (mask[size_t(r) * columns + c])
                    std::fill(&stays[size_t(r) * columns + std::max(0, c - near)], &stays[size_t(r) * columns] + std::min(columns, c + near + 1), uint8_t(1));
        std::vector<uint8_t> bar(size_t(rows), 0);  // rows of a header or a footer, its empty middle too
        for (int r = 0; r < rows; ++r) bar[size_t(r)] = !rowMoves_[size_t(r)] && std::any_of(&mask[size_t(r) * columns], &mask[size_t(r) * columns] + columns, [](auto v) { return bool(v); });
        // A header, a footer or a side bar: its rows or its columns stand still.
        const auto pinned = [&](long long y, int c) {
            const auto r = size_t(y / block_);
            return y / block_ < rows && c < columns && stays[r * columns + c] && (!rowMoves_[r] || !moves_[size_t(c)]);
        };
        const auto inside = [](const scroll::TrackerRect& box, long long y, int x) { return y >= box.y && y < box.y + box.h && x >= box.x && x < box.x + box.w; };
        const bool moved = first_->pos != last_->pos;
        std::vector<uint8_t> line(size_t(width_) * 4);
        std::vector<const End*> others;
        // The end frames first: a header or a footer is in the image as they show it.
        for (const int turn : {0, 1, 2})
            for (auto patch = patches_.rbegin(); patch != patches_.rend(); ++patch) {
                if (turn != (patch->pos == first_->pos ? 0 : patch->pos == last_->pos ? 1 : 2)) continue;
                others.clear();
                for (const End& end : seen_)
                    if (patch->top + patch->box.h > end.pos && patch->top < end.pos + height) others.push_back(&end);
                for (int i = 0; i < patch->box.h; ++i) {
                    const long long row = patch->top + i;
                    const int y = patch->box.y + i;
                    if (row < top || row >= bottom || !image_.readRow(row, line.data())) continue;
                    for (int x = patch->box.x; x < patch->box.x + patch->box.w; x += cell_) {
                        const int c = x / cell_, w = std::min(cell_, patch->box.x + patch->box.w - x);
                        const uint8_t* now = &line[size_t(x) * 4];
                        // One colour from side to side: filled in, not seen.
                        if (drawn(row, c) || (w > 1 && std::memcmp(now, now + 4, size_t(w - 1) * 4) != 0)) continue;
                        const uint8_t* seen = patch->row(i) + (x - patch->box.x) * 4;
                        if (moved && pinned(y, c)) {
                            // In the image once: a footer from the last frame, the others from the first.
                            const bool footer = !rowMoves_[size_t(y / block_)] && y >= height / 2;
                            if (turn != (footer ? 1 : 0)) continue;
                            // It is the same in every frame, so any that shows it clear will do.
                            if (start_.size() == line.size() * size_t(height) && (!inside(seen_.front().box, y, x) || clear_[startCell(y, x)]))
                                seen = &start_[size_t(y) * line.size() + size_t(x) * 4];
                        } else if (!patch->clean[patch->cell(i, x, cell_)] && ((moved && (!moves_[size_t(c)] || !rowMoves_[size_t(y / block_)])) || std::any_of(others.begin(), others.end(), [&](const End* end) {
                                       const long long at = row - end->pos;
                                       return at >= 0 && at < height && !inside(end->box, at, x) && !(moved && (pinned(at, c) || (at / block_ < rows && bar[size_t(at / block_)])));
                                   }))) {
                            continue;
                        }
                        image_.writeSpan(row, x, x + w, seen);
                        mark(row, c);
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
        std::vector<uint8_t> px;     // BGRx
        std::vector<uint8_t> clean;  // per cell: shown clear since, by a frame of the same place
        size_t cell(int i, int x, int unit) const { return size_t(i) * size_t((box.w + unit - 1) / unit) + size_t((x - box.x) / unit); }
        uint8_t* row(int i) { return px.data() + size_t(i) * size_t(box.w) * 4; }
    };
    static bool equal(const scroll::TrackerRect& a, const scroll::TrackerRect& b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; }
    // Remembers where the frame was and what the pointer hid of it, and which rows and columns the page moves in.
    void look(const scroll::FrameView& frame, long long pos, const scroll::TrackerRect& box) {
        if (!seen_.empty() && seen_.back().pos == pos && equal(seen_.back().box, box)) return;
        const size_t stride = size_t(width_) * 4;
        if (seen_.empty()) {
            moves_.assign(size_t(cells_), 0);
            rowMoves_.assign(size_t(frame.height / block_ + 1), 0);
            start_.resize(stride * size_t(frame.height));
            for (int y = 0; y < frame.height; ++y) std::memcpy(&start_[size_t(y) * stride], frame.row(y), stride);
            seen_.push_back({pos, box});
            clear_.assign(size_t(box.h) * size_t((box.w + cell_ - 1) / cell_), 0);
            return;
        }
        seen_.push_back({pos, box});
        const auto& before = seen_.front();
        if (start_.size() != stride * size_t(frame.height)) return;
        const auto hidden = [](const scroll::TrackerRect& r, int y, int x) { return y >= r.y && y < r.y + r.h && x >= r.x && x < r.x + r.w; };
        const auto bytes = [&](int c) { return size_t(std::min(cell_, width_ - c * cell_)) * 4; };
        for (int y = before.box.y; y < before.box.y + before.box.h; ++y)
            for (int x = before.box.x; x < before.box.x + before.box.w; x += cell_) {
                uint8_t& clear = clear_[startCell(y, x)];
                if (clear || hidden(box, y, x)) continue;
                std::memcpy(&start_[size_t(y) * stride + size_t(x) * 4], frame.row(y) + x * 4, bytes(x / cell_));
                clear = 1;
            }
        if (pos == before.pos) return;
        // A header or a side bar never moves, so it is compared in every frame:
        // a whole stretch at once, and cell by cell only where that differs.
        const auto compare = [&](int y, int from, int to) {
            const uint8_t* now = frame.row(y);
            const uint8_t* start = &start_[size_t(y) * stride];
            const size_t at = size_t(from) * size_t(cell_) * 4;
            if (std::memcmp(now + at, start + at, std::min(stride, size_t(to) * size_t(cell_) * 4) - at) == 0) return;
            for (int c = from; c < to; ++c) {
                const int x = c * cell_;
                if (!hidden(before.box, y, x) && !hidden(box, y, x) && std::memcmp(now + x * 4, start + x * 4, bytes(c)) != 0) moves_[size_t(c)] = rowMoves_[size_t(y / block_)] = 1;
            }
        };
        std::vector<std::pair<int, int>> stands;  // columns that never moved yet
        for (int c = 0; c < cells_; ++c)
            if (!moves_[size_t(c)]) {
                if (!stands.empty() && stands.back().second == c) ++stands.back().second;
                else stands.emplace_back(c, c + 1);
            }
        for (int y = 0; y < frame.height; ++y) {
            if (!rowMoves_[size_t(y / block_)]) compare(y, 0, cells_);
            else
                for (const auto& [from, to] : stands) compare(y, from, to);
        }
    }
    // A cell of the place the pointer had in the first frame.
    size_t startCell(long long y, int x) const {
        const auto& box = seen_.front().box;
        return size_t(y - box.y) * size_t((box.w + cell_ - 1) / cell_) + size_t((x - box.x) / cell_);
    }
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
    std::vector<End> seen_;        // every frame that showed the page, but for repeats
    std::vector<uint8_t> start_;   // the first of them, BGRx, with what later ones showed where its pointer was
    std::vector<uint8_t> clear_;   // per cell of that place: shown since
    // Per column of cells, and per block of rows: it differs from the first frame somewhere.
    std::vector<uint8_t> moves_, rowMoves_;
};
}
