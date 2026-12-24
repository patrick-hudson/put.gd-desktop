#include "core/KeptSpans.h"
#include "editor/EditDocument.h"
#include "record/AvSync.h"
#include "record/ClipExporter.h"
#include <QBuffer>
#include <QFile>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QImageWriter>
#include <QJsonObject>
#include <QPainter>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <thread>
#include <utility>
#include <vector>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}
using namespace putgd::record;
using putgd::recording::KeptSpans;

// #1613: the cut clip. 6 s of 640x160 at 30 fps in GOPs of 15 frames (MPEG-4
// Part 2, which every FFmpeg encodes), with 48 kHz PCM starting 40 ms late. A
// bar moves 3 px per frame, so a frame's position in the clip can be read back
// from any export. Kept footage is grey; everything the edit leaves out (the
// trim and both cuts) is magenta, a colour nothing else has. White flashes with
// 1 kHz bursts sit on both sides of each cut, and one burst sits inside cut A.
namespace cutclip {
using putgd::Error;
constexpr int fps = 30, gop = 15, width = 640, height = 160, frames = 180, rate = 48000, audioDelayMs = 40;
constexpr qint64 durationUs = 6'000'000;
const QList<int> flashFrames{15, 33, 84, 111, 138, 162};  // 0.5, 1.1, 2.8, 3.7, 4.6, 5.4 s
constexpr int cutBurstFrame = 60;                          // 2.0 s, inside cut A
constexpr int flashLength = 3;                              // frames (100 ms)
const QRect spanningMask(0, 0, 64, 40), cutOnlyMask(576, 0, 64, 40);
constexpr qint64 spanningFrom = 1'000'000, spanningTo = 3'000'000;
// A frame's container time: Matroska counts milliseconds.
qint64 frameUs(int index) { return av_rescale_q(index, {1, fps}, {1, 1000}) * 1000; }
putgd::RecordingEdit edit() {
    putgd::RecordingEdit e;
    e.trimStart = 200'000;
    e.trimEnd = 5'800'000;
    // A starts between frames 42 and 43, so 43 (not a keyframe) is its first
    // frame; it ends on frame 78, mid-GOP after the keyframe at 75. B lies
    // inside one GOP and ends at 4.33 s, between frames 129 and 130.
    e.cuts = {{"a", 1'410'000, 2'600'000}, {"b", 4'120'000, 4'330'000}};
    putgd::RecordingMask spanning;
    spanning.kind = "solid"; spanning.rect = spanningMask; spanning.start = spanningFrom; spanning.end = spanningTo;
    putgd::RecordingMask inCut = spanning;
    inCut.rect = cutOnlyMask; inCut.start = 1'600'000; inCut.end = 2'400'000;
    e.masks = {spanning, inCut};
    return e;
}
bool flash(int index) { for (int f : flashFrames) if (index >= f && index < f + flashLength) return true; return false; }
Error write(const QString& path) {
    const KeptSpans kept(edit(), durationUs);
    AVFormatContext* out = nullptr;
    if (avformat_alloc_output_context2(&out, nullptr, "matroska", QFile::encodeName(path).constData()) < 0 || !out) return {"fixture", "no muxer", {}};
    struct Closer { AVFormatContext*& f; ~Closer() { if (f && !(f->oformat->flags & AVFMT_NOFILE)) avio_closep(&f->pb); avformat_free_context(f); } } closer{out};
    AVCodecContext *video = avcodec_alloc_context3(avcodec_find_encoder(AV_CODEC_ID_MPEG4)), *audio = avcodec_alloc_context3(avcodec_find_encoder(AV_CODEC_ID_PCM_S16LE));
    struct Contexts { AVCodecContext*& v; AVCodecContext*& a; ~Contexts() { avcodec_free_context(&v); avcodec_free_context(&a); } } contexts{video, audio};
    if (!video || !audio) return {"fixture", "no encoder", {}};
    video->width = width; video->height = height; video->time_base = {1, fps}; video->framerate = {fps, 1};
    video->pix_fmt = AV_PIX_FMT_YUV420P; video->gop_size = gop; video->max_b_frames = 0;
    video->flags |= AV_CODEC_FLAG_QSCALE; video->global_quality = FF_QP2LAMBDA * 3;
    av_opt_set_int(video->priv_data, "sc_threshold", 1000000000, 0);  // keyframes on the GOP grid only
    audio->sample_rate = rate; audio->sample_fmt = AV_SAMPLE_FMT_S16; audio->time_base = {1, rate};
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    av_channel_layout_copy(&audio->ch_layout, &stereo);
    AVStream* streams[2] = {avformat_new_stream(out, nullptr), avformat_new_stream(out, nullptr)};
    AVCodecContext* contextOf[2] = {video, audio};
    for (int i = 0; i < 2; ++i) {
        if (out->oformat->flags & AVFMT_GLOBALHEADER) contextOf[i]->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if (!streams[i] || avcodec_open2(contextOf[i], contextOf[i]->codec, nullptr) < 0 || avcodec_parameters_from_context(streams[i]->codecpar, contextOf[i]) < 0) return {"fixture", "cannot open an encoder", {}};
        streams[i]->time_base = contextOf[i]->time_base;
    }
    if (avio_open(&out->pb, QFile::encodeName(path).constData(), AVIO_FLAG_WRITE) < 0 || avformat_write_header(out, nullptr) < 0) return {"fixture", "cannot write", {}};
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    struct Frames { AVPacket*& p; AVFrame*& f; ~Frames() { av_packet_free(&p); av_frame_free(&f); } } owned{packet, frame};
    auto encode = [&](int stream, AVFrame* input) -> Error {
        if (avcodec_send_frame(contextOf[stream], input) < 0) return {"fixture", "encoder refused a frame", {}};
        while (avcodec_receive_packet(contextOf[stream], packet) == 0) {
            av_packet_rescale_ts(packet, contextOf[stream]->time_base, streams[stream]->time_base);
            packet->stream_index = stream;
            if (av_interleaved_write_frame(out, packet) < 0) return {"fixture", "cannot write a packet", {}};
        }
        return {};
    };
    QList<qint64> bursts;
    for (int f : flashFrames) bursts << frameUs(f) * rate / 1'000'000;
    bursts << frameUs(cutBurstFrame) * rate / 1'000'000;
    qint64 samples = qint64(audioDelayMs) * rate / 1000;
    for (int index = 0; index < frames; ++index) {
        const bool white = flash(index), left = !kept.kept(frameUs(index));
        av_frame_unref(frame);
        frame->format = AV_PIX_FMT_YUV420P; frame->width = width; frame->height = height;
        if (av_frame_get_buffer(frame, 0) < 0) return {"fixture", "cannot allocate a frame", {}};
        const int barX = 8 + 3 * index;
        for (int y = 0; y < height; ++y) {
            auto* row = frame->data[0] + qint64(y) * frame->linesize[0];
            std::fill_n(row, width, uint8_t(white ? 235 : 100));
            std::fill_n(row + barX, 8, uint8_t(white ? 60 : 200));
        }
        for (int plane = 1; plane < 3; ++plane) for (int y = 0; y < height / 2; ++y) std::fill_n(frame->data[plane] + qint64(y) * frame->linesize[plane], width / 2, uint8_t(left ? 255 : 128));
        frame->pts = index;
        if (auto e = encode(0, frame)) return e;
        const qint64 until = qint64(index + 1) * rate / fps;
        while (samples < until) {
            const int count = int(std::min<qint64>(1024, until - samples));
            av_frame_unref(frame);
            frame->format = AV_SAMPLE_FMT_S16; frame->sample_rate = rate; frame->nb_samples = count;
            av_channel_layout_copy(&frame->ch_layout, &stereo);
            if (av_frame_get_buffer(frame, 0) < 0) return {"fixture", "cannot allocate audio", {}};
            auto* pcm = reinterpret_cast<int16_t*>(frame->data[0]);
            for (int i = 0; i < count; ++i) {
                const qint64 n = samples + i;
                bool burst = false;
                for (qint64 b : bursts) burst = burst || (n >= b && n < b + rate / 10);
                pcm[2 * i] = pcm[2 * i + 1] = int16_t(burst ? std::lround(8000.0 * std::sin(2.0 * M_PI * 1000.0 * double(n) / rate)) : 0);
            }
            frame->pts = samples;
            samples += count;
            if (auto e = encode(1, frame)) return e;
        }
    }
    if (auto e = encode(0, nullptr)) return e;
    if (auto e = encode(1, nullptr)) return e;
    if (av_write_trailer(out) < 0) return {"fixture", "cannot finish", {}};
    return {};
}
// What an export holds: per video frame its time, the clip frame the bar says
// it shows, and the luminance and colour inside the cover.
struct Decoded {
    struct Frame { qint64 us = 0, durationUs = 0; int source = -1; bool spanningCovered = false; double coveredY = 0, coveredV = 0; };
    QList<Frame> frames;
    int audioFrameSize = 1024;
    qint64 audioEndUs = 0;  // where the decoded audio ends, in output time (0 without audio)
    // The first channel, sample n at output time n / rate: each decoded audio
    // frame is placed at its own timestamp, so a hole or a shift shows as one.
    std::vector<float> audio;
};
// Reads one decoded picture (any format, the export's size) into result.frames.
QString measure(const AVFrame* f, qint64 us, qint64 durationUs, Decoded& result, SwsContext*& scaler, AVFrame* yuv) {
    scaler = sws_getCachedContext(scaler, f->width, f->height, AVPixelFormat(f->format), width, height, AV_PIX_FMT_YUV444P, SWS_POINT, nullptr, nullptr, nullptr);
    av_frame_unref(yuv);
    yuv->format = AV_PIX_FMT_YUV444P; yuv->width = width; yuv->height = height;
    if (!scaler || av_frame_get_buffer(yuv, 0) < 0) return "cannot convert a frame";
    sws_scale(scaler, f->data, f->linesize, 0, f->height, yuv->data, yuv->linesize);
    auto mean = [&](int plane, const QRect& r) {
        double sum = 0;
        for (int y = r.top(); y <= r.bottom(); ++y) for (int x = r.left(); x <= r.right(); ++x) sum += yuv->data[plane][qint64(y) * yuv->linesize[plane] + x];
        return sum / double(r.width() * r.height());
    };
    Decoded::Frame out;
    out.us = us;
    out.durationUs = durationUs;
    // The bar is the 8 columns that differ most from the frame's background.
    std::vector<double> columns(width);
    for (int x = 0; x < width; ++x) { double sum = 0; for (int y = 100; y < 150; ++y) sum += yuv->data[0][qint64(y) * yuv->linesize[0] + x]; columns[size_t(x)] = sum / 50; }
    std::vector<double> sorted = columns;
    std::nth_element(sorted.begin(), sorted.begin() + width / 2, sorted.end());
    const double background = sorted[size_t(width / 2)];
    double best = -1;
    int bestX = 0;
    for (int x = 0; x + 8 <= width; ++x) { double d = 0; for (int i = 0; i < 8; ++i) d += std::abs(columns[size_t(x + i)] - background); if (d > best) { best = d; bestX = x; } }
    out.source = int(std::lround((bestX - 8) / 3.0));
    out.coveredY = mean(0, spanningMask.adjusted(10, 10, -10, -10));
    out.coveredV = mean(2, spanningMask.adjusted(10, 10, -10, -10));
    out.spanningCovered = mean(0, spanningMask.adjusted(4, 4, -4, -4)) < 50;
    result.frames.append(out);
    return {};
}
// #1635: an animated WebP, frame by frame. FFmpeg's webp decoder (6.1 to 7.1,
// as Debian and Ubuntu ship it) reads still images only: it skips the ANIM and
// ANMF chunks and fails every packet. So each ANMF frame is rewrapped as a
// still WebP, decoded on its own, and composited onto the canvas as libwebp's
// demuxer does (offset, alpha blending unless the frame says not to, disposal
// to transparent). Each frame lasts its ANMF duration, so pictures libwebp's
// encoder merged come back as one long frame.
QString analyseAnimatedWebp(const QByteArray& file, Decoded& result) {
    auto u24 = [&](qsizetype at) { return int(uchar(file[at])) | int(uchar(file[at + 1])) << 8 | int(uchar(file[at + 2])) << 16; };
    auto u32 = [&](qsizetype at) { return quint32(u24(at)) | quint32(uchar(file[at + 3])) << 24; };
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_WEBP);
    if (!codec) return "cannot set up a decoder";
    auto chunk = [](const char* fourcc, const QByteArray& payload) {
        QByteArray out(fourcc, 4);
        const quint32 size = quint32(payload.size());
        for (int i = 0; i < 4; ++i) out += char((size >> (8 * i)) & 0xff);
        out += payload;
        if (payload.size() % 2) out += '\0';
        return out;
    };
    int canvasW = 0, canvasH = 0;
    std::vector<uint8_t> canvas;  // RGBA
    AVFrame* rgba = av_frame_alloc();
    AVFrame* yuv = av_frame_alloc();
    AVPacket* packet = av_packet_alloc();
    AVFrame* decoded = av_frame_alloc();
    SwsContext* scaler = nullptr;
    SwsContext* toRgba = nullptr;
    struct Owned { AVFrame*& a; AVFrame*& b; AVFrame*& c; AVPacket*& p; SwsContext*& s; SwsContext*& t; ~Owned() { av_frame_free(&a); av_frame_free(&b); av_frame_free(&c); av_packet_free(&p); sws_freeContext(s); sws_freeContext(t); } } owned{rgba, yuv, decoded, packet, scaler, toRgba};
    qint64 us = 0;
    for (qsizetype at = 12; at + 8 <= file.size();) {
        const QByteArray fourcc = file.mid(at, 4);
        const qsizetype size = qsizetype(u32(at + 4)), body = at + 8;
        if (body + size > file.size()) return "truncated WebP chunk";
        at = body + size + (size % 2);
        if (fourcc == "VP8X") { canvasW = u24(body + 4) + 1; canvasH = u24(body + 7) + 1; canvas.assign(size_t(canvasW) * size_t(canvasH) * 4, 0); continue; }
        if (fourcc != "ANMF") continue;
        if (canvas.empty() || size < 16) return "ANMF frame before the canvas";
        const int x0 = 2 * u24(body), y0 = 2 * u24(body + 3), w = u24(body + 6) + 1, h = u24(body + 9) + 1, durationMs = u24(body + 12);
        const uchar flags = uchar(file[body + 15]);
        const bool blend = !(flags & 2), dispose = flags & 1;
        // The frame's own chunks (ALPH, VP8 or VP8L) as a still image.
        QByteArray frameChunks = file.mid(body + 16, size - 16), still;
        if (frameChunks.startsWith("ALPH")) {
            QByteArray vp8x(10, '\0');
            vp8x[0] = 0x10;  // alpha
            for (int i = 0; i < 3; ++i) { vp8x[4 + i] = char(((w - 1) >> (8 * i)) & 0xff); vp8x[7 + i] = char(((h - 1) >> (8 * i)) & 0xff); }
            still = chunk("VP8X", vp8x) + frameChunks;
        } else still = frameChunks;
        QByteArray riff = "RIFF";
        const quint32 riffSize = quint32(still.size() + 4);
        for (int i = 0; i < 4; ++i) riff += char((riffSize >> (8 * i)) & 0xff);
        riff += "WEBP" + still;
        AVCodecContext* decoder = avcodec_alloc_context3(codec);
        struct Ctx { AVCodecContext*& d; ~Ctx() { avcodec_free_context(&d); } } ctx{decoder};
        if (!decoder || avcodec_open2(decoder, codec, nullptr) < 0) return "cannot open a decoder";
        av_packet_unref(packet);
        if (av_new_packet(packet, int(riff.size())) < 0) return "cannot allocate a packet";
        std::memcpy(packet->data, riff.constData(), size_t(riff.size()));
        if (avcodec_send_packet(decoder, packet) < 0 || avcodec_receive_frame(decoder, decoded) < 0) return QStringLiteral("cannot decode WebP frame %1").arg(result.frames.size());
        if (decoded->width != w || decoded->height != h) return "WebP frame size mismatch";
        av_frame_unref(rgba);
        rgba->format = AV_PIX_FMT_RGBA; rgba->width = w; rgba->height = h;
        toRgba = sws_getCachedContext(toRgba, w, h, AVPixelFormat(decoded->format), w, h, AV_PIX_FMT_RGBA, SWS_POINT, nullptr, nullptr, nullptr);
        if (!toRgba || av_frame_get_buffer(rgba, 0) < 0) return "cannot convert a WebP frame";
        sws_scale(toRgba, decoded->data, decoded->linesize, 0, h, rgba->data, rgba->linesize);
        av_frame_unref(decoded);
        for (int y = 0; y < h && y0 + y < canvasH; ++y) for (int x = 0; x < w && x0 + x < canvasW; ++x) {
            const uint8_t* src = rgba->data[0] + qint64(y) * rgba->linesize[0] + 4 * x;
            uint8_t* dst = canvas.data() + (size_t(y0 + y) * size_t(canvasW) + size_t(x0 + x)) * 4;
            if (!blend || src[3] == 255) { std::copy_n(src, 4, dst); continue; }
            const double a = src[3] / 255.0, b = dst[3] / 255.0 * (1 - a), out = a + b;
            for (int c = 0; c < 3; ++c) dst[c] = uint8_t(out > 0 ? std::lround((src[c] * a + dst[c] * b) / out) : 0);
            dst[3] = uint8_t(std::lround(out * 255));
        }
        // Hand the canvas over as an RGBA picture.
        av_frame_unref(rgba);
        rgba->format = AV_PIX_FMT_RGBA; rgba->width = canvasW; rgba->height = canvasH;
        if (av_frame_get_buffer(rgba, 0) < 0) return "cannot allocate the canvas";
        for (int y = 0; y < canvasH; ++y) std::memcpy(rgba->data[0] + qint64(y) * rgba->linesize[0], canvas.data() + size_t(y) * size_t(canvasW) * 4, size_t(canvasW) * 4);
        if (auto failure = measure(rgba, us, qint64(durationMs) * 1000, result, scaler, yuv); !failure.isEmpty()) return failure;
        us += qint64(durationMs) * 1000;
        if (dispose) for (int y = y0; y < std::min(canvasH, y0 + h); ++y) std::fill_n(canvas.data() + (size_t(y) * size_t(canvasW) + size_t(x0)) * 4, size_t(std::min(w, canvasW - x0)) * 4, uint8_t(0));
    }
    return result.frames.isEmpty() ? QStringLiteral("no WebP frame decoded") : QString();
}
QString analyse(const QString& path, Decoded& result) {
    {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly)) {
            const auto bytes = file.readAll();
            if (bytes.startsWith("RIFF") && bytes.mid(8, 4) == "WEBP" && bytes.mid(12, 4) == "VP8X" && bytes.contains("ANMF")) return analyseAnimatedWebp(bytes, result);
        }
    }
    AVFormatContext* format = nullptr;
    if (avformat_open_input(&format, QFile::encodeName(path).constData(), nullptr, nullptr) < 0 || avformat_find_stream_info(format, nullptr) < 0) return "cannot open the export";
    struct Closer { AVFormatContext*& f; ~Closer() { avformat_close_input(&f); } } closer{format};
    const int videoIndex = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    const int audioIndex = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    AVCodecContext* decoders[2] = {};
    int indexes[2] = {videoIndex, audioIndex};
    struct Contexts { AVCodecContext** d; ~Contexts() { avcodec_free_context(&d[0]); avcodec_free_context(&d[1]); } } contexts{decoders};
    for (int i = 0; i < 2; ++i) {
        if (indexes[i] < 0) continue;
        const AVCodec* codec = avcodec_find_decoder(format->streams[indexes[i]]->codecpar->codec_id);
        decoders[i] = codec ? avcodec_alloc_context3(codec) : nullptr;
        if (!decoders[i] || avcodec_parameters_to_context(decoders[i], format->streams[indexes[i]]->codecpar) < 0) return "cannot set up a decoder";
        decoders[i]->pkt_timebase = format->streams[indexes[i]]->time_base;
        if (avcodec_open2(decoders[i], codec, nullptr) < 0) return "cannot open a decoder";
    }
    if (audioIndex >= 0 && format->streams[audioIndex]->codecpar->frame_size > 0) result.audioFrameSize = format->streams[audioIndex]->codecpar->frame_size;
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    AVFrame* yuv = av_frame_alloc();
    struct Frames { AVPacket*& p; AVFrame*& f; AVFrame*& y; ~Frames() { av_packet_free(&p); av_frame_free(&f); av_frame_free(&y); } } owned{packet, frame, yuv};
    SwsContext* scaler = nullptr;
    std::vector<float>& mono = result.audio;
    auto takeVideo = [&](AVFrame* f) -> QString {
        const auto timeBase = format->streams[videoIndex]->time_base;
        return measure(f, av_rescale_q(f->best_effort_timestamp, timeBase, {1, 1000000}), f->duration > 0 ? av_rescale_q(f->duration, timeBase, {1, 1000000}) : 0, result, scaler, yuv);
    };
    auto takeAudio = [&](AVFrame* f) {
        const qint64 at = av_rescale_q(f->best_effort_timestamp, format->streams[audioIndex]->time_base, {1, rate});
        const bool planar = av_sample_fmt_is_planar(AVSampleFormat(f->format));
        if (at + f->nb_samples > qint64(mono.size())) mono.resize(size_t(at + f->nb_samples), 0.0f);
        for (int i = 0; i < f->nb_samples; ++i) {
            float v = 0;
            if (f->format == AV_SAMPLE_FMT_FLTP || f->format == AV_SAMPLE_FMT_FLT) v = planar ? reinterpret_cast<const float*>(f->extended_data[0])[i] : reinterpret_cast<const float*>(f->data[0])[i * f->ch_layout.nb_channels];
            else if (f->format == AV_SAMPLE_FMT_S16P || f->format == AV_SAMPLE_FMT_S16) v = (planar ? reinterpret_cast<const int16_t*>(f->extended_data[0])[i] : reinterpret_cast<const int16_t*>(f->data[0])[i * f->ch_layout.nb_channels]) / 32768.0f;
            if (at + i >= 0) mono[size_t(at + i)] = v;
        }
    };
    QString failure;
    auto receive = [&](int i) {
        while (failure.isEmpty() && avcodec_receive_frame(decoders[i], frame) >= 0) {
            if (i == 0) failure = takeVideo(frame); else takeAudio(frame);
            av_frame_unref(frame);
        }
    };
    while (failure.isEmpty() && av_read_frame(format, packet) >= 0) {
        for (int i = 0; i < 2; ++i) if (decoders[i] && packet->stream_index == indexes[i] && avcodec_send_packet(decoders[i], packet) >= 0) receive(i);
        av_packet_unref(packet);
    }
    for (int i = 0; i < 2; ++i) if (decoders[i] && avcodec_send_packet(decoders[i], nullptr) >= 0) receive(i);
    sws_freeContext(scaler);
    // A decoder that rejects every packet must not pass as an empty export.
    if (failure.isEmpty() && videoIndex >= 0 && result.frames.isEmpty()) failure = "no video frame decoded";
    result.audioEndUs = qint64(mono.size()) * 1'000'000 / rate;
    return failure;
}
// The amplitude of a tone of `hz` in the 10 ms of audio centred on output time
// us (Hann-windowed, so a neighbouring tone or a fade barely leaks into it).
double toneAt(const std::vector<float>& audio, qint64 us, double hz) {
    constexpr int length = rate / 100;
    const qint64 from = us * rate / 1'000'000 - length / 2;
    double re = 0, im = 0, weight = 0;
    for (int i = 0; i < length; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * M_PI * i / (length - 1));
        const qint64 n = from + i;
        const double v = n >= 0 && n < qint64(audio.size()) ? audio[size_t(n)] : 0.0;
        re += w * v * std::cos(2.0 * M_PI * hz * double(n) / rate);
        im += w * v * std::sin(2.0 * M_PI * hz * double(n) / rate);
        weight += w;
    }
    return 2.0 * std::hypot(re, im) / weight;
}
// The RMS of the audio over [fromUs, toUs).
double rmsOver(const std::vector<float>& audio, qint64 fromUs, qint64 toUs) {
    double energy = 0;
    qint64 count = 0;
    for (qint64 n = fromUs * rate / 1'000'000; n < toUs * rate / 1'000'000; ++n, ++count) if (n >= 0 && n < qint64(audio.size())) energy += double(audio[size_t(n)]) * audio[size_t(n)];
    return count ? std::sqrt(energy / double(count)) : 0.0;
}
}

