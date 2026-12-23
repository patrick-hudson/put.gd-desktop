#include "FrameTimes.h"
#include <QFile>
#include <algorithm>
#include <memory>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace putgd::record {
namespace {
constexpr AVRational microseconds{1, 1000000};
using PacketPtr = std::unique_ptr<AVPacket, decltype([](AVPacket* p) { av_packet_free(&p); })>;
}

FrameTimes::~FrameTimes() { close(); }
void FrameTimes::close() {
    if (format_) avformat_close_input(&format_);
    stream_ = -1;
    times_.clear();
    toEnd_ = false;
}
bool FrameTimes::open() {
    close();
    if (clip_.isEmpty() || avformat_open_input(&format_, QFile::encodeName(clip_).constData(), nullptr, nullptr) < 0) return false;
    if (avformat_find_stream_info(format_, nullptr) < 0 || (stream_ = av_find_best_stream(format_, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0)) < 0) { close(); return false; }
    for (unsigned i = 0; i < format_->nb_streams; ++i) if (int(i) != stream_) format_->streams[i]->discard = AVDISCARD_ALL;
    const auto start = format_->streams[stream_]->start_time;
    origin_ = start == AV_NOPTS_VALUE ? 0 : start;
    return true;
}
// As the viewer's decoder turns a time into the clip's own units.
qint64 FrameTimes::streamTime(qint64 us) const {
    return format_ ? origin_ + av_rescale_q(us, microseconds, format_->streams[stream_]->time_base) : us;
}
// The group of frames around a stream time: every frame from the keyframe at or
// before it (or the clip's first frame) to the first keyframe after it.
bool FrameTimes::load(qint64 at) {
    const auto begins = [this, at](qint64 first) { return first <= at || first <= origin_; };
    if (!times_.empty() && begins(times_.front()) && (at < times_.back() || toEnd_)) return true;
    PacketPtr packet(av_packet_alloc());
    if (!packet) return false;
    // A seek can land after the time asked for (a first Matroska cluster without
    // a cue): then the clip is read from its start, as the decoders do.
    for (const bool sought : {true, false}) {
        if (sought ? av_seek_frame(format_, stream_, at, AVSEEK_FLAG_BACKWARD) < 0 : !open()) continue;
        times_.clear();
        toEnd_ = false;
        while (true) {
            const int rc = av_read_frame(format_, packet.get());
            if (rc == AVERROR_EOF) { toEnd_ = true; break; }
            if (rc < 0) return times_.clear(), false;
            const bool ours = packet->stream_index == stream_ && packet->pts != AV_NOPTS_VALUE;
            const qint64 pts = packet->pts;
            const bool key = packet->flags & AV_PKT_FLAG_KEY;
            av_packet_unref(packet.get());
            if (!ours) continue;
            if (times_.empty() && sought && !begins(pts)) break;
            times_.push_back(pts);
            if (key && pts > at) break;
        }
        if (times_.empty()) continue;
        std::sort(times_.begin(), times_.end());
        return true;
    }
    return false;
}
bool FrameTimes::beside(const QString& clip, qint64 timeUs, bool after, std::optional<qint64>& frameUs) {
    frameUs.reset();
    if (clip != clip_ || !format_) { clip_ = clip; if (!open()) return false; }
    const qint64 at = streamTime(std::max<qint64>(0, timeUs));
    if (!load(at)) return false;
    auto it = std::lower_bound(times_.begin(), times_.end(), at);
    const qint64 shown = it == times_.end() ? times_.back() : *it;
    // The next frame can be in the group after this one, and the one before in the group before.
    if (!load(after ? shown : shown - 1)) return false;
    if (after) {
        it = std::upper_bound(times_.begin(), times_.end(), shown);
        if (it == times_.end()) return true;
    } else {
        it = std::lower_bound(times_.begin(), times_.end(), shown);
        if (it == times_.begin()) return true;
        --it;
    }
    frameUs = av_rescale_q(*it - origin_, format_->streams[stream_]->time_base, microseconds);
    return true;
}
}
