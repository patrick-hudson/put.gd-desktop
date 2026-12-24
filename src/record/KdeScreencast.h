#pragma once
#include "core/Error.h"
#include <QJsonObject>
#include <QObject>
#include <QRect>
#include <QSize>
#include <QString>
#include <functional>
#include <memory>

namespace putgd::record {
// KWin's own screencast protocol (zkde_screencast_unstable_v1): a PipeWire
// stream for an output, a logical region or one window (by KWin's window UUID),
// with no compositor dialog. The client is an independent Wayland connection,
// like the KDE output tracker.
class KdeScreencast final : public QObject {
    Q_OBJECT
public:
    // `scale` is populated for window streams from the hosting output's inferred
    // wl_output/xdg_output scale (0.0 when unavailable, #3525).
    // `usesOutputStream` is true when KWin's `stream_output` request was used
    // rather than `stream_region` or `stream_window` (#3745).
    struct Stream { quint32 node = 0; QRect logical; QString output; QSize streamSize; QRect crop; double scale = 0.0; bool usesOutputStream = false; };
    using Done = std::function<void(Error, Stream)>;
    explicit KdeScreencast(QObject* parent = nullptr);
    ~KdeScreencast() override;
    // Connects and lists outputs; fills {version, outputs:[{name, logical}]}. False without the global.
    bool available(QJsonObject& facts, QString* reason = nullptr);
    // Empty name: the first output. The logical rectangle must lie on the outputs.
    // Recordings embed the pointer in the frames; pointerHidden leaves it out.
    void streamOutput(const QString& name, Done, bool pointerHidden = false);
    // Streams a logical region. With outputScale the frames are the output's own
    // physical pixels (recordings #3455 and scrolling capture #1376/#2721),
    // aligned to avoid KWin resampling with any crop reported in Stream::crop:
    // from protocol version 5 a scale of 0.0 lets KWin take the highest scale in
    // the region; before that the inferred output scale is passed.
    void streamRegion(const QRect& logical, Done, bool pointerHidden = false, bool outputScale = false);
    // The window's frame size follows it: KWin renegotiates the stream on a resize.
    // `logical` is the window's frame rectangle when the stream was requested.
    void streamWindow(const QString& uuid, const QRect& logical, Done, bool pointerHidden = false);
    void close();
signals:
    // KWin ended a stream that was already running (a streamed window closed).
    void lost();
private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};
}
