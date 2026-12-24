#pragma once
#include <QString>
#include <functional>
#include <mutex>
#include <optional>

namespace putgd::record {
// Detects when a live screen recording stops receiving video buffers altogether
// while still running, without false alarms on a still desktop:
//   - PipeWire (keepalive-time=1000), wlr-capture (1 s resend) and X11
//     (ximagesrc at fps) all deliver at least one buffer every ~1 s even on a
//     still, dimmed or locked screen.
//   - If zero buffers of any kind arrive for silenceStallNs (5 s) while
//     recording and neither paused nor reopening a window stream, the video
//     source has gone silent.
//   - If buffers start arriving again while still recording, the active stall
//     clears so the live control bar warning goes away while the session keeps
//     the original freeze time for review.
// Invokes its single callback with the Stall when silence begins and with
// std::nullopt if buffers resume, so a future restart hook can attach here.
class FrameStallWatch {
public:
    struct Stall {
        QString reason;  // "source_silent"
    };

    static constexpr qint64 silenceStallNs = 5'000'000'000LL;

    void setCallback(std::function<void(const std::optional<Stall>&)> callback) {
        std::lock_guard lock(mutex_);
        onChange_ = std::move(callback);
    }

    void reset(qint64 nowNs) {
        std::lock_guard lock(mutex_);
        started_ = true;
        paused_ = false;
        suspended_ = false;
        active_ = false;
        recoveredPending_ = false;
        everStalled_ = false;
        stall_ = {};
        lastArrivalNs_ = nowNs;
    }

    void stop() {
        std::lock_guard lock(mutex_);
        started_ = false;
        recoveredPending_ = false;
    }

    void setPaused(bool paused, qint64 nowNs) {
        std::lock_guard lock(mutex_);
        if (!started_ || paused_ == paused) return;
        paused_ = paused;
        if (!paused_) lastArrivalNs_ = nowNs;
    }

    // Pause stall checks while a window stream is reopening its PipeWire source.
    void setSuspended(bool suspended, qint64 nowNs) {
        std::lock_guard lock(mutex_);
        if (!started_ || suspended_ == suspended) return;
        suspended_ = suspended;
        if (!suspended_) lastArrivalNs_ = nowNs;
    }

    // Called on every buffer reaching the source pad (including 1 s keepalives).
    void noteBuffer(qint64 nowNs) {
        std::lock_guard lock(mutex_);
        if (!started_) return;
        lastArrivalNs_ = nowNs;
        if (active_) {
            active_ = false;
            recoveredPending_ = true;
        }
    }

    // Checked periodically from the pipeline's poll timer. Invokes the callback
    // outside the lock when transitioning into or out of a stall.
    bool poll(qint64 nowNs) {
        std::optional<Stall> event;
        bool fire = false;
        std::function<void(const std::optional<Stall>&)> callback;
        {
            std::lock_guard lock(mutex_);
            if (!started_) return false;
            if (recoveredPending_) {
                recoveredPending_ = false;
                fire = true;
                callback = onChange_;
            } else if (!paused_ && !suspended_ && !active_ && nowNs - lastArrivalNs_ >= silenceStallNs) {
                active_ = true;
                everStalled_ = true;
                stall_ = {QStringLiteral("source_silent")};
                event = stall_;
                fire = true;
                callback = onChange_;
            }
        }
        if (fire && callback) callback(event);
        return fire;
    }

    bool active() const {
        std::lock_guard lock(mutex_);
        return active_;
    }

    bool stalled() const {
        std::lock_guard lock(mutex_);
        return everStalled_;
    }

    Stall stall() const {
        std::lock_guard lock(mutex_);
        return stall_;
    }

private:
    mutable std::mutex mutex_;
    std::function<void(const std::optional<Stall>&)> onChange_;
    bool started_ = false;
    bool paused_ = false;
    bool suspended_ = false;
    bool active_ = false;
    bool recoveredPending_ = false;
    bool everStalled_ = false;
    Stall stall_;
    qint64 lastArrivalNs_ = 0;
};
}
