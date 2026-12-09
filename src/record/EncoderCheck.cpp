#include "VaapiFrames.h"
#include "EncoderCheck.h"
#include "BundledRuntime.h"
#include <QElapsedTimer>
#include <QFile>
#include <dlfcn.h>
#include <gst/gst.h>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
}
#include "putgd/strings/record.h"

namespace putgd::record {
namespace {
constexpr int testWidth = 320;
constexpr int testHeight = 240;
QString avError(int rc) { char text[AV_ERROR_MAX_STRING_SIZE]{}; av_strerror(rc, text, sizeof text); return QString::fromUtf8(text); }
// Mirrors the live pipeline's input formats and the one rate control Intel's
// iHD driver accepts for the legacy element; the other defaults are fine here.
QString testPipeline(const QString& encoder) {
    const QString format = encoder.startsWith("va") ? QStringLiteral("NV12") : QStringLiteral("I420");
    const QString options = encoder == "vaapih264enc" ? QStringLiteral(" rate-control=cqp init-qp=24") : QString();
    return QStringLiteral("videotestsrc num-buffers=2 ! video/x-raw,format=%1,width=%2,height=%3,framerate=30/1 ! %4%5 ! h264parse ! fakesink")
        .arg(format).arg(testWidth).arg(testHeight).arg(encoder, options);
}
QString runTest(const QString& description) {
    GError* error = nullptr;
    GstElement* pipeline = gst_parse_launch(description.toUtf8().constData(), &error);
    if (!pipeline || error) {
        const QString failure = error ? QString::fromUtf8(error->message) : putgd::strings::record::encoder_check::parse_failed();
        if (error) g_error_free(error);
        if (pipeline) gst_object_unref(pipeline);
        return failure;
    }
    QString failure;
    if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) failure = putgd::strings::record::encoder_check::refused_to_start();
    GstBus* bus = gst_element_get_bus(pipeline);
    QElapsedTimer clock;
    clock.start();
    bool finished = false;
    while (failure.isEmpty() && !finished && clock.elapsed() < 4000) {
        GstMessage* message = gst_bus_timed_pop_filtered(bus, 100 * GST_MSECOND, GstMessageType(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        if (!message) continue;
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
            GError* e = nullptr;
            gchar* debug = nullptr;
            gst_message_parse_error(message, &e, &debug);
            failure = e ? QString::fromUtf8(e->message) : putgd::strings::record::encoder_check::pipeline_error();
            if (e) g_error_free(e);
            g_free(debug);
        } else finished = true;
        gst_message_unref(message);
    }
    if (failure.isEmpty() && !finished) failure = putgd::strings::record::encoder_check::no_output_within_4_s();
    gst_object_unref(bus);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
    return failure;
}
QString openEncoder(const QString& name) {
    const AVCodec* codec = avcodec_find_encoder_by_name(name.toUtf8().constData());
    if (!codec) return putgd::strings::record::encoder_check::not_built_into_ffmpeg();
    // Opening NVENC initialises CUDA, which takes seconds and wakes a sleeping
    // discrete GPU; the driver's encode library being loadable is the probe's
    // test, and the export still falls through when the open fails.
    if (name.endsWith("_nvenc")) {
        for (const char* library : {"libcuda.so.1", "libnvidia-encode.so.1"}) {
            void* handle = dlopen(library, RTLD_LAZY | RTLD_LOCAL);
            if (!handle) return putgd::strings::record::encoder_check::library_is_not_installed(QString::fromLatin1(library));
            dlclose(handle);
        }
        return {};
    }
    AVBufferRef* device = nullptr;
    AVBufferRef* frames = nullptr;
    const bool vaapi = name.endsWith("_vaapi");
    if (vaapi && !openVaapiFrames(QSize(testWidth,testHeight), 4, device, frames)) return putgd::strings::record::encoder_check::no_va_api_device_accepts();
    AVCodecContext* c = avcodec_alloc_context3(codec);
    c->width = testWidth;
    c->height = testHeight;
    c->time_base = {1, 30};
    c->framerate = {30, 1};
    c->pix_fmt = AV_PIX_FMT_YUV420P;
    if (vaapi) {
        c->pix_fmt = AV_PIX_FMT_VAAPI;
        c->hw_device_ctx = av_buffer_ref(device);
        c->hw_frames_ctx = av_buffer_ref(frames);
        c->bit_rate = 0;
        av_opt_set(c->priv_data, "rc_mode", "CQP", 0);
        c->global_quality = 24;
    } else if (name == "libopenh264") c->bit_rate = 1000000;
    const int rc = avcodec_open2(c, codec, nullptr);
    avcodec_free_context(&c);
    if (frames) av_buffer_unref(&frames);
    if (device) av_buffer_unref(&device);
    return rc < 0 ? avError(rc) : QString();
}
QString osRelease(const QString& key) {
    for (const char* path : {"/etc/os-release", "/usr/lib/os-release"}) {
        QFile file(QString::fromLatin1(path));
        if (!file.open(QIODevice::ReadOnly)) continue;
        while (!file.atEnd()) {
            const auto line = QString::fromUtf8(file.readLine()).trimmed();
            if (!line.startsWith(key + '=')) continue;
            auto value = line.mid(key.size() + 1);
            if (value.size() >= 2 && (value.startsWith('"') || value.startsWith('\''))) value = value.mid(1, value.size() - 2);
            return value;
        }
        return {};
    }
    return {};
}
}

QStringList usableLiveEncoders(const QStringList& present, QJsonObject& failures) {
    QStringList usable;
    for (const auto& name : present) {
        const auto failure = runTest(testPipeline(name));
        if (failure.isEmpty()) usable.append(name);
        else failures[name] = failure;
    }
    return usable;
}
QStringList usableExportEncoders(const QStringList& names, QJsonObject& failures) {
    QStringList usable;
    for (const auto& name : names) {
        const auto failure = openEncoder(name);
        if (failure.isEmpty()) usable.append(name);
        else failures[name] = failure;
    }
    return usable;
}
bool h264DecoderUsable(QString& decoder, QString& failure) {
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) { failure = putgd::strings::record::encoder_check::ffmpeg_has_no_h_264(); return false; }
    decoder = QString::fromUtf8(codec->name);
    AVCodecContext* c = avcodec_alloc_context3(codec);
    const int rc = avcodec_open2(c, codec, nullptr);
    avcodec_free_context(&c);
    if (rc < 0) { failure = avError(rc); return false; }
    return true;
}
QString h264Hint(const QString& reason) {
    if (runsFromAppImage())
        return putgd::strings::record::encoder_check::the_appimage_tries_your_graphics();
    const auto id = osRelease("ID");
    const auto like = osRelease("ID_LIKE").split(' ', Qt::SkipEmptyParts);
    // Fedora's openh264enc and FFmpeg link libopenh264, which defaults to the
    // noopenh264 placeholder; Cisco's library comes from its own repository.
    if (id == "fedora" || like.contains("fedora"))
        return putgd::strings::record::encoder_check::install_ciscos_openh264_in_place();
    if (id == "debian" || id == "ubuntu" || like.contains("debian") || like.contains("ubuntu"))
        return reason == "h264_decoder_unusable"
            ? putgd::strings::record::encoder_check::install_ffmpegs_codec_library_sudo()
            : putgd::strings::record::encoder_check::install_an_h_264_encoder();
    return reason == "h264_decoder_unusable"
        ? putgd::strings::record::encoder_check::install_an_ffmpeg_build_with()
        : putgd::strings::record::encoder_check::install_a_gstreamer_h_264();
}
}
