#pragma once
#include <QString>
#include <QtGlobal>
#include <optional>
#include <vector>

struct AVFormatContext;
namespace putgd::record {
// Which frames a clip really has, from the times its packets carry: nothing is
// decoded. A clip has fewer than its frame rate says where the adaptive rate
// stepped down or a still screen was recorded, so "the frame beside this one"
// can't be counted on the grid (#3502). The clip stays open and the times of one
// keyframe's group (two seconds of a recording at full rate) are kept, so a held
// key reads the file once per group. For one thread.
class FrameTimes {
public:
    FrameTimes() = default;
    ~FrameTimes();
    FrameTimes(const FrameTimes&) = delete;
    FrameTimes& operator=(const FrameTimes&) = delete;
    // The clip time of the frame after (or before) the one the viewer shows for
    // timeUs, which is the first at or after it, or else the last. Empty when
    // there is none on that side. False when the clip can't be read.
    bool beside(const QString& clip, qint64 timeUs, bool after, std::optional<qint64>& frameUs);
    // Both times are the same one as the clip stores times (Matroska: whole milliseconds).
    bool same(qint64 aUs, qint64 bUs) const { return streamTime(aUs) == streamTime(bUs); }
private:
    bool open();
    void close();
    bool load(qint64 at);
    qint64 streamTime(qint64 us) const;
    AVFormatContext* format_ = nullptr;
    QString clip_;
    int stream_ = -1;
    qint64 origin_ = 0;
    // Stream times, ascending: from a keyframe up to and with the next one, or to the clip's end.
    std::vector<qint64> times_;
    bool toEnd_ = false;
};
}
