#pragma once

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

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

} // namespace putgd::record
