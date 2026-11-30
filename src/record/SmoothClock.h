#pragma once
#include <QtGlobal>
#include <algorithm>
#include <cmath>

namespace putgd::record {
// The recording bar's time (#2158). The pipeline's retained time is the truth, but it moves
// one frame at a time and is read only now and then, so the bar shows it carried forward by
// the wall clock since it last changed. The shown time never goes backwards: a new sample
// eases it toward the pipeline instead of jumping. Held (paused, stopping), only a sample
// that is further on moves it. Times are microseconds; nowUs is any monotonic clock.
class SmoothClock {
public:
    // How quickly the shown time closes the gap to the pipeline, and the gap that jumps.
    static constexpr qint64 easeUs = 250000;
    static constexpr qint64 snapUs = 1000000;
    // The wall clock carries a reading at most this far: a source that stops sending frames
    // stops the count instead of adding time the clip doesn't have. Static screens still send
    // frames (repeats or keepalives), at worst one a second at 1 fps.
    static constexpr qint64 stallUs = 2000000;

    // Recording: wall time moves it, from the first sample after this that has moved on.
    void run(qint64 nowUs) {
        if (running_) return;
        running_ = true;
        anchored_ = false;
        lastUs_ = nowUs;
    }
    // Paused or stopping: the time holds and follows only the pipeline.
    void hold(qint64 nowUs) {
        advance(nowUs);
        running_ = false;
    }
    // The pipeline's retained time, read at nowUs.
    void sample(qint64 retainedUs, qint64 nowUs) {
        advance(nowUs);
        if (!running_ || !anchored_) shown_ = std::max(shown_, retainedUs);
        if (retainedUs == sampleUs_) return;
        const bool moved = retainedUs > sampleUs_;
        sampleUs_ = retainedUs;
        sampleAtUs_ = nowUs;
        if (running_ && moved) anchored_ = true;
    }
    // The pipeline's final time: shown as it is.
    void finish(qint64 retainedUs) {
        running_ = false;
        anchored_ = false;
        shown_ = sampleUs_ = retainedUs;
    }
    qint64 shown(qint64 nowUs) {
        advance(nowUs);
        return shown_;
    }
    bool running() const { return running_; }

private:
    void advance(qint64 nowUs) {
        const qint64 dt = std::max<qint64>(0, nowUs - lastUs_);
        lastUs_ = std::max(lastUs_, nowUs);
        if (!running_ || !anchored_ || dt == 0) return;
        const bool stalled = nowUs - sampleAtUs_ >= stallUs;
        const qint64 target = sampleUs_ + std::min(nowUs - sampleAtUs_, stallUs);
        const qint64 free = shown_ + dt;
        qint64 next = free + qint64(double(target - free) * (1.0 - std::exp(-double(dt) / double(easeUs))));
        if (target - next > snapUs || (stalled && next > target)) next = target;
        shown_ = std::max(shown_, next);
    }
    bool running_ = false, anchored_ = false;
    qint64 shown_ = 0, sampleUs_ = 0, sampleAtUs_ = 0, lastUs_ = 0;
};
}
