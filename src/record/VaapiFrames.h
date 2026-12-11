#pragma once
#include <QFile>
#include <QFileInfo>
#include <QSize>
#include <QStringList>
#include <QtGlobal>
extern "C" {
#include <libavutil/hwcontext.h>
}
namespace putgd::record {
// True when LIBVA_DRIVER_NAME explicitly selects nvidia-vaapi-driver.
inline bool isNvidiaVaapiDriverName(const QString& driverName) {
    return driverName.trimmed().compare(QLatin1String("nvidia"), Qt::CaseInsensitive) == 0;
}
// True when a DRM render node belongs to an NVIDIA GPU (PCI vendor 0x10de or
// DRIVER=nvidia in sysfs). Returns false if sysfs entries are absent.
inline bool isNvidiaDrmNode(const QString& nodePath, const QString& sysDrmDir = QStringLiteral("/sys/class/drm")) {
    const QString name = QFileInfo(nodePath).fileName();
    if (name.isEmpty()) return false;
    const QString deviceDir = QStringLiteral("%1/%2/device").arg(sysDrmDir, name);
    QFile vendorFile(deviceDir + QLatin1String("/vendor"));
    if (vendorFile.open(QIODevice::ReadOnly)) {
        if (vendorFile.read(64).trimmed().toLower() == "0x10de") return true;
    }
    QFile ueventFile(deviceDir + QLatin1String("/uevent"));
    if (ueventFile.open(QIODevice::ReadOnly)) {
        const QByteArray uevent = ueventFile.read(8192);
        for (const QByteArray& rawLine : uevent.split('\n')) {
            const QByteArray line = rawLine.trimmed();
            if (!line.startsWith("DRIVER=")) continue;
            const QByteArray driver = line.mid(7).trimmed().toLower();
            if (driver == "nvidia" || driver.startsWith("nvidia-") || driver.startsWith("nvidia_")) return true;
        }
    }
    return false;
}
// Existing non-NVIDIA DRM render nodes, in device order.
// NVIDIA nodes and explicit LIBVA_DRIVER_NAME=nvidia are skipped because
// nvidia-vaapi-driver (nvidia_drv_video.so) invokes cuInit() inside its ELF
// constructor while glibc holds _dl_load_lock, permanently deadlocking the
// process. NVIDIA decode and encode use native CUDA/NVDEC and NVENC instead.
inline QStringList vaapiRenderNodes(const QString& devDriDir, const QString& sysDrmDir, const QString& libvaDriverName) {
    if (isNvidiaVaapiDriverName(libvaDriverName)) return {};
    QStringList nodes;
    for (int i = 128; i < 136; ++i) {
        const auto name = QStringLiteral("renderD%1").arg(i);
        const auto node = QStringLiteral("%1/%2").arg(devDriDir, name);
        if (!QFile::exists(node)) continue;
        if (isNvidiaDrmNode(node, sysDrmDir)) continue;
        nodes.append(node);
    }
    return nodes;
}
inline QStringList vaapiRenderNodes() {
    return vaapiRenderNodes(QStringLiteral("/dev/dri"), QStringLiteral("/sys/class/drm"), qEnvironmentVariable("LIBVA_DRIVER_NAME"));
}
// Opens a VA-API device and NV12 frame pool for `size` on the first node whose
// pool initialises. Never passes nullptr to libva, because libva's default
// device resolves to an NVIDIA render node on single-GPU NVIDIA systems.
template <typename OpenDevice>
inline bool openVaapiFramesFromNodes(const QStringList& nodes, const QSize& size, int poolSize, AVBufferRef*& device, AVBufferRef*& frames, OpenDevice&& openDevice) {
    device = nullptr;
    frames = nullptr;
    for (const auto& node : nodes) {
        if (node.isEmpty()) continue;
        if (openDevice(&device, node) < 0 || !device) {
            if (device) av_buffer_unref(&device);
            continue;
        }
        frames = av_hwframe_ctx_alloc(device);
        if (frames) {
            auto* pool = reinterpret_cast<AVHWFramesContext*>(frames->data);
            pool->format = AV_PIX_FMT_VAAPI;
            pool->sw_format = AV_PIX_FMT_NV12;
            pool->width = size.width();
            pool->height = size.height();
            pool->initial_pool_size = poolSize;
            if (av_hwframe_ctx_init(frames) == 0) return true;
            av_buffer_unref(&frames);
        }
        av_buffer_unref(&device);
    }
    return false;
}
inline bool openVaapiFrames(const QSize& size, int poolSize, AVBufferRef*& device, AVBufferRef*& frames) {
    return openVaapiFramesFromNodes(vaapiRenderNodes(), size, poolSize, device, frames,
        [](AVBufferRef** dev, const QString& node) {
            return av_hwdevice_ctx_create(dev, AV_HWDEVICE_TYPE_VAAPI, node.toUtf8().constData(), nullptr, 0);
        });
}
}
