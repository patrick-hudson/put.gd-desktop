#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

namespace putgd::record {

// The compositor's millisecond clock wraps at 32 bits. A missing timestamp
// or one ahead of our clock cannot authorize a correction (#1559).
inline constexpr std::uint32_t putBackLateMs = 40;
enum class PointerCorrection { None, TooLate, Hand, Visit };
inline PointerCorrection pointerCorrection(std::uint64_t now, std::uint64_t stamp,
                                           std::uint64_t sent, bool afterArrival) {
    const auto age = std::uint32_t(now - stamp);
    const bool movedAfterHand = std::int32_t(sent - stamp) > 0;
    if (!stamp || age >= 1000 || (!movedAfterHand && !afterArrival)) return PointerCorrection::None;
    if (age > putBackLateMs) return PointerCorrection::TooLate;
    return movedAfterHand ? PointerCorrection::Hand : PointerCorrection::Visit;
}

// X11: a new run may begin without the hand ever having taken the pointer
// from the previous run. Ignore pre-run events only at the first placement.
class ScrollPointerRun {
    std::atomic<bool> pending_{true};
public:
    void resume() { pending_.store(true); }
    bool pending() const { return pending_.load(); }
    bool firstPlacement() { return pending_.exchange(false); }
};

// Logical coordinates relative to the capture. Allow for the 26 x 34
// painted arrow starting two pixels above and left of its tip, and a
// two-pixel margin around the picture, both at rest and on Done.
inline bool paintedPointerClear(double x, double y, int width, int height) {
    return std::isfinite(x) && std::isfinite(y) &&
           (x + 24 <= -2 || y + 32 <= -2 || x - 2 >= width + 2.0 || y - 2 >= height + 2.0);
}

// Where a painted pointer with its hot spot at x, y may be drawn. More room
// than the arrow above needs: a text cursor's hot spot is in its middle.
struct PaintedPointerBox { double left, top, right, bottom; };
inline PaintedPointerBox paintedPointerBox(double x, double y) { return {x - 20, y - 24, x + 28, y + 36}; }

// Where a person's pointer was, asked beside the frames, so that no frame waits
// for the answer (#2831). An answer has no time of its own: it held somewhere
// between the question and the reply.
class ScrollPointerTrail {
    struct Place { std::int64_t asked, told; double x, y; };
    std::array<Place, 32> places_{};
    std::size_t next_ = 0, count_ = 0;
    const Place& back(std::size_t i) const { return places_[(next_ + places_.size() - 1 - i) % places_.size()]; }

public:
    // A frame may show the desktop as it was this much earlier.
    static constexpr std::int64_t drawnEarlierMs = 40;
    // Without an answer this close before a frame, the pointer may be anywhere.
    static constexpr std::int64_t staleMs = 32;
    // Answers further apart than this do not belong to one movement.
    static constexpr std::int64_t apartMs = 100;
    // How far a pointer may get before an answer tells that it began to move, or turned.
    static constexpr double room = 24;

    void told(std::int64_t asked, std::int64_t told, double x, double y) {
        if (!std::isfinite(x) || !std::isfinite(y)) return;
        places_[next_] = {asked, told, x, y};
        next_ = (next_ + 1) % places_.size();
        if (count_ < places_.size()) ++count_;
    }