// #1613: a clip with a real frame gap, as a stepped-down or static capture
// leaves one. 640x160 MPEG-4 Part 2 in GOPs of 15 frames on a millisecond time
// base: frames 0..47 at 30 fps, frame 47 (1.567 s) then held a second with no
// frame, and frames from 48 on at 30 fps again from 2.6 s; 48 kHz PCM runs
// throughout. The bar names the frame, as in the cut clip. Flashes with bursts
// on frames 6, 51 and 60, and one more burst inside the gap (2.2 s), over the
// still frame 47.
namespace gapclip {
using putgd::Error;
using cutclip::width, cutclip::height, cutclip::rate;
constexpr int fps = 30, gop = 15, frames = 108, held = 47;
constexpr qint64 resumeMs = 2600, gapBurstMs = 2200, durationUs = 4'600'000;
const QList<int> flashFrames{6, 51, 60};  // 0.2, 2.7, 3.0 s
constexpr int flashLength = 3;
qint64 frameMs(int index) { return index <= held ? av_rescale(index, 1000, fps) : resumeMs + av_rescale(index - held - 1, 1000, fps); }
qint64 frameUs(int index) { return frameMs(index) * 1000; }
QList<qint64> burstsUs() { QList<qint64> out{gapBurstMs * 1000}; for (int f : flashFrames) out << frameUs(f); std::sort(out.begin(), out.end()); return out; }
bool flash(int index) { for (int f : flashFrames) if (index >= f && index < f + flashLength) return true; return false; }
Error write(const QString& path) {
    AVFormatContext* out = nullptr;
    if (avformat_alloc_output_context2(&out, nullptr, "matroska", QFile::encodeName(path).constData()) < 0 || !out) return {"fixture", "no muxer", {}};
    struct Closer { AVFormatContext*& f; ~Closer() { if (f && !(f->oformat->flags & AVFMT_NOFILE)) avio_closep(&f->pb); avformat_free_context(f); } } closer{out};
    AVCodecContext *video = avcodec_alloc_context3(avcodec_find_encoder(AV_CODEC_ID_MPEG4)), *audio = avcodec_alloc_context3(avcodec_find_encoder(AV_CODEC_ID_PCM_S16LE));
    struct Contexts { AVCodecContext*& v; AVCodecContext*& a; ~Contexts() { avcodec_free_context(&v); avcodec_free_context(&a); } } contexts{video, audio};
    if (!video || !audio) return {"fixture", "no encoder", {}};
    video->width = width; video->height = height; video->time_base = {1, 1000}; video->framerate = {fps, 1};
    video->pix_fmt = AV_PIX_FMT_YUV420P; video->gop_size = gop; video->max_b_frames = 0;
    video->flags |= AV_CODEC_FLAG_QSCALE; video->global_quality = FF_QP2LAMBDA * 3;
    av_opt_set_int(video->priv_data, "sc_threshold", 1000000000, 0);
    audio->sample_rate = rate; audio->sample_fmt = AV_SAMPLE_FMT_S16; audio->time_base = {1, rate};
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    av_channel_layout_copy(&audio->ch_layout, &stereo);
    AVStream* streams[2] = {avformat_new_stream(out, nullptr), avformat_new_stream(out, nullptr)};
    AVCodecContext* contextOf[2] = {video, audio};
    for (int i = 0; i < 2; ++i) {
        if (out->oformat->flags & AVFMT_GLOBALHEADER) contextOf[i]->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if (!streams[i] || avcodec_open2(contextOf[i], contextOf[i]->codec, nullptr) < 0 || avcodec_parameters_from_context(streams[i]->codecpar, contextOf[i]) < 0) return {"fixture", "cannot open an encoder", {}};
        streams[i]->time_base = contextOf[i]->time_base;
    }
    if (avio_open(&out->pb, QFile::encodeName(path).constData(), AVIO_FLAG_WRITE) < 0 || avformat_write_header(out, nullptr) < 0) return {"fixture", "cannot write", {}};
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    struct Frames { AVPacket*& p; AVFrame*& f; ~Frames() { av_packet_free(&p); av_frame_free(&f); } } owned{packet, frame};
    auto encode = [&](int stream, AVFrame* input) -> Error {
        if (avcodec_send_frame(contextOf[stream], input) < 0) return {"fixture", "encoder refused a frame", {}};
        while (avcodec_receive_packet(contextOf[stream], packet) == 0) {
            av_packet_rescale_ts(packet, contextOf[stream]->time_base, streams[stream]->time_base);
            packet->stream_index = stream;
            if (av_interleaved_write_frame(out, packet) < 0) return {"fixture", "cannot write a packet", {}};
        }
        return {};
    };
    QList<qint64> bursts;
    for (qint64 us : burstsUs()) bursts << us * rate / 1'000'000;
    qint64 samples = 0;
    for (int index = 0; index < frames; ++index) {
        const bool white = flash(index);
        av_frame_unref(frame);
        frame->format = AV_PIX_FMT_YUV420P; frame->width = width; frame->height = height;
        if (av_frame_get_buffer(frame, 0) < 0) return {"fixture", "cannot allocate a frame", {}};
        const int barX = 8 + 3 * index;
        for (int y = 0; y < height; ++y) {
            auto* row = frame->data[0] + qint64(y) * frame->linesize[0];
            std::fill_n(row, width, uint8_t(white ? 235 : 100));
            std::fill_n(row + barX, 8, uint8_t(white ? 60 : 200));
        }
        for (int plane = 1; plane < 3; ++plane) for (int y = 0; y < height / 2; ++y) std::fill_n(frame->data[plane] + qint64(y) * frame->linesize[plane], width / 2, uint8_t(128));
        frame->pts = frameMs(index);
        if (auto e = encode(0, frame)) return e;
        // Audio up to the next frame's time, so the file interleaves across the gap too.
        const qint64 until = (index + 1 < frames ? frameUs(index + 1) : durationUs) * rate / 1'000'000;
        while (samples < until) {
            const int count = int(std::min<qint64>(1024, until - samples));
            av_frame_unref(frame);
            frame->format = AV_SAMPLE_FMT_S16; frame->sample_rate = rate; frame->nb_samples = count;
            av_channel_layout_copy(&frame->ch_layout, &stereo);
            if (av_frame_get_buffer(frame, 0) < 0) return {"fixture", "cannot allocate audio", {}};
            auto* pcm = reinterpret_cast<int16_t*>(frame->data[0]);
            for (int i = 0; i < count; ++i) {
                const qint64 n = samples + i;
                bool burst = false;
                for (qint64 b : bursts) burst = burst || (n >= b && n < b + rate / 10);
                pcm[2 * i] = pcm[2 * i + 1] = int16_t(burst ? std::lround(8000.0 * std::sin(2.0 * M_PI * 1000.0 * double(n) / rate)) : 0);
            }
            frame->pts = samples;
            samples += count;
            if (auto e = encode(1, frame)) return e;
        }
    }
    if (auto e = encode(0, nullptr)) return e;
    if (auto e = encode(1, nullptr)) return e;
    if (av_write_trailer(out) < 0) return {"fixture", "cannot finish", {}};
    return {};
}
}

