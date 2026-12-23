#include "PauseTimeline.h"
#include <algorithm>

namespace putgd::record {
void PauseTimeline::pause(std::int64_t running) {
    std::lock_guard lock(mutex_);
    if (open_ < 0) open_ = std::max<std::int64_t>(0, running);
}
void PauseTimeline::resume(std::int64_t running) {
    std::lock_guard lock(mutex_);
    if (open_ < 0) return;
    std::int64_t length = std::max<std::int64_t>(0, running - open_);
    if (fps_ > 0) {
        const std::int64_t frames = (length * fps_ + 500'000'000) / 1'000'000'000;
        length = frames * 1'000'000'000 / fps_;
    }
    closed_.emplace_back(open_, open_ + length);
    open_ = -1;
}
void PauseTimeline::reset() {
    std::lock_guard lock(mutex_);
    closed_.clear();
    open_ = lastFrame_ = -1;
}
bool PauseTimeline::paused() const {
    std::lock_guard lock(mutex_);
    return open_ >= 0;
}
std::optional<std::int64_t> PauseTimeline::map(std::int64_t pts, std::int64_t duration) const {
    std::lock_guard lock(mutex_);
    return mapLocked(pts, duration);
}
std::optional<std::int64_t> PauseTimeline::mapFrame(std::int64_t pts) {
    std::lock_guard lock(mutex_);
    const auto mapped = mapLocked(pts, 0);
    if (!mapped || (lastFrame_ >= 0 && fps_ > 0 && *mapped < lastFrame_ + 500'000'000 / fps_)) return std::nullopt;
    return lastFrame_ = *mapped;
}
std::optional<std::int64_t> PauseTimeline::mapLocked(std::int64_t pts, std::int64_t duration) const {
    const std::int64_t end = pts + std::max<std::int64_t>(0, duration);
    if (open_ >= 0 && std::max(end, pts + 1) > open_) return std::nullopt;
    std::int64_t shift = 0;
    for (const auto& [from, to] : closed_) {
        if (pts >= to) shift += to - from;
        else if (std::max(end, pts + 1) > from) return std::nullopt;
    }
    return pts - shift;
}
std::int64_t AudioClockGuard::apply(std::int64_t pts, std::int64_t duration, std::int64_t runningNow) {
    if (runningNow < 0) return pts - correction_;
    std::int64_t corrected = pts - correction_;
    if (correction_ && corrected < runningNow - kBehindNs) { correction_ = 0; corrected = pts; }
    if (corrected > runningNow + kFutureNs) {
        correction_ = pts - std::max<std::int64_t>(0, runningNow - std::max<std::int64_t>(0, duration));
        corrected = pts - correction_;
        ++corrections_;
    }
    return corrected;
}
std::int64_t PauseTimeline::pausedTotal() const {
    std::lock_guard lock(mutex_);
    std::int64_t total = 0;
    for (const auto& [from, to] : closed_) total += to - from;
    return total;
}
}