    // The box that holds the painted pointer in a frame taken at `ms`, wherever
    // it was meanwhile. Nothing: no answer from around then.
    std::optional<PaintedPointerBox> around(std::int64_t ms) const {
        if (!count_ || back(0).told < ms - staleMs) return {};
        std::optional<PaintedPointerBox> box;
        const auto add = [&box](double x, double y) {
            const auto one = paintedPointerBox(x, y);
            if (!box) box = one;
            else *box = {std::min(box->left, one.left), std::min(box->top, one.top), std::max(box->right, one.right), std::max(box->bottom, one.bottom)};
        };
        for (std::size_t i = 0; i < count_; ++i) {
            const Place& place = back(i);
            if (box && back(i - 1).asked - place.told > apartMs) break;
            // Later than the frame, but for the first answer after it.
            if (i + 1 < count_ && back(i + 1).asked >= ms) continue;
            add(place.x, place.y);
            if (place.told <= ms - drawnEarlierMs) break;
        }
        // The frame is newer than the last answer: the pointer may have gone on
        // as it went between the last two.
        if (const Place& last = back(0); last.asked < ms && count_ > 1 && last.asked - back(1).told <= apartMs) {
            const Place& before = back(1);
            // One of the two may have taken long: the longer time is the safe one.
            const auto took = std::max<std::int64_t>({1, last.asked - before.asked, last.told - before.told});
            const double on = std::min(4.0, double(ms - last.asked) / double(took));
            add(last.x + (last.x - before.x) * on, last.y + (last.y - before.y) * on);
        }
        *box = {box->left - room, box->top - room, box->right + room, box->bottom + room};
        return box;
    }
};

// Hyprland cursorpos has no event timestamp. Only compare a sample taken
// entirely between two completed placements in the same auto-scroll run.
enum class PointerCheck { Pending, Clear, Moved, Unavailable };
struct ScrollPointerSample {
    std::uint64_t sequence;
    double x, y;
    PointerCheck check(std::uint64_t current, double cursorX, double cursorY, double tolerance) const {
        if (sequence != current || !std::isfinite(cursorX) || !std::isfinite(cursorY)) return PointerCheck::Unavailable;
        return std::hypot(cursorX - x, cursorY - y) > tolerance ? PointerCheck::Moved : PointerCheck::Clear;
    }
    bool taken(std::uint64_t current, double cursorX, double cursorY, double tolerance) const {
        return check(current, cursorX, cursorY, tolerance) == PointerCheck::Moved;
    }
};

// The watch surface is new when a run of auto-scroll begins, and the desktop
// tells it where the pointer is. On a busy desktop that report comes after the
// run's first motion has been sent, with the place the pointer had before it
// (#2826). Until the pointer has been seen at its rest, one place on the watch
// is therefore nobody's hand; a hand goes on from there.
class ScrollWatchTakeover {
    struct Place { double x, y; };
    std::optional<Place> first_;
public:
    void begin() { first_.reset(); }
    bool taken(bool arrived, double x, double y, double tolerance) {
        if (arrived) return true;
        if (!first_) first_ = Place{x, y};
        return std::hypot(x - first_->x, y - first_->y) > tolerance;
    }
};

// GNOME Shell timestamps observations before they travel through the resident
// to the helper. Match only the target in effect then, even if the worker has
// already returned to rest or started another visit (#2635).
class ScrollPointerHistory {
    struct Motion { std::uint64_t ms; double x, y; };
    // Several visits (approach, wheel point, rest). Older reports fail closed.
    std::array<Motion, 16> motions_{};
    std::size_t next_ = 0, count_ = 0;

public:
    void sent(std::uint64_t ms, double x, double y) {
        motions_[next_] = {ms, x, y};
        next_ = (next_ + 1) % motions_.size();
        if (count_ < motions_.size()) ++count_;
    }

    bool matches(std::uint64_t stamp, double x, double y, double tolerance) const {
        for (std::size_t i = 0; i < count_; ++i) {
            const auto& motion = motions_[(next_ + motions_.size() - 1 - i) % motions_.size()];
            if (motion.ms <= stamp)
                return std::hypot(x - motion.x, y - motion.y) <= tolerance;
        }
        return false;
    }
};

// KWin's Shake Cursor effect magnifies the pointer once its motion bounding-box
// diagonal reaches 100 logical px and repeated reversals exceed sensitivity,
// compositing a separate overlay item even when the screencast hides the cursor
// (#2717). When a wheel point lies farther than kKwinShortHopMaxPx from the
// outside rest (e.g. fallback to parkPoint after a non-scrolling sidebar, or
// barInside), Plasma Wayland rests on the already-mapped transparent watch
// surface just beside the active wheel point so every visit stays well below
// 100 logical px while the target window still receives wl_pointer.leave.
inline constexpr double kKwinShortHopMaxPx = 84.0;
inline constexpr int kWatchRestClearancePx = 8;

struct WatchPoint { double x = 0, y = 0; };
struct WatchRect { int x = 0, y = 0, w = 0, h = 0; };

inline std::optional<WatchPoint> chooseWatchRest(WatchPoint hole, WatchPoint initialRest,
                                                 WatchRect screen,
                                                 const std::vector<WatchRect>& cutouts,
                                                 double maxShortHop = kKwinShortHopMaxPx,
                                                 int clearance = kWatchRestClearancePx) {
    if (!std::isfinite(hole.x) || !std::isfinite(hole.y) ||
        !std::isfinite(initialRest.x) || !std::isfinite(initialRest.y))
        return std::nullopt;
    if (std::hypot(hole.x - initialRest.x, hole.y - initialRest.y) <= maxShortHop)
        return std::nullopt;
    if (screen.w <= 2 * clearance || screen.h <= 2 * clearance)
        return std::nullopt;
    const auto clear = [&](double px, double py) {
        if (px < screen.x + clearance || px >= screen.x + screen.w - clearance ||
            py < screen.y + clearance || py >= screen.y + screen.h - clearance)
            return false;
        for (const auto& c : cutouts) {
            if (c.w <= 0 || c.h <= 0) continue;
            if (px >= c.x - clearance && px < c.x + c.w + clearance &&
                py >= c.y - clearance && py < c.y + c.h + clearance)
                return false;
        }
        return true;
    };
    static constexpr std::array<WatchPoint, 12> offsets{{
        {-24, 0}, {24, 0}, {0, -24}, {0, 24},
        {-20, -20}, {20, -20}, {-20, 20}, {20, 20},
        {-36, 0}, {36, 0}, {0, -36}, {0, 36},
    }};
    for (const auto& d : offsets) {
        const WatchPoint candidate{hole.x + d.x, hole.y + d.y};
        if (clear(candidate.x, candidate.y)) return candidate;
    }
    return std::nullopt;
}

} // namespace putgd::record