// #1635: a plain clip on Matroska's millisecond clock: `frames` frames at
// `fps`, frame k at round(k * 1000 / fps) ms, the bar naming the frame as in
// the cut clip. With a signal, 48 kHz PCM of signal(source µs) in [-1, 1]
// throughout, except that no samples are written over [holeFromUs, holeToUs)
// (a hole in the audio timestamps, as a pause can leave). With timesMs, frame
// k is at timesMs[k] instead (a variable-rate capture). The bar names the
// frame modulo 200 (the frame width allows 210).
namespace plainclip {
using putgd::Error;
using cutclip::width, cutclip::height, cutclip::rate;
qint64 frameUs(int fps, int index) { return av_rescale(index, 1000, fps) * 1000; }
// The review's time of frame k: edges snap to round(k / fps) µs.
qint64 gridUs(int fps, int index) { return qRound64(index * 1e6 / fps); }
// muxer and videoRate pick another container and video clock (AVI at 1/30 s:
// a time base coarser than Matroska's millisecond).
Error write(const QString& path, int fps, int frames, const std::function<double(qint64)>& signal = {}, qint64 holeFromUs = 0, qint64 holeToUs = 0, const QList<qint64>& timesMs = {}, const char* muxer = "matroska", int videoRate = 1000) {
    AVFormatContext* out = nullptr;
    if (avformat_alloc_output_context2(&out, nullptr, muxer, QFile::encodeName(path).constData()) < 0 || !out) return {"fixture", "no muxer", {}};
    struct Closer { AVFormatContext*& f; ~Closer() { if (f && !(f->oformat->flags & AVFMT_NOFILE)) avio_closep(&f->pb); avformat_free_context(f); } } closer{out};
    AVCodecContext *video = avcodec_alloc_context3(avcodec_find_encoder(AV_CODEC_ID_MPEG4)), *audio = signal ? avcodec_alloc_context3(avcodec_find_encoder(AV_CODEC_ID_PCM_S16LE)) : nullptr;
    struct Contexts { AVCodecContext*& v; AVCodecContext*& a; ~Contexts() { avcodec_free_context(&v); avcodec_free_context(&a); } } contexts{video, audio};
    if (!video || (signal && !audio)) return {"fixture", "no encoder", {}};
    video->width = width; video->height = height; video->time_base = {1, videoRate}; video->framerate = {fps, 1};
    video->pix_fmt = AV_PIX_FMT_YUV420P; video->gop_size = 15; video->max_b_frames = 0;
    video->flags |= AV_CODEC_FLAG_QSCALE; video->global_quality = FF_QP2LAMBDA * 3;
    av_opt_set_int(video->priv_data, "sc_threshold", 1000000000, 0);
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    if (audio) { audio->sample_rate = rate; audio->sample_fmt = AV_SAMPLE_FMT_S16; audio->time_base = {1, rate}; av_channel_layout_copy(&audio->ch_layout, &stereo); }
    const int streamCount = audio ? 2 : 1;
    AVStream* streams[2] = {};
    AVCodecContext* contextOf[2] = {video, audio};
    for (int i = 0; i < streamCount; ++i) {
        streams[i] = avformat_new_stream(out, nullptr);
        if (out->oformat->flags & AVFMT_GLOBALHEADER) contextOf[i]->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if (!streams[i] || avcodec_open2(contextOf[i], contextOf[i]->codec, nullptr) < 0 || avcodec_parameters_from_context(streams[i]->codecpar, contextOf[i]) < 0) return {"fixture", "cannot open an encoder", {}};
        streams[i]->time_base = contextOf[i]->time_base;
    }
    if (avio_open(&out->pb, QFile::encodeName(path).constData(), AVIO_FLAG_WRITE) < 0 || avformat_write_header(out, nullptr) < 0) return {"fixture", "cannot write", {}};
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    struct Frames { AVPacket*& p; AVFrame*& f; ~Frames() { av_packet_free(&p); av_frame_free(&f); } } owned{packet, frame};
    auto encode = [&](int stream, AVFrame* input) -> Error {
        if (avcodec_send_frame(contextOf[stream], input) < 0) return {"fixture", "encoder refused a frame", {}};
        while (avcodec_receive_packet(contextOf[stream], packet) == 0) {
            av_packet_rescale_ts(packet, contextOf[stream]->time_base, streams[stream]->time_base);
            packet->stream_index = stream;
            if (av_interleaved_write_frame(out, packet) < 0) return {"fixture", "cannot write a packet", {}};
        }
        return {};
    };
    const qint64 holeFrom = holeFromUs * rate / 1'000'000, holeTo = holeToUs * rate / 1'000'000;
    qint64 samples = 0;
    for (int index = 0; index < frames; ++index) {
        av_frame_unref(frame);
        frame->format = AV_PIX_FMT_YUV420P; frame->width = width; frame->height = height;
        if (av_frame_get_buffer(frame, 0) < 0) return {"fixture", "cannot allocate a frame", {}};
        for (int y = 0; y < height; ++y) {
            auto* row = frame->data[0] + qint64(y) * frame->linesize[0];
            std::fill_n(row, width, uint8_t(100));
            std::fill_n(row + 8 + 3 * (index % 200), 8, uint8_t(200));
        }
        for (int plane = 1; plane < 3; ++plane) for (int y = 0; y < height / 2; ++y) std::fill_n(frame->data[plane] + qint64(y) * frame->linesize[plane], width / 2, uint8_t(128));
        auto timeUs = [&](int k) { return timesMs.isEmpty() ? frameUs(fps, k) : k < timesMs.size() ? timesMs[k] * 1000 : timesMs.last() * 1000 + 1'000'000 / fps; };
        frame->pts = av_rescale(timeUs(index), videoRate, 1'000'000);
        if (auto e = encode(0, frame)) return e;
        if (!audio) continue;
        const qint64 until = timeUs(index + 1) * rate / 1'000'000;
        while (samples < until) {
            if (samples >= holeFrom && samples < holeTo) { samples = std::min(holeTo, until); continue; }
            const int count = int(std::min<qint64>({1024, until - samples, samples < holeFrom ? holeFrom - samples : 1024}));
            av_frame_unref(frame);
            frame->format = AV_SAMPLE_FMT_S16; frame->sample_rate = rate; frame->nb_samples = count;
            av_channel_layout_copy(&frame->ch_layout, &stereo);
            if (av_frame_get_buffer(frame, 0) < 0) return {"fixture", "cannot allocate audio", {}};
            auto* pcm = reinterpret_cast<int16_t*>(frame->data[0]);
            for (int i = 0; i < count; ++i) pcm[2 * i] = pcm[2 * i + 1] = int16_t(std::lround(32767.0 * std::clamp(signal((samples + i) * 1'000'000 / rate), -1.0, 1.0)));
            frame->pts = samples;
            samples += count;
            if (auto e = encode(1, frame)) return e;
        }
    }
    for (int i = 0; i < streamCount; ++i) if (auto e = encode(i, nullptr)) return e;
    if (av_write_trailer(out) < 0) return {"fixture", "cannot finish", {}};
    return {};
}
}

class ExportAvSync : public QObject {
    Q_OBJECT
    QTemporaryDir dir_;
    QString cut_, frameGap_;
    static double median(const QString& path) {
        QJsonObject sync;
        const auto error = measureAvSync(path, sync);
        if (error) qWarning() << error.code << error.message;
        return error ? NAN : sync["medianMs"].toDouble();
    }
private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        const auto clip = dir_.filePath("working.mkv");
        QVERIFY(!writeAvMarker(clip, 4, 110));
        // The marker itself is in sync in container time, with audio starting 110 ms in.
        QVERIFY(std::abs(median(clip)) <= 1.0);
        // The same with 60 ms of audio missing at 0.5 s, before three of the bursts.
        const auto gapped = dir_.filePath("gapped.mkv");
        QVERIFY(!writeAvMarker(gapped, 4, 110, 500, 60));
        QVERIFY(std::abs(median(gapped)) <= 1.0);
        cut_ = dir_.filePath("cut.mkv");
        const auto written = cutclip::write(cut_);
        QVERIFY2(!written, qPrintable(written.message));
        frameGap_ = dir_.filePath("frame-gap.mkv");
        const auto writtenGap = gapclip::write(frameGap_);
        QVERIFY2(!writtenGap, qPrintable(writtenGap.message));
    }
    void playbackDrawingEdgesOnHeldPictures() {
        FrameSequence frames;
        QVERIFY(!frames.open(frameGap_, 0));
        const QRect box(0, 0, 64, 40);
        putgd::RecordingEdit edit;
        edit.masks = {{"at-pts", "solid", box, 33000, 33333},
                      {"at-grid", "solid", box, 66667, 70000},
                      {"in-gap", "solid", box, 1700000, 2300000},
                      {"single", "highlighter", box, 33333, 66667},
                      {"held", "highlighter", box, 1800000, 2200000}};
        for (auto& mask : edit.masks) if (mask.annotation()) mask.mark.color = "#ff0000";
        QMap<qint64, qint64> sources;
        QMap<qint64, QColor> colors;
        frames.playSpan(FrameOverlays(edit), gapclip::fps, 0, 2600000, gapclip::width, {gapclip::width, gapclip::height},
                        [](qint64) { return true; }, [&](const QImage& image, qint64 actual, qint64 shown) {
            sources.insert(shown, actual);
            colors.insert(shown, image.pixelColor(box.center()));
            return true;
        });
        QCOMPARE(sources.value(33333), 33000);
        QCOMPARE(colors.value(33333), QColor(100, 0, 0));
        QCOMPARE(colors.value(66667), QColor(Qt::black));
        QCOMPARE(colors.value(1700000), QColor(Qt::black));
        QCOMPARE(sources.value(1800000), gapclip::frameUs(gapclip::held));
        QCOMPARE(sources.value(2200000), gapclip::frameUs(gapclip::held));
        QCOMPARE(colors.value(1800000), QColor(100, 0, 0));
        QCOMPARE(colors.value(2200000), QColor(Qt::black));
        QVERIFY(!sources.contains(2600000));
    }
    void latePlaybackKeepsCurrentOverlayOnHeldPicture() {
        FrameSequence frames;
        QVERIFY(!frames.open(frameGap_, 0));
        const QRect box(0, 0, 64, 40);
        putgd::RecordingEdit edit;
        edit.masks = {{"privacy", "solid", box, 1600000, 2300000},
                      {"mark", "highlighter", box, 1800000, 2200000}};
        edit.masks.last().mark.color = "#ff0000";
        qint64 due = 0;
        QMap<qint64, QColor> colors;
        // Decoding the next picture takes the clock past each start by
        // more than the player's 40 ms allowance, but both effects still
        // have time left on screen before the next change.
        frames.playSpan(FrameOverlays(edit), gapclip::fps, 0, 2600000, gapclip::width, {gapclip::width, gapclip::height},
                        [&](qint64 at) { return at + 40000 >= due; },
                        [&](const QImage& image, qint64 actual, qint64 shown) {
            if (actual == gapclip::frameUs(gapclip::held)) {
                colors.insert(shown, image.pixelColor(box.center()));
                if (shown == 1566667) due = 1700000;
                if (shown == 1600000) due = 1900000;
            }
            return true;
        });
        QVERIFY(colors.contains(1600000));
        QCOMPARE(colors.value(1600000), QColor(Qt::black));
        QCOMPARE(colors.value(1800000), QColor(100, 0, 0));
        QCOMPARE(colors.value(2200000), QColor(Qt::black));
    }
    void drawingEdgesAtFractionalTrimAndCut_data() {
        QTest::addColumn<bool>("animation");
        QTest::newRow("30 fps trim") << false;
        QTest::newRow("15 fps seam") << true;
    }
    void drawingEdgesAtFractionalTrimAndCut() {
        QFETCH(bool, animation);
        ExportRequest req;
        req.input = cut_;
        req.output = dir_.filePath("drawing-edges.mp4");
        req.durationUs = cutclip::durationUs;
        req.canvas = {cutclip::width, cutclip::height};
        req.edit.trimStart = 33333;
        req.edit.trimEnd = 1500000;
        // Exactly one output tick before the cut, despite its rounded
        // 33334 us span. The next two ticks are source frames 31 and 32.
        req.edit.cuts = {{"join", 66667, 1033333}};
        req.edit.masks.append({"privacy", "solid", cutclip::spanningMask, 0, cutclip::durationUs});
        putgd::RecordingMask mark{"red", "highlighter", cutclip::spanningMask, 1033333, 1066667};
        int markedTick = 1;
        if (animation) {
            // An odd 31 source frames round down to 15 GIF frames. Tick
            // 15 is already post-cut even though only 1 s has elapsed.
            req.output = dir_.filePath("drawing-edges.gif");
            req.config.format = "gif";
            req.config.codec.clear();
            req.edit.trimStart = 0;
            req.edit.trimEnd = 3000000;
            req.edit.cuts = {{"join", 1033333, 2000000}};
            mark.start = 2000000;
            mark.end = 2066667;
            markedTick = 15;
        }
        mark.mark.color = "#ff0000";
        req.edit.masks.append(mark);
        ExportResult result;
        std::atomic_bool cancelled{false};
        const auto error = putgd::record::exportClip(req, result, cancelled);
        if (error.code == "recording_unsupported") QSKIP(qPrintable(error.message));
        QVERIFY2(!error, qPrintable(error.message));
        cutclip::Decoded decoded;
        const auto failure = cutclip::analyse(req.output, decoded);
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QVERIFY(decoded.frames.size() > markedTick + 1);
        for (qsizetype i = 0; i < decoded.frames.size(); ++i)
            QCOMPARE(decoded.frames[i].coveredV > 155, i == markedTick);
    }
    void annotationsAfterPrivacy_data() {
        QTest::addColumn<QString>("format");
        for (const char* fmt : {"mp4", "webm", "gif", "webp"}) QTest::newRow(fmt) << QString::fromLatin1(fmt);
    }
    void annotationsAfterPrivacy() {
        QFETCH(QString, format);
        ExportRequest req;
        req.input = cut_;
        req.output = dir_.filePath("annotations." + format);
        req.durationUs = cutclip::durationUs;
        req.canvas = {cutclip::width, cutclip::height};
        req.config.format = format;
        req.config.codec = format == "mp4" ? "h264" : format == "webm" ? "vp9" : "";
        req.config.maxEdge = 320;
        req.edit.trimStart = 500000;
        req.edit.trimEnd = 3500000;
        req.edit.cuts = {{"join", 1500000, 2500000}};
        for (const auto& kind : putgd::recording::annotationKinds()) {
            putgd::RecordingMask mark;
            mark.kind = kind;
            mark.start = 1000000;
            mark.end = 3000000;
            mark.mark.color = "#ff0000";
            mark.mark.text = "Demo";
            mark.mark.size = kind == "text" ? 24 : 6;
            mark.mark.number = 1;
            mark.rect = kind == "highlighter" ? cutclip::spanningMask : QRect(150, 45, 42, 42);
            if (mark.twoPoint() || kind == "pen") mark.mark.points = {mark.rect.bottomLeft(), mark.rect.topRight()};
            req.edit.masks.append(mark);
        }
        // Even when added last, the solid must erase the source *before*
        // the translucent red. Reversing them would leave black throughout.
        req.edit.masks.append({"privacy", "solid", cutclip::spanningMask, 0, cutclip::durationUs});
        ExportResult result;
        std::atomic_bool cancelled{false};
        const auto error = putgd::record::exportClip(req, result, cancelled);
        if (error.code == "recording_unsupported") QSKIP(qPrintable(error.message));
        QVERIFY2(!error, qPrintable(error.message));
        cutclip::Decoded decoded;
        const auto failure = cutclip::analyse(req.output, decoded);
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QVERIFY(decoded.frames.size() > 20);
        int marked = 0, black = 0;
        for (const auto& frame : decoded.frames) {
            const auto t = frame.us - decoded.frames.first().us;
            QVERIFY2(frame.coveredY < 55, "source pixels survived redaction");
            if (t >= 550000 && t < 1450000) {
                QVERIFY2(frame.coveredV > 155, "missing translucent red over the scrubbed area");
                ++marked;
            } else if (t < 450000 || t > 1550000) {
                QVERIFY(frame.coveredV < 140);
                ++black;
            }
        }
        QVERIFY(marked > 5 && black > 5);
    }
    // #1635: a cover applies to an output frame while it is active at that
    // frame's output time (mapped back through the kept spans) or at the source
    // time of the picture the frame shows. Three ways a frame gap broke that: a
    // cover wholly inside the gap met no frame, so the still picture played
    // uncovered under it; a cover inside a cut over the frame a later span opens
    // on (held across the seam) was dropped with the cut; and a cover ending in
    // the gap uncovered the still picture it had covered. A frame is covered
    // for its whole display interval: one whose interval overlaps the cover is
    // covered even when the cover starts after the frame's tick, since the
    // file presents it a little late (a 15 fps GIF shows its second frame at
    // 70 ms, not 66.7 ms).
    void coversFollowTheShownPicture_data() {
        QTest::addColumn<QString>("format");
        QTest::addColumn<qint64>("trimStart");
        QTest::addColumn<qint64>("trimEnd");
        QTest::addColumn<qint64>("cutStart");
        QTest::addColumn<qint64>("cutEnd");
        QTest::addColumn<qint64>("coverFrom");
        QTest::addColumn<qint64>("coverTo");
        for (const QString format : {"mp4", "gif"}) {
            // Frame 47 (1.567 s) is on screen until 2.6 s.
            QTest::newRow(qPrintable("cover inside a gap, " + format)) << format << qint64(0) << qint64(4'000'000) << qint64(-1) << qint64(-1) << qint64(1'800'000) << qint64(2'200'000);
            // The cut holds frame 47; the span from 2.0 s opens on it.
            QTest::newRow(qPrintable("cover in a cut on the held frame, " + format)) << format << qint64(0) << qint64(4'000'000) << qint64(1'000'000) << qint64(2'000'000) << qint64(1'500'000) << qint64(1'600'000);
            QTest::newRow(qPrintable("cover ending in a gap, " + format)) << format << qint64(0) << qint64(4'000'000) << qint64(-1) << qint64(-1) << qint64(1'000'000) << qint64(2'000'000);
            // The output opens at 1.6 s on frame 47, held; the cover runs 68-80 ms
            // into it, inside the first GIF frame as the file shows it (0-70 ms).
            QTest::newRow(qPrintable("cover between two ticks, " + format)) << format << qint64(1'600'000) << qint64(4'000'000) << qint64(-1) << qint64(-1) << qint64(1'668'000) << qint64(1'680'000);
            // E18: frame 47 is stored at 1567 ms for 1566.667 ms, 0.1 ms past this
            // cover's end: within the container's half-millisecond, so covered.
            QTest::newRow(qPrintable("cover ending just before a stored frame time, " + format)) << format << qint64(0) << qint64(4'000'000) << qint64(1'000'000) << qint64(2'000'000) << qint64(1'500'000) << qint64(1'566'900);
            // A cover is drawn on every picture whose display, from its own time to
            // the next frame's, overlaps it. Frame 1 is stored at 33 ms, grid frame
            // 1 at 33.333 ms: a cover ending on that grid edge still covers it.
            QTest::newRow(qPrintable("cover ending on the grid edge of an early stored frame, " + format)) << format << qint64(0) << qint64(4'000'000) << qint64(-1) << qint64(-1) << qint64(0) << qint64(33'333);
            // A cover in a cut, ending (and starting) inside frame 47's display
            // (1.567-2.6 s): frame 47 is shown on both sides of the cut, covered.
            // W4: as in the cut below, only the display rule reaches the cover: it
            // lies after the trim end (1.8 s), inside the display of frame 47,
            // which the output shows to its end.
            QTest::newRow(qPrintable("cover after the trim end inside the last picture's display, " + format)) << format << qint64(0) << qint64(1'800'000) << qint64(-1) << qint64(-1) << qint64(1'900'000) << qint64(2'000'000);
            QTest::newRow(qPrintable("cover ending inside a frame's display, in a cut, " + format)) << format << qint64(0) << qint64(4'000'000) << qint64(1'800'000) << qint64(2'400'000) << qint64(1'900'000) << qint64(2'000'000);
        }
    }
    void coversFollowTheShownPicture() {
        QFETCH(QString, format);
        QFETCH(qint64, trimStart);
        QFETCH(qint64, trimEnd);
        QFETCH(qint64, cutStart);
        QFETCH(qint64, cutEnd);
        QFETCH(qint64, coverFrom);
        QFETCH(qint64, coverTo);
        using namespace gapclip;
        putgd::RecordingEdit edit;
        edit.trimStart = trimStart;
        edit.trimEnd = trimEnd;
        if (cutStart >= 0) edit.cuts = {{"cut", cutStart, cutEnd}};
        putgd::RecordingMask mask;
        mask.kind = "solid"; mask.rect = cutclip::spanningMask; mask.start = coverFrom; mask.end = coverTo;
        edit.masks = {mask};
        const KeptSpans kept(edit, durationUs);
        ExportRequest request;
        request.input = frameGap_;
        request.output = dir_.filePath(QStringLiteral("cover-%1-%2-%3-%4-%5.%6").arg(trimStart).arg(trimEnd).arg(cutStart).arg(coverFrom).arg(coverTo).arg(format));
        request.durationUs = durationUs;
        request.canvas = {width, height};
        request.edit = edit;
        request.config.format = format;
        request.config.codec = format == "mp4" ? "h264" : "";
        request.config.audio.system = false;
        ExportResult result;
        std::atomic_bool cancelled{false};
        const auto error = putgd::record::exportClip(request, result, cancelled);
        if (error.code == "recording_unsupported") QSKIP(qPrintable(format + " export unavailable in this FFmpeg: " + error.message));
        QVERIFY2(!error, qPrintable(error.code + ": " + error.message));
        cutclip::Decoded decoded;
        const auto failure = cutclip::analyse(request.output, decoded);
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        const int outputFps = format == "gif" ? 15 : fps;
        const qint64 step = 1'000'000 / outputFps;
        // #1635 E19: the frames as the file presents them (a GIF in
        // centiseconds), not snapped back to the ideal grid.
        const auto& shown = decoded.frames;
        QVERIFY(shown.size() > 10);
        const putgd::recording::Span cover{coverFrom, coverTo};
        auto distance = [&](qint64 t) { return t < cover.start ? cover.start - t : t >= cover.end ? t - cover.end + 1 : 0; };
        const auto coverParts = kept.outputParts(coverFrom, coverTo);
        int mustCover = 0;
        for (const auto& f : shown) {
            const qint64 t = f.us - shown.first().us, until = t + (f.durationUs > 0 ? f.durationUs : step), picture = frameUs(f.source), at = kept.toSource(t);
            const bool overlaps = std::any_of(coverParts.begin(), coverParts.end(), [&](const putgd::recording::Span& part) { return part.start < until && t < part.end; });
            // The picture's own display in the clip, up to the next frame's stored time.
            const qint64 next = f.source + 1 < frames ? frameUs(f.source + 1) : durationUs;
            const bool displayed = picture < cover.end && next > cover.start;
            // A stored picture time within half a millisecond of a bound may lie on either side: covered.
            if ((picture >= cover.start - 500 && picture < cover.end + 500) || overlaps || displayed) {
                ++mustCover;
                QVERIFY2(f.spanningCovered, qPrintable(QStringLiteral("output %1 us shows clip frame %2 (%3 us) at source %4 us uncovered").arg(t).arg(f.source).arg(picture).arg(at)));
            } else if (distance(picture) > step && distance(at) > step && distance(next - 1) > step) {
                QVERIFY2(!f.spanningCovered, qPrintable(QStringLiteral("output %1 us (clip frame %2) covered far from the cover").arg(t).arg(f.source)));
            }
        }
        QVERIFY(mustCover > 0);
    }
    // #1635: export audio comes from the edit's own kept spans only. A span end
    // that the frame grid moves forward to the next frame (up to 1/15 s) fills
    // that time with silence, not with the cut or trimmed audio after it; a
    // leading cut that ends inside a hole in the audio keeps the hole as
    // silence, so later audio keeps its place and nothing from a later cut
    // slips in. The clip plays 1 kHz over kept time and 3 kHz over everything
    // the edit removes, so any cut audio in the output shows as 3 kHz. Each
    // decoded audio frame is placed at its own timestamp, so a shift shows; a
    // tone running into a seam from both sides checks the seam's time and fade.
    void audioKeepsOnlyTheKeptSpans_data() {
        QTest::addColumn<QString>("format");
        QTest::addColumn<QString>("codec");
        QTest::addColumn<bool>("leadingCut");
        for (const auto& [format, codec] : {std::pair<QString, QString>{"mp4", "h264"}, {"webm", "vp9"}}) {
            QTest::newRow(qPrintable("span ends between frames, " + format)) << format << codec << false;
            QTest::newRow(qPrintable("leading cut ending in an audio hole, " + format)) << format << codec << true;
        }
    }
    void audioKeepsOnlyTheKeptSpans() {
        QFETCH(QString, format);
        QFETCH(QString, codec);
        QFETCH(bool, leadingCut);
        using putgd::recording::Span;
        constexpr int fps = 30;
        constexpr qint64 durationUs = 4'000'000;
        putgd::RecordingEdit edit;
        qint64 holeFrom = 0, holeTo = 0, seam = -1;
        QList<Span> tone, silent;  // output time
        if (!leadingCut) {
            // Both span ends lie between frames (frames 36/37 and 105/106), so the
            // grid runs the spans on to frames 37 and 106 in the clip; in the
            // output the first lasts the kept 1.21 s rounded to 36 frames (1.2 s)
            // and the second ends at 2.7333 s, the kept 2.72 s in frames. The
            // second span's last 23 ms, past the trim end in the clip, are silence.
            edit.trimEnd = 3'510'000;
            edit.cuts = {{"a", 1'210'000, 2'000'000}};
            tone = {{0, 1'200'000}, {1'200'000, 1'200'000 + 1'510'000}};
            silent = {{1'200'000 + 1'510'000, 2'733'333}};
            seam = 1'200'000;
        } else {
            // The clip's audio has a hole from 0.4 s to 0.7 s; the first span starts at 0.5 s.
            holeFrom = 400'000; holeTo = 700'000;
            edit.cuts = {{"lead", 0, 500'000}, {"b", 2'000'000, 2'500'000}};
            tone = {{200'000, 1'500'000}, {1'500'000, 3'000'000}};
            silent = {{0, 200'000}};
            seam = 1'500'000;
        }
        const KeptSpans kept(edit, durationUs);
        const auto path = dir_.filePath(QStringLiteral("tones-%1.mkv").arg(leadingCut));
        const auto written = plainclip::write(path, fps, 120, [&](qint64 us) { return 0.25 * std::sin(2.0 * M_PI * (kept.kept(us) ? 1000.0 : 3000.0) * double(us) / 1e6); }, holeFrom, holeTo);
        QVERIFY2(!written, qPrintable(written.message));
        ExportRequest request;
        request.input = path;
        request.output = dir_.filePath(QStringLiteral("tones-%1.%2").arg(leadingCut).arg(format));
        request.durationUs = durationUs;
        request.canvas = {cutclip::width, cutclip::height};
        request.edit = edit;
        request.config.format = format;
        request.config.codec = codec;
        request.config.fps = fps;
        request.config.audio.system = true;
        ExportResult result;
        std::atomic_bool cancelled{false};
        const auto error = putgd::record::exportClip(request, result, cancelled);
        if (error.code == "recording_unsupported") QSKIP(qPrintable(format + " export unavailable in this FFmpeg: " + error.message));
        QVERIFY2(!error, qPrintable(error.code + ": " + error.message));
        cutclip::Decoded decoded;
        const auto failure = cutclip::analyse(request.output, decoded);
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QVERIFY(!decoded.audio.empty());
        const qint64 videoEnd = decoded.frames.last().us + 1'000'000 / fps;
        // No cut audio anywhere.
        for (qint64 t = 0; t < decoded.audioEndUs; t += 2500) {
            const double cut = cutclip::toneAt(decoded.audio, t, 3000.0);
            QVERIFY2(cut < 0.03, qPrintable(QStringLiteral("cut audio (3 kHz at %1) at %2 us of output").arg(cut).arg(t)));
        }
        // The kept tone where it belongs, silence where the grid or a hole adds
        // time. The encoders ramp up over their first frame, so from 40 ms on.
        for (const auto& part : tone) for (qint64 t = std::max<qint64>(part.start + 10'000, 40'000); t + 10'000 <= part.end; t += 5000) {
            const double level = cutclip::toneAt(decoded.audio, t, 1000.0);
            QVERIFY2(level > 0.15, qPrintable(QStringLiteral("kept tone at %1 at %2 us of output").arg(level).arg(t)));
        }
        for (const auto& part : silent) for (qint64 t = part.start + 6000; t + 6000 <= part.end; t += 2500) {
            const double level = cutclip::toneAt(decoded.audio, t, 1000.0);
            QVERIFY2(level < 0.03, qPrintable(QStringLiteral("sound (%1) at %2 us of output, expected silence").arg(level).arg(t)));
        }
        if (seam >= 0) {
            // Full tone up to 5 ms from the seam on both sides, faded to near nothing on it.
            const double before = cutclip::rmsOver(decoded.audio, seam - 15'000, seam - 5'000), after = cutclip::rmsOver(decoded.audio, seam + 5'000, seam + 15'000);
            const double on = cutclip::rmsOver(decoded.audio, seam - 1'000, seam + 1'000);
            QVERIFY2(before > 0.12 && after > 0.12, qPrintable(QStringLiteral("tone around the seam: %1 before, %2 after").arg(before).arg(after)));
            QVERIFY2(on < 0.4 * std::min(before, after), qPrintable(QStringLiteral("no fade at the seam: %1 against %2").arg(on).arg(std::min(before, after))));
        }
        const qint64 audioFrameUs = qint64(decoded.audioFrameSize) * 1'000'000 / cutclip::rate;
        QVERIFY2(decoded.audioEndUs <= videoEnd + audioFrameUs, qPrintable(QStringLiteral("audio runs to %1 us of %2").arg(decoded.audioEndUs).arg(videoEnd)));
    }
    // #1635: at 60 fps Matroska's millisecond timestamps make frame steps of 16
    // and 17 ms, and store a frame up to 0.5 ms before the frame time the
    // review snaps an edge to (frame 2 at 33 ms for 33.333 ms). Spans of two
    // frames with one frame cut between them each, all through the clip, on the
    // review's frame grid, still export as every kept frame exactly once, in
    // order: never two on one output tick and the next tick empty, and never
    // the cut frame stored just before its cut.
    // #1635: an animation whose edit keeps one frame (16.7 ms at 60 fps, under
    // the 15 fps output step) still exports that frame.
    // #1635: the GIF/WebP length limit is checked on the time the edit keeps.
    // Span ends between frames move to the next frame on the grid, which could
    // make the animation outrun that by up to a frame per span; it never does.
    // #1635 AC1: an MP4 cut on whole frames, as the review snaps edges, lasts
    // what the review clock shows. Trim 1.266667-11.333333 s and a cut from
    // 5.133333 to 6.266667 s keep 8.933 s; the export came out 9.000 s, two
    // frames long: Matroska stores frame 154 at 5133 ms and frame 340 at
    // 11333 ms, a third of a millisecond before the edges they lie on, so the
    // first cut frame and the first frame after the trim were exported too.
    // #1635 E10: the GIF/WebP cap never erases a span. Kept spans of 100, 100,
    // 100 and 67 ms at 15 fps fit 5 frames (the 367 ms kept); rounding each span
    // and trimming the excess from the end left the last span none.
    // #1635 E11: in a variable-rate clip (pictures at 0, 1 and 2 s) trimmed to
    // 1.010 s, the picture at 1 s rounds to the tick where the output ends; it
    // takes the last tick instead of being dropped, since the picture there is
    // only the one from 0 s repeated.
    // #1635 E14: audio keeps the samples at or after each kept start, never one
    // before it. A kept part of 40 µs between two cuts (2 samples, so its fade
    // is a single sample at half gain) starts 0.48 of a sample after the
    // impulse that ends the first cut; rounding to the nearest sample let that
    // impulse through at half its level.
    void audioKeepsNoSampleBeforeAKeptStart() {
        constexpr int fps = 30;
        const auto path = dir_.filePath("impulse.mkv");
        // Sample 47760 (0.995 s) is the impulse; a 1 kHz tone plays over 0.1-0.85 s
        // and 2.15-2.9 s, kept time on both sides of it.
        const auto written = plainclip::write(path, fps, 90, [](qint64 us) {
            if (us == 995'000) return 0.9;
            const bool tone = (us >= 100'000 && us < 850'000) || (us >= 2'150'000 && us < 2'900'000);
            return tone ? 0.25 * std::sin(2.0 * M_PI * 1000.0 * double(us) / 1e6) : 0.0;
        });
        QVERIFY2(!written, qPrintable(written.message));
        ExportRequest request;
        request.input = path;
        request.output = dir_.filePath("impulse.mp4");
        request.durationUs = 3'000'000;
        request.canvas = {cutclip::width, cutclip::height};
        // Kept 0-0.99 s, 0.995010-0.995050 s (inside the grid's first span, which
        // runs to the frame at 1.0 s) and 2-3 s.
        request.edit.cuts = {{"a", 990'000, 995'010}, {"b", 995'050, 2'000'000}};
        request.config.format = "mp4";
        request.config.codec = "h264";
        request.config.fps = fps;
        request.config.audio.system = true;
        ExportResult result;
        std::atomic_bool cancelled{false};
        const auto error = putgd::record::exportClip(request, result, cancelled);
        if (error.code == "recording_unsupported") QSKIP(qPrintable("mp4 export unavailable in this FFmpeg: " + error.message));
        QVERIFY2(!error, qPrintable(error.code + ": " + error.message));
        cutclip::Decoded decoded;
        const auto failure = cutclip::analyse(request.output, decoded);
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        // #1635 E23: the kept tone survives on both sides (output 0.5 s, and 1.5 s
        // for 2.5 s: the second span starts on output frame 30)...
        for (const qint64 t : {500'000LL, 1'500'000LL}) QVERIFY2(cutclip::toneAt(decoded.audio, t, 1000.0) > 0.15, qPrintable(QStringLiteral("kept tone missing at %1 us of output").arg(t)));
        // ...while nothing of the impulse is heard where it would land (0.995 s).
        float peak = 0;
        for (qint64 n = 920'000 * 48 / 1000; n < 1'080'000 * 48 / 1000 && n < qint64(decoded.audio.size()); ++n) peak = std::max(peak, std::abs(decoded.audio[size_t(n)]));
        QVERIFY2(peak < 0.02, qPrintable(QStringLiteral("a sample from inside the cut reached the output (peak %1)").arg(peak)));
    }
    // #1635 E20: a span shorter than one output frame gets no frame reserved
    // for it; its time rounds into the running total. At 15 fps, a 16.7 ms span
    // between two of 500 ms leaves the third span starting at its clock time
    // (0.517 s, output frame 8), where reserving a frame for the short span
    // pushed it a frame later.
    // #1635 E21: audio takes the trim start and the cuts from one sample
    // origin, and keeps clear of the container's rounding at every kept edge. A
    // trim start at 1.833333 s, inside a frame gap (the output opens on the
    // picture from 1.567 s), sits a third of a millisecond after an impulse in
    // the trimmed-off audio. The audio frame holding it follows a hole and
    // starts at 1832.5 ms, which Matroska stores as 1833 ms: placed by that
    // time, the impulse lands just after the trim start, and the trim taken in
    // seconds on the rounded times let it in at the very first sample.
    void heldTrimStartTakesNoTrimmedAudio() {
        const auto path = dir_.filePath("held-impulse.mkv");
        QList<qint64> times;
        for (int k = 0; k < gapclip::frames; ++k) times << gapclip::frameMs(k);
        // Sample 87984 (1.833 s) is the impulse; a tone plays from 1.9 s.
        const auto written = plainclip::write(path, 30, gapclip::frames, [](qint64 us) {
            if (us == 1'833'000) return 0.9;
            return us >= 1'900'000 ? 0.25 * std::sin(2.0 * M_PI * 1000.0 * double(us) / 1e6) : 0.0;
        }, 1'800'000, 1'832'500, times);
        QVERIFY2(!written, qPrintable(written.message));
        ExportRequest request;
        request.input = path;
        request.output = dir_.filePath("held-impulse.mp4");
        request.durationUs = gapclip::durationUs;
        request.canvas = {cutclip::width, cutclip::height};
        request.edit.trimStart = plainclip::gridUs(30, 55);
        request.edit.trimEnd = 3'000'000;
        request.config.format = "mp4";
        request.config.codec = "h264";
        request.config.fps = 30;
        request.config.audio.system = true;
        ExportResult result;
        std::atomic_bool cancelled{false};
        const auto error = putgd::record::exportClip(request, result, cancelled);
        if (error.code == "recording_unsupported") QSKIP(qPrintable("mp4 export unavailable in this FFmpeg: " + error.message));
        QVERIFY2(!error, qPrintable(error.code + ": " + error.message));
        cutclip::Decoded decoded;
        const auto failure = cutclip::analyse(request.output, decoded);
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QCOMPARE(decoded.frames.first().source, gapclip::held);
        float peak = 0;
        for (qint64 n = 0; n < 30 * 48 && n < qint64(decoded.audio.size()); ++n) peak = std::max(peak, std::abs(decoded.audio[size_t(n)]));
        QVERIFY2(peak < 0.02, qPrintable(QStringLiteral("trimmed-off audio at the start (peak %1)").arg(peak)));
        QVERIFY2(cutclip::toneAt(decoded.audio, 400'000, 1000.0) > 0.15, "the kept tone is missing");
    }
    // #1635 E17: the half-millisecond slack belongs to put.gd's own Matroska,
    // where a stored frame time is its grid time rounded to the millisecond.
    // A coarser clock promises nothing of the kind, so its bounds are strict: in
    // an AVI clip at 1/30 s a trim starting 3 ms after frame 10 starts on frame 11,
    // never on the trimmed-off frame 10.
    // #1635 E22: a GIF ends on its last tick's rounded centisecond. 32 frames
    // at 15 fps end at 213 cs (2.1333 s); the last frame's 6 cs delay is not the
    // 7 cs of one frame step, which would end it at 214 cs.
    // #1635 W1: the display rule covers only the picture that occupies each
    // output tick. A 60 fps clip holds its picture at 1.000 s until 1.100 s, then
    // runs 1.100, 1.117, 1.133 s; trimmed to 0.8-1.15 s it makes a 15 fps GIF of
    // 5 frames, the fourth showing 1.000 s. 1.100-1.133 s all round past the
    // last frame, so driveVideo shows 1.133 s there. A cover at 1.017-1.033 s
    // lies in the 1.000 s picture's display: that picture is covered, the 1.133 s
    // one is not. Nothing the output-time or capture-time rule covers is lost.
    // #3781: recording text labels reuse editor::TextGraphic so plain labels stay
    // pixel-identical across styles and emoji labels render as color pictures in
    // both review preview and worker-thread exported video.
    void textLabelPreviewMatchesExport() {
        auto makeEmojiFont = [](const QString& familyName) {
            auto be16 = [](QByteArray& out, quint16 v) { char b[2]; qToBigEndian(v, b); out.append(b, 2); };
            auto be32 = [](QByteArray& out, quint32 v) { char b[4]; qToBigEndian(v, b); out.append(b, 4); };
            auto solidPng = [](const QColor& c) {
                QImage img(16, 16, QImage::Format_ARGB32); img.fill(Qt::transparent);
                for (int y = 2; y < 14; ++y) for (int x = 2; x < 14; ++x) img.setPixelColor(x, y, c);
                QByteArray png; QBuffer buf(&png); buf.open(QIODevice::WriteOnly); QImageWriter(&buf, "png").write(img);
                return png;
            };
            const QByteArray png1 = solidPng(QColor(0, 188, 212)), png2 = solidPng(QColor(34, 197, 94));
            QByteArray cbdt; be32(cbdt, 0x00030000);
            auto addGlyph = [&](const QByteArray& png) {
                const quint32 off = quint32(cbdt.size()) - 4;
                cbdt.append(char(16)).append(char(16)).append(char(0)).append(char(16)).append(char(16));
                be32(cbdt, quint32(png.size())); cbdt.append(png); return off;
            };
            const quint32 off1 = addGlyph(png1), off2 = addGlyph(png2), offEnd = quint32(cbdt.size()) - 4;
            QByteArray cblc; be32(cblc, 0x00030000); be32(cblc, 1);
            be32(cblc, 56); be32(cblc, 28); be32(cblc, 1); be32(cblc, 0);
            cblc.append(char(16)).append(char(0)).append(char(16)).append(QByteArray(9, 0)).append(QByteArray(12, 0));
            be16(cblc, 1); be16(cblc, 2); cblc.append(char(16)).append(char(16)).append(char(32)).append(char(1));
            be16(cblc, 1); be16(cblc, 2); be32(cblc, 8);
            be16(cblc, 1); be16(cblc, 17); be32(cblc, 4); be32(cblc, off1); be32(cblc, off2); be32(cblc, offEnd);
            QByteArray cmap; be16(cmap, 0); be16(cmap, 1); be16(cmap, 3); be16(cmap, 10); be32(cmap, 12);
            be16(cmap, 12); be16(cmap, 0); be32(cmap, 16 + 24); be32(cmap, 0); be32(cmap, 2);
            be32(cmap, 0x1F389); be32(cmap, 0x1F389); be32(cmap, 2);
            be32(cmap, 0x1F680); be32(cmap, 0x1F680); be32(cmap, 1);
            QByteArray head(54, 0);
            qToBigEndian<quint32>(0x00010000, head.data() + 0); qToBigEndian<quint32>(0x00010000, head.data() + 4);
            qToBigEndian<quint32>(0x5F0F3CF5, head.data() + 12); qToBigEndian<quint16>(0x000B, head.data() + 16);
            qToBigEndian<quint16>(1024, head.data() + 18); qToBigEndian<qint16>(-256, head.data() + 38);
            qToBigEndian<qint16>(1024, head.data() + 40); qToBigEndian<qint16>(1024, head.data() + 42);
            qToBigEndian<quint16>(8, head.data() + 46); qToBigEndian<qint16>(2, head.data() + 48);
            QByteArray hhea(36, 0);
            qToBigEndian<quint32>(0x00010000, hhea.data() + 0); qToBigEndian<qint16>(900, hhea.data() + 4);
            qToBigEndian<qint16>(-250, hhea.data() + 6); qToBigEndian<quint16>(1024, hhea.data() + 10);
            qToBigEndian<qint16>(1, hhea.data() + 18); qToBigEndian<quint16>(3, hhea.data() + 34);
            QByteArray hmtx; for (int i = 0; i < 3; ++i) { be16(hmtx, 1024); be16(hmtx, 0); }
            QByteArray maxp; be32(maxp, 0x00005000); be16(maxp, 3);
            QByteArray os2(96, 0);
            qToBigEndian<quint16>(4, os2.data() + 0); qToBigEndian<qint16>(1024, os2.data() + 2);
            qToBigEndian<quint16>(400, os2.data() + 4); qToBigEndian<quint16>(5, os2.data() + 6);
            qToBigEndian<quint16>(0x0040, os2.data() + 62); qToBigEndian<quint16>(0xFFFF, os2.data() + 64); qToBigEndian<quint16>(0xFFFF, os2.data() + 66);
            qToBigEndian<qint16>(900, os2.data() + 68); qToBigEndian<qint16>(-250, os2.data() + 70);
            qToBigEndian<quint16>(900, os2.data() + 74); qToBigEndian<quint16>(250, os2.data() + 76);
            QByteArray post(32, 0); qToBigEndian<quint32>(0x00030000, post.data() + 0);
            auto utf16be = [&](const QString& s) { QByteArray b; for (const QChar ch : s) be16(b, ch.unicode()); return b; };
            const QList<QPair<quint16, QByteArray>> names{{1, utf16be(familyName)}, {2, utf16be("Regular")}, {4, utf16be(familyName)}, {6, utf16be(familyName)}};
            QByteArray name; be16(name, 0); be16(name, quint16(names.size())); be16(name, quint16(6 + names.size() * 12));
            QByteArray nameStr;
            for (const auto& [id, bytes] : names) { be16(name, 3); be16(name, 1); be16(name, 0x0409); be16(name, id); be16(name, quint16(bytes.size())); be16(name, quint16(nameStr.size())); nameStr.append(bytes); }
            name.append(nameStr);
            const QList<QPair<QByteArray, QByteArray>> tables{{"CBDT", cbdt}, {"CBLC", cblc}, {"OS/2", os2}, {"cmap", cmap}, {"head", head}, {"hhea", hhea}, {"hmtx", hmtx}, {"maxp", maxp}, {"name", name}, {"post", post}};
            QByteArray sfnt; be32(sfnt, 0x00010000); be16(sfnt, quint16(tables.size())); be16(sfnt, 128); be16(sfnt, 3); be16(sfnt, quint16(tables.size() * 16 - 128));
            quint32 offset = quint32(12 + tables.size() * 16); QByteArray body;
            auto checksum = [](const QByteArray& data) {
                quint32 sum = 0; for (qsizetype i = 0; i < data.size(); i += 4) { quint32 w = 0; for (int j = 0; j < 4; ++j) w = (w << 8) | (i + j < data.size() ? quint8(data[i + j]) : 0); sum += w; } return sum;
            };
            for (const auto& [tag, data] : tables) {
                sfnt.append(tag); be32(sfnt, checksum(data)); be32(sfnt, offset); be32(sfnt, quint32(data.size()));
                body.append(data); while (body.size() % 4) body.append('\0'); offset = quint32(12 + tables.size() * 16 + body.size());
            }
            return sfnt + body;
        };
        const QSize canvas(cutclip::width, cutclip::height);
        const QRect labelRect(140, 44, 420, 50);
        const QRect inspectRect(128, 30, 444, 84);
        QImage base(canvas, QImage::Format_RGB32);
        base.fill(QColor(96, 96, 96));

        // 1. Plain label without emoji: pixel-identical across light/dark outline styles
        //    between review preview, pre-encode export, image editor, and legacy addText.
        for (const QString& hex : {QStringLiteral("#dc2626"), QStringLiteral("#111317"), QStringLiteral("#facc15"), QStringLiteral("#ffffff")}) {
            putgd::RecordingMask mask{"plain", "text", labelRect, 0, cutclip::durationUs};
            mask.mark.color = hex;
            mask.mark.size = 32;
            mask.mark.text = QString::fromUtf8("ÄÖÜäöüß 123");
            putgd::RecordingEdit edit;
            edit.masks = {mask};
            const FrameOverlays overlays(edit);
            QVERIFY(overlays.labels.contains(0));
            QVERIFY(!overlays.labels[0].outline.isEmpty());
            QVERIFY(overlays.labels[0].picture.isNull());

            QImage review = base, preExport = base, legacy = base;
            paintReviewOverlays(review, overlays, canvas, 800'000, 800'000);
            paintAnnotations(preExport, edit.masks, canvas, 800'000, overlays.labels);
            putgd::editor::EditDocument doc(base);
            doc.add(annotationShape(mask));
            const QImage editorImg = doc.render();
            {
                QFont font; font.setPixelSize(mask.mark.size); font.setBold(true);
                QPainterPath path;
                path.addText(QPointF(mask.rect.left(), mask.rect.top() + QFontMetrics(font).ascent()), font, mask.mark.text);
                const QColor color(hex);
                const QColor outlineColor = color.lightnessF() > 0.6 ? QColor(20, 20, 20) : QColor(255, 255, 255);
                QPainter p(&legacy);
                p.setRenderHint(QPainter::Antialiasing, true);
                p.setRenderHint(QPainter::TextAntialiasing, true);
                p.setPen(QPen(outlineColor, std::max(2.0, mask.mark.size / 7.0), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.setBrush(Qt::NoBrush); p.drawPath(path);
                p.setPen(Qt::NoPen); p.setBrush(color); p.drawPath(path);
            }
            QCOMPARE(review, preExport);
            QCOMPARE(review, editorImg);
            QCOMPARE(review, legacy);
        }

        auto meanDiff = [](const QImage& a, const QImage& b, const QRect& r) {
            double total = 0; int count = 0;
            for (int y = r.top(); y <= r.bottom(); ++y) {
                for (int x = r.left(); x <= r.right(); ++x) {
                    const auto pa = a.pixel(x, y), pb = b.pixel(x, y);
                    total += std::abs(qRed(pa) - qRed(pb)) + std::abs(qGreen(pa) - qGreen(pb)) + std::abs(qBlue(pa) - qBlue(pb));
                    count += 3;
                }
            }
            return count ? total / count : 0.0;
        };
        auto runExportOnWorker = [&](const putgd::RecordingEdit& edit, const QString& file, QImage& out, bool& unsupported) -> putgd::Error {
            unsupported = false;
            ExportRequest req;
            req.input = cut_;
            req.output = dir_.filePath(file);
            req.durationUs = cutclip::durationUs;
            req.canvas = canvas;
            req.edit = edit;
            req.labels = freezeLabels(edit.masks);
            req.config.format = "mp4";
            req.config.codec = "h264";
            req.config.fps = cutclip::fps;
            ExportResult res;
            std::atomic_bool cancelled{false};
            putgd::Error err;
            std::thread worker([&] { err = putgd::record::exportClip(req, res, cancelled); });
            worker.join();
            if (err.code == "recording_unsupported") { unsupported = true; return {}; }
            if (err) return err;
            return previewFrame(req.output, {}, req.config, 100'000, cutclip::width, canvas, out);
        };

        // End-to-end preview vs exported video for a plain label without emoji.
        {
            putgd::RecordingEdit edit;
            edit.trimStart = 700'000;
            edit.trimEnd = 1'000'000;
            putgd::RecordingMask mask{"plain-export", "text", labelRect, 0, cutclip::durationUs};
            mask.mark.color = "#dc2626";
            mask.mark.size = 32;
            mask.mark.text = QString::fromUtf8("Äöü 123");
            edit.masks = {mask};
            QImage previewImg, exportedImg;
            putgd::RecordingConfig cfg;
            QVERIFY(!previewFrame(cut_, edit, cfg, 800'000, cutclip::width, canvas, previewImg));
            bool unsupported = false;
            const auto err = runExportOnWorker(edit, "plain-label.mp4", exportedImg, unsupported);
            if (unsupported) QSKIP("mp4 export unavailable in this FFmpeg");
            QVERIFY2(!err, qPrintable(err.code + ": " + err.message));
            QCOMPARE(exportedImg.size(), previewImg.size());
            const double diff = meanDiff(previewImg, exportedImg, inspectRect);
            QVERIFY2(diff < 8.0, qPrintable(QStringLiteral("plain label preview vs export diff=%1").arg(diff)));
        }

        // 2. Emoji + outline label: color emoji render identically in review preview,
        //    playback, image editor, and worker-thread exported video.
        const QString family = QStringLiteral("PutgdTestEmoji3781");
        const int fontId = QFontDatabase::addApplicationFontFromData(makeEmojiFont(family));
        QVERIFY2(fontId >= 0, "failed to load synthetic CBDT/CBLC test font");
        const QFont savedAppFont = QGuiApplication::font();
        const auto cleanup = qScopeGuard([&] {
            QGuiApplication::setFont(savedAppFont);
            QFontDatabase::removeApplicationFont(fontId);
        });
        QFont appFont = savedAppFont;
        appFont.setFamily(family);
        QGuiApplication::setFont(appFont);

        putgd::RecordingEdit emojiEdit;
        emojiEdit.trimStart = 700'000;
        emojiEdit.trimEnd = 1'000'000;
        putgd::RecordingMask emojiMask{"emoji", "text", labelRect, 0, cutclip::durationUs};
        emojiMask.mark.color = "#dc2626";
        emojiMask.mark.size = 36;
        emojiMask.mark.text = QString::fromUtf8("Äöü \xF0\x9F\x9A\x80 \xF0\x9F\x8E\x89");
        emojiEdit.masks = {emojiMask};

        const FrameOverlays emojiOverlays(emojiEdit);
        QVERIFY(emojiOverlays.labels.contains(0));
        QVERIFY(!emojiOverlays.labels[0].outline.isEmpty());
        QVERIFY(!emojiOverlays.labels[0].picture.isNull());

        QImage reviewEmoji = base, preExportEmoji = base;
        paintReviewOverlays(reviewEmoji, emojiOverlays, canvas, 800'000, 800'000);
        paintAnnotations(preExportEmoji, emojiEdit.masks, canvas, 800'000, emojiOverlays.labels);
        putgd::editor::EditDocument emojiDoc(base);
        emojiDoc.add(annotationShape(emojiMask));
        const QImage editorEmoji = emojiDoc.render();
        QCOMPARE(reviewEmoji, preExportEmoji);
        QCOMPARE(reviewEmoji, editorEmoji);

        QImage previewEmoji;
        putgd::RecordingConfig cfg;
        QVERIFY(!previewFrame(cut_, emojiEdit, cfg, 800'000, cutclip::width, canvas, previewEmoji));
        QImage playbackEmoji;
        FrameSequence seq;
        QVERIFY(!seq.open(cut_, 700'000));
        seq.playSpan(emojiOverlays, cutclip::fps, 700'000, 900'000, cutclip::width, canvas,
                     [](qint64) { return true; },
                     [&](const QImage& image, qint64, qint64 shown) {
                         if (shown >= 800'000) { playbackEmoji = image; return false; }
                         return true;
                     });
        QVERIFY(!playbackEmoji.isNull());
        QImage exportedEmoji;
        bool unsupportedEmoji = false;
        const auto errEmoji = runExportOnWorker(emojiEdit, "emoji-label.mp4", exportedEmoji, unsupportedEmoji);
        if (unsupportedEmoji) QSKIP("mp4 export unavailable in this FFmpeg");
        QVERIFY2(!errEmoji, qPrintable(errEmoji.code + ": " + errEmoji.message));

        auto checkEmojiPixels = [&](const QImage& img, const char* where) {
            int red = 0, white = 0, teal = 0, lime = 0;
            int redMaxX = -1, tealMinX = 9999, tealMaxX = -1, limeMinX = 9999;
            for (int y = inspectRect.top(); y <= inspectRect.bottom(); ++y) {
                for (int x = inspectRect.left(); x <= inspectRect.right(); ++x) {
                    const auto p = img.pixel(x, y);
                    const int r = qRed(p), g = qGreen(p), b = qBlue(p);
                    if (r > 170 && g < 80 && b < 80) { ++red; redMaxX = std::max(redMaxX, x); }
                    if (r > 210 && g > 210 && b > 210) ++white;
                    if (b > 145 && g > 135 && r < 70) { ++teal; tealMinX = std::min(tealMinX, x); tealMaxX = std::max(tealMaxX, x); }
                    if (g > 145 && r < 90 && b < 125) { ++lime; limeMinX = std::min(limeMinX, x); }
                }
            }
            QVERIFY2(red > 50 && white > 50, qPrintable(QStringLiteral("%1: outline text lost red=%2 white=%3").arg(where).arg(red).arg(white)));
            QVERIFY2(teal > 30, qPrintable(QStringLiteral("%1: first color emoji missing teal=%2").arg(where).arg(teal)));
            QVERIFY2(lime > 30, qPrintable(QStringLiteral("%1: second color emoji missing lime=%2").arg(where).arg(lime)));
            QVERIFY2(tealMinX > redMaxX && limeMinX > tealMaxX,
                     qPrintable(QStringLiteral("%1: ordering wrong redMax=%2 teal=[%3,%4] limeMin=%5").arg(where).arg(redMaxX).arg(tealMinX).arg(tealMaxX).arg(limeMinX)));
        };
        checkEmojiPixels(previewEmoji, "previewFrame");
        checkEmojiPixels(playbackEmoji, "FrameSequence::playSpan");
        checkEmojiPixels(exportedEmoji, "exportClip");
        const double emojiDiff = meanDiff(previewEmoji, exportedEmoji, inspectRect);
        QVERIFY2(emojiDiff < 8.0, qPrintable(QStringLiteral("emoji label preview vs export diff=%1").arg(emojiDiff)));
    }

    // #3981: exportClip reports strictly increasing progress through video, audio,
    // GIF pass 1 and pass 2, and aborts cleanly as cancelled when cancelled.
    void exportProgressCoversAllPassesAndCancelsCleanly() {
        auto checkMonotonic = [](const QList<double>& values) {
            QVERIFY(!values.isEmpty());
            for (int i = 0; i < values.size(); ++i) {
                QVERIFY(std::isfinite(values[i]) && values[i] >= 0.0 && values[i] <= 1.0);
                if (i > 0) QVERIFY2(values[i] > values[i - 1], qPrintable(QStringLiteral("non-monotonic progress at %1: %2 <= %3").arg(i).arg(values[i]).arg(values[i - 1])));
            }
            QCOMPARE(values.last(), 1.0);
        };

        // 1. MP4 with audio: reports progress in both the video pass (<= 0.90) and audio pass (> 0.90, <= 0.98), ending at 1.0.
        {
            ExportRequest req;
            req.input = cut_;
            req.output = dir_.filePath("progress-audio.mp4");
            req.durationUs = cutclip::durationUs;
            req.canvas = {cutclip::width, cutclip::height};
            req.edit.trimStart = 0;
            req.edit.trimEnd = 2'000'000;
            req.config.format = "mp4";
            req.config.codec = "h264";
            req.config.fps = cutclip::fps;
            req.config.audio.system = true;
            ExportResult res;
            std::atomic_bool cancelled{false};
            QList<double> seen;
            const auto err = exportClip(req, res, cancelled, [&](double f) { seen.append(f); });
            if (err.code == "recording_unsupported") QSKIP("no H.264 encoder in this FFmpeg");
            QVERIFY2(!err, qPrintable(err.code + ": " + err.message));
            checkMonotonic(seen);
            bool sawVideo = false, sawAudio = false;
            for (double f : seen) {
                if (f > 0.0 && f <= 0.90) sawVideo = true;
                if (f > 0.90 && f <= 0.98) sawAudio = true;
            }
            QVERIFY2(sawVideo, "missing video pass progress");
            QVERIFY2(sawAudio, "missing audio pass progress");
        }

        // 2. GIF (two passes): reports progress in pass 1 (<= 0.48) and pass 2 (> 0.48, <= 0.98), ending at 1.0.
        {
            ExportRequest req;
            req.input = cut_;
            req.output = dir_.filePath("progress-passes.gif");
            req.durationUs = cutclip::durationUs;
            req.canvas = {cutclip::width, cutclip::height};
            req.edit.trimStart = 0;
            req.edit.trimEnd = 1'500'000;
            req.config.format = "gif";
            req.config.codec = {};
            req.config.fps = 15;
            ExportResult res;
            std::atomic_bool cancelled{false};
            QList<double> seen;
            const auto err = exportClip(req, res, cancelled, [&](double f) { seen.append(f); });
            QVERIFY2(!err, qPrintable(err.code + ": " + err.message));
            checkMonotonic(seen);
            bool sawPass1 = false, sawPass2 = false;
            for (double f : seen) {
                if (f > 0.0 && f <= 0.48) sawPass1 = true;
                if (f > 0.48 && f <= 0.98) sawPass2 = true;
            }
            QVERIFY2(sawPass1, "missing GIF pass 1 progress");
            QVERIFY2(sawPass2, "missing GIF pass 2 progress");
        }

        // 3. Cancel during export returns error code "cancelled".
        {
            ExportRequest req;
            req.input = cut_;
            req.output = dir_.filePath("progress-cancel.gif");
            req.durationUs = cutclip::durationUs;
            req.canvas = {cutclip::width, cutclip::height};
            req.edit.trimStart = 0;
            req.edit.trimEnd = 2'000'000;
            req.config.format = "gif";
            req.config.codec = {};
            req.config.fps = 15;
            ExportResult res;
            std::atomic_bool cancelled{false};
            const auto err = exportClip(req, res, cancelled, [&](double f) { if (f > 0.1) cancelled.store(true); });
            QCOMPARE(err.code, QString("cancelled"));
        }
    }
};
QTEST_MAIN(ExportAvSync)
#include "test_export_av_sync.moc"
